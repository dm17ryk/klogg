// #311 (part of #263): local setup help - detecting local model servers, the machine
// recommendation from the model catalog, the speed test summary and the preferences page flow.
#include <catch2/catch.hpp>

#include <QComboBox>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QCheckBox>
#include <QPushButton>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <QTreeWidget>

#include "ailocalsetup.h"
#include "aiservice.h"
#include "aisettings.h"
#include "aisettingswidget.h"

using namespace cilogg::ai;

namespace {

// No test depends on how fast this machine is: a probe timeout that must not fire is far longer
// than any answer takes, and a wait for a result only bounds a hang.
constexpr int ProbeTimeoutThatNeverFires = 60000;
constexpr int Patience = 60000;

template <typename Predicate>
bool waitUntil( Predicate done, int timeoutMs = Patience )
{
    QElapsedTimer timer;
    timer.start();
    while ( !done() && timer.elapsed() < timeoutMs ) {
        QEventLoop loop;
        QTimer::singleShot( 10, &loop, &QEventLoop::quit );
        loop.exec();
    }
    return done();
}

constexpr quint64 GiB = 1024ull * 1024ull * 1024ull;
// The fields of a valid catalog model besides its id and name.
#define ENTRY_A R"("kind":"chat","sizeGiB":1,"gpuGiB":0,"ramGiB":2,"get":{"ollama":"ollama pull a"})"

// An HTTP server on 127.0.0.1 (and, when asked, ::1 on the same port) that answers by method and
// path ("GET /v1/models"); anything else gets 404. It records every request.
class RoutedHttpServer {
public:
    // Ipv4AndIpv6: for a test that reaches the server as "localhost", which resolves to ::1 first
    // on macOS. With only 127.0.0.1 bound, a connection to ::1 there is not always refused (the
    // macOS CI runners accept it and stay silent), so the probe would wait out its timeout (#334).
    enum class Bind { Ipv4, Ipv4AndIpv6 };
    struct Reply {
        int status = 200;
        QByteArray body;
        bool never = false; // keep the connection open without answering
    };
    struct Request {
        QByteArray method;
        QByteArray path;
        QByteArray body;
    };

    explicit RoutedHttpServer( Bind bind = Bind::Ipv4 )
    {
        constexpr int PortAttempts = 20;
        for ( int attempt = 0; attempt < PortAttempts; ++attempt ) {
            REQUIRE( server_.listen( QHostAddress::LocalHost, 0 ) );
            // Without ::1 on this host, localhost can only mean 127.0.0.1: nothing more to bind.
            if ( bind == Bind::Ipv4 || !hasIpv6Loopback()
                 || server6_.listen( QHostAddress::LocalHostIPv6, server_.serverPort() ) ) {
                break;
            }
            server_.close(); // the port is taken on ::1: try another
        }
        REQUIRE( server_.isListening() );
        REQUIRE( ( bind == Bind::Ipv4 || !hasIpv6Loopback() || server6_.isListening() ) );
        serve( server_ );
        serve( server6_ );
    }

    QUrl baseUrl() const
    {
        return QUrl( QStringLiteral( "http://127.0.0.1:%1" ).arg( server_.serverPort() ) );
    }

    void route( const QByteArray& methodAndPath, int status, const QByteArray& body )
    {
        Reply reply;
        reply.status = status;
        reply.body = body;
        routes_[ methodAndPath ] = reply;
    }
    void routeNever( const QByteArray& methodAndPath )
    {
        Reply reply;
        reply.never = true;
        routes_[ methodAndPath ] = reply;
    }

    std::vector<Request> requests;

private:
    void handle( QTcpSocket* socket, QByteArray& buffer )
    {
        const auto headerEnd = buffer.indexOf( "\r\n\r\n" );
        if ( headerEnd < 0 ) {
            return;
        }
        const auto lines = buffer.left( headerEnd ).split( '\n' );
        const auto first = lines.first().trimmed().split( ' ' );
        int length = 0;
        for ( const auto& line : lines ) {
            if ( line.toLower().startsWith( "content-length:" ) ) {
                length = line.mid( 15 ).trimmed().toInt();
            }
        }
        if ( buffer.size() < headerEnd + 4 + length ) {
            return;
        }
        Request request{ first.value( 0 ), first.value( 1 ), buffer.mid( headerEnd + 4, length ) };
        buffer.clear();
        requests.push_back( request );
        const auto found = routes_.find( request.method + ' ' + request.path );
        Reply reply;
        reply.status = 404;
        reply.body = R"({"error":"not found"})";
        if ( found != routes_.end() ) {
            reply = found->second;
        }
        if ( reply.never ) {
            return;
        }
        socket->write( "HTTP/1.1 " + QByteArray::number( reply.status ) + " X\r\n"
                       + "Content-Type: application/json\r\nContent-Length: "
                       + QByteArray::number( reply.body.size() ) + "\r\nConnection: close\r\n\r\n"
                       + reply.body );
        socket->disconnectFromHost();
    }

    static bool hasIpv6Loopback()
    {
        QTcpServer probe;
        return probe.listen( QHostAddress::LocalHostIPv6, 0 );
    }

    void serve( QTcpServer& server )
    {
        QObject::connect( &server, &QTcpServer::newConnection, [ this, &server ] {
            while ( auto* socket = server.nextPendingConnection() ) {
                auto buffer = std::make_shared<QByteArray>();
                QObject::connect( socket, &QTcpSocket::readyRead, socket, [ this, socket, buffer ] {
                    buffer->append( socket->readAll() );
                    handle( socket, *buffer );
                } );
            }
        } );
    }

    QTcpServer server_;
    QTcpServer server6_;
    std::map<QByteArray, Reply> routes_;
};

// A port on 127.0.0.1 where nothing listens.
quint16 closedPort()
{
    QTcpServer server;
    REQUIRE( server.listen( QHostAddress::LocalHost, 0 ) );
    const auto port = server.serverPort();
    server.close();
    return port;
}

std::optional<DetectionResult> detectNow( LocalServerDetector& detector,
                                          const std::vector<DetectTarget>& targets )
{
    std::optional<DetectionResult> result;
    detector.detect( targets, [ &result ]( const DetectionResult& done ) { result = done; } );
    waitUntil( [ &result ] { return result.has_value(); } );
    return result;
}

const QByteArray OllamaModels
    = R"({"object":"list","data":[{"id":"qwen3:4b","object":"model","owned_by":"library"},)"
      R"({"id":"nomic-embed-text:latest","object":"model","owned_by":"library"}]})";
const QByteArray OllamaTags
    = R"({"models":[{"name":"qwen3:4b","model":"qwen3:4b","details":{"family":"qwen3",)"
      R"("parameter_size":"4.0B","quantization_level":"Q4_K_M"}},{"name":"nomic-embed-text:latest",)"
      R"("model":"nomic-embed-text:latest","details":{"family":"nomic-bert","parameter_size":"137M",)"
      R"("quantization_level":"F16"}}]})";

MachineInfo referenceMachine()
{
    // GTX 1650 Ti 4 GB (DXGI reports a little less), 32 GB of RAM.
    MachineInfo machine;
    machine.ramBytes = 34'000'000'000ull;
    machine.gpuMemoryBytes = 4'148'166'656ull;
    machine.gpuName = QStringLiteral( "NVIDIA GeForce GTX 1650 Ti" );
    return machine;
}

std::vector<QString> ids( const std::vector<Recommendation>& recommendations )
{
    std::vector<QString> result;
    for ( const auto& recommendation : recommendations ) {
        result.push_back( recommendation.model.id + QLatin1Char( '/' ) + fitId( recommendation.fit ) );
    }
    return result;
}

} // namespace

TEST_CASE( "ai local setup knows the four engines and their default ports", "[ai][setup]" )
{
    const auto& engines = knownLocalEngines();
    REQUIRE( engines.size() == 4 );
    CHECK( findLocalEngine( "colibri" )->port == 8000 );
    CHECK( findLocalEngine( "llamacpp" )->port == 8080 );
    CHECK( findLocalEngine( "ollama" )->port == 11434 );
    CHECK( findLocalEngine( "lmstudio" )->port == 1234 );
    CHECK_FALSE( findLocalEngine( "other" ) );
    const auto targets = defaultDetectTargets();
    REQUIRE( targets.size() == engines.size() );
    for ( const auto& target : targets ) {
        CHECK( target.baseUrl.host() == QStringLiteral( "127.0.0.1" ) );
        CHECK( isLoopbackUrl( target.baseUrl ) );
        CHECK( target.baseUrl.port() == findLocalEngine( target.engineId )->port );
    }
}

TEST_CASE( "ai local setup parses what the engines report", "[ai][setup]" )
{
    SECTION( "OpenAI model list" )
    {
        const auto listed = detect::parseOpenAiModels( OllamaModels );
        REQUIRE( listed );
        REQUIRE( listed->models.size() == 2 );
        CHECK( listed->models[ 0 ].id == QStringLiteral( "qwen3:4b" ) );
        CHECK_FALSE( listed->models[ 0 ].embedding );
        CHECK( listed->models[ 1 ].embedding );
        CHECK( listed->owners == QStringList{ QStringLiteral( "library" ) } );
        // An empty list is a running server without models.
        REQUIRE( detect::parseOpenAiModels( R"({"object":"list","data":[]})" ) );
        CHECK_FALSE( detect::parseOpenAiModels( R"({"data":[{"name":"x"}]})" ) );
        CHECK_FALSE( detect::parseOpenAiModels( R"({"models":[]})" ) );
        CHECK_FALSE( detect::parseOpenAiModels( "<html>not found</html>" ) );
    }
    SECTION( "Ollama version and tags" )
    {
        CHECK( detect::parseOllamaVersion( R"({"version":"0.12.3"})" )
               == std::optional<QString>( QStringLiteral( "0.12.3" ) ) );
        CHECK_FALSE( detect::parseOllamaVersion( R"({"version":""})" ) );
        CHECK_FALSE( detect::parseOllamaVersion( R"({"status":"ok"})" ) );
        const auto tags = detect::parseOllamaTags( OllamaTags );
        REQUIRE( tags.size() == 2 );
        CHECK( tags[ 0 ].details == QStringLiteral( "4.0B Q4_K_M" ) );
        CHECK_FALSE( tags[ 0 ].embedding );
        CHECK( tags[ 1 ].embedding );
    }
    SECTION( "LM Studio models" )
    {
        const auto models = detect::parseLmStudioModels(
            R"({"object":"list","data":[{"id":"qwen3-8b","type":"llm","quantization":"Q4_K_M",)"
            R"("state":"loaded"},{"id":"text-embedding-qwen3","type":"embeddings","state":"not-loaded"}]})" );
        REQUIRE( models );
        REQUIRE( models->size() == 2 );
        CHECK( ( *models )[ 0 ].details == QStringLiteral( "Q4_K_M loaded" ) );
        CHECK( ( *models )[ 1 ].embedding );
        // An OpenAI list has no model types: it is not LM Studio's.
        CHECK_FALSE( detect::parseLmStudioModels( OllamaModels ) );
    }
    SECTION( "llama.cpp properties" )
    {
        QString build;
        CHECK( detect::parseLlamaCppProps(
            R"({"default_generation_settings":{"n_ctx":4096},"total_slots":1,"build_info":"b6500-abc"})",
            &build ) );
        CHECK( build == QStringLiteral( "b6500-abc" ) );
        CHECK_FALSE( detect::parseLlamaCppProps( R"({"version":"1"})", &build ) );
    }
    SECTION( "merging details by id" )
    {
        const auto merged = detect::mergeModels( detect::parseOpenAiModels( OllamaModels )->models,
                                                 detect::parseOllamaTags( OllamaTags ) );
        CHECK( merged[ 0 ].details == QStringLiteral( "4.0B Q4_K_M" ) );
        CHECK( merged[ 1 ].details == QStringLiteral( "137M F16" ) );
    }
    CHECK( detect::looksLikeEmbeddingModel( "bge-m3" ) );
    CHECK( detect::looksLikeEmbeddingModel( "Qwen3-Embedding-0.6B" ) );
    CHECK_FALSE( detect::looksLikeEmbeddingModel( "qwen3:8b" ) );
}

TEST_CASE( "ai local setup identifies each engine over loopback", "[ai][setup]" )
{
    LocalServerDetector detector( ProbeTimeoutThatNeverFires );

    SECTION( "Ollama" )
    {
        RoutedHttpServer server;
        server.route( "GET /v1/models", 200, OllamaModels );
        server.route( "GET /api/version", 200, R"({"version":"0.12.3"})" );
        server.route( "GET /api/tags", 200, OllamaTags );
        const auto result = detectNow( detector, { { QStringLiteral( "colibri" ), server.baseUrl() } } );
        REQUIRE( result );
        REQUIRE( result->servers.size() == 1 );
        const auto& found = result->servers.front();
        // The engine that answers wins over the port's default.
        CHECK( found.engineId == QStringLiteral( "ollama" ) );
        CHECK( found.identified );
        CHECK( found.version == QStringLiteral( "0.12.3" ) );
        CHECK( found.baseUrl == server.baseUrl().toString() );
        CHECK( found.protocol == Protocol::OpenAi );
        CHECK( found.suggestedModel() == QStringLiteral( "qwen3:4b" ) );
        CHECK( found.models[ 0 ].details == QStringLiteral( "4.0B Q4_K_M" ) );
        CHECK_FALSE( found.decide );
        CHECK( found.responseMs >= 0 );
        // Identified without asking for a decision.
        for ( const auto& request : server.requests ) {
            CHECK( request.method == "GET" );
        }
    }
    SECTION( "LM Studio" )
    {
        RoutedHttpServer server;
        server.route( "GET /v1/models", 200,
                      R"({"data":[{"id":"text-embedding-nomic","object":"model"},{"id":"qwen3-8b","object":"model"}]})" );
        server.route( "GET /api/v0/models", 200,
                      R"({"data":[{"id":"text-embedding-nomic","type":"embeddings"},{"id":"qwen3-8b","type":"llm","state":"loaded"}]})" );
        const auto result = detectNow( detector, { { QStringLiteral( "lmstudio" ), server.baseUrl() } } );
        REQUIRE( result );
        REQUIRE( result->servers.size() == 1 );
        CHECK( result->servers.front().engineId == QStringLiteral( "lmstudio" ) );
        CHECK( result->servers.front().identified );
        // The embedding model is never the one offered for chat.
        CHECK( result->servers.front().suggestedModel() == QStringLiteral( "qwen3-8b" ) );
    }
    SECTION( "llama.cpp llama-server" )
    {
        RoutedHttpServer server;
        server.route( "GET /v1/models", 200, R"({"data":[{"id":"qwen3-4b-q4_k_m.gguf","owned_by":"llamacpp"}]})" );
        server.route( "GET /props", 200, R"({"default_generation_settings":{},"build_info":"b6500"})" );
        const auto result = detectNow( detector, { { QStringLiteral( "ollama" ), server.baseUrl() } } );
        REQUIRE( result );
        REQUIRE( result->servers.size() == 1 );
        CHECK( result->servers.front().engineId == QStringLiteral( "llamacpp" ) );
        CHECK( result->servers.front().version == QStringLiteral( "b6500" ) );
    }
    SECTION( "colibri, by its decision endpoint" )
    {
        RoutedHttpServer server;
        server.route( "GET /v1/models", 200, R"({"data":[{"id":"qwen3.6-35b-a3b"}]})" );
        server.route( "POST /v1/systemone", 422, R"({"error":"questions are required"})" );
        const auto result = detectNow( detector, { { QString{}, server.baseUrl() } } );
        REQUIRE( result );
        REQUIRE( result->servers.size() == 1 );
        CHECK( result->servers.front().engineId == QStringLiteral( "colibri" ) );
        CHECK( result->servers.front().identified );
        CHECK( result->servers.front().decide );
        // The only POST is the empty question set: nothing about any log is sent.
        int posts = 0;
        for ( const auto& request : server.requests ) {
            if ( request.method == "POST" ) {
                ++posts;
                CHECK( request.path == "/v1/systemone" );
                CHECK( request.body == "{}" );
            }
        }
        CHECK( posts == 1 );
    }
    SECTION( "an OpenAI-compatible server nothing else claims" )
    {
        RoutedHttpServer server;
        server.route( "GET /v1/models", 200, R"({"data":[{"id":"some-model"}]})" );
        auto result = detectNow( detector, { { QStringLiteral( "lmstudio" ), server.baseUrl() } } );
        REQUIRE( result );
        REQUIRE( result->servers.size() == 1 );
        // Named after the port it was found on, marked as a guess.
        CHECK( result->servers.front().engineId == QStringLiteral( "lmstudio" ) );
        CHECK_FALSE( result->servers.front().identified );

        result = detectNow( detector, { { QString{}, server.baseUrl() } } );
        REQUIRE( result );
        REQUIRE( result->servers.size() == 1 );
        CHECK( result->servers.front().engineId == QStringLiteral( "openai" ) );
        CHECK( result->servers.front().toVariantMap().value( "engineName" ).toString()
               == QStringLiteral( "OpenAI-compatible server" ) );
    }
}

TEST_CASE( "ai local setup never parses a reply over the size cap", "[ai][setup]" )
{
    LocalServerDetector detector( ProbeTimeoutThatNeverFires );
    RoutedHttpServer server;
    // A valid model list, just too long: whether the progress check or the body check catches
    // it, it is not a server and the reason says why.
    QByteArray big = R"({"data":[{"id":"some-model","note":")";
    big += QByteArray( static_cast<int>( LocalServerDetector::MaxReplyBytes ), 'x' );
    big += R"("}]})";
    server.route( "GET /v1/models", 200, big );
    const auto result = detectNow( detector, { { QString{}, server.baseUrl() } } );
    REQUIRE( result );
    CHECK( result->servers.empty() );
    REQUIRE( result->unanswered.size() == 1 );
    CHECK( result->unanswered.front().reason.contains( QStringLiteral( "larger than 1 MB" ) ) );
}

TEST_CASE( "ai local setup lists a server reached as localhost and 127.0.0.1 once", "[ai][setup]" )
{
    LocalServerDetector detector( ProbeTimeoutThatNeverFires );
    // On 127.0.0.1 and ::1 alike, so localhost reaches it whichever address it resolves to first.
    RoutedHttpServer server( RoutedHttpServer::Bind::Ipv4AndIpv6 );
    server.route( "GET /v1/models", 200, R"({"data":[{"id":"some-model"}]})" );
    auto viaName = server.baseUrl();
    viaName.setHost( QStringLiteral( "localhost" ) );
    const auto result = detectNow( detector, { { QString{}, viaName }, { QString{}, server.baseUrl() } } );
    REQUIRE( result );
    REQUIRE( result->servers.size() == 1 );
    CHECK( result->servers.front().baseUrl == server.baseUrl().toString() );
}

TEST_CASE( "ai local setup reports nothing for what is not a model server", "[ai][setup]" )
{
    // Every target here answers or is never probed: the probe timeout never decides anything.
    LocalServerDetector detector( ProbeTimeoutThatNeverFires );
    RoutedHttpServer notAModelServer; // 404 for everything
    const auto result = detectNow(
        detector,
        { { QStringLiteral( "colibri" ), notAModelServer.baseUrl() },
          // Never probed: not this PC.
          { QStringLiteral( "lmstudio" ), QUrl( QStringLiteral( "http://192.0.2.10:1234" ) ) } } );
    REQUIRE( result );
    CHECK( result->servers.empty() );
    CHECK( result->skipped == QStringList{ QStringLiteral( "http://192.0.2.10:1234" ) } );
    CHECK_FALSE( result->cancelled );
    CHECK( notAModelServer.requests.size() == 1 ); // the model list only
    // Something that answers without a model list is reported, so it is not taken for absence.
    REQUIRE( result->unanswered.size() == 1 );
    CHECK( result->unanswered.front().baseUrl == notAModelServer.baseUrl().toString() );
    CHECK( result->unanswered.front().reason.contains( QStringLiteral( "HTTP 404" ) ) );
}

TEST_CASE( "ai local setup never takes a port where nothing listens for a server", "[ai][setup]" )
{
    // A closed port is normally refused (or the connection dropped): nothing is reachable and
    // nothing is reported. On some hosts (the macOS CI runners) the connection gets further than
    // that and then fails or stays silent: reported as unanswered with the transport reason, but
    // never as a server and never as an HTTP answer. The short timeout bounds the waiting cases.
    constexpr int ShortProbeTimeoutMs = 200;
    LocalServerDetector detector( ShortProbeTimeoutMs );
    const auto result = detectNow(
        detector, { { QStringLiteral( "llamacpp" ),
                      QUrl( QStringLiteral( "http://127.0.0.1:%1" ).arg( closedPort() ) ) } } );
    REQUIRE( result );
    CHECK( result->servers.empty() );
    for ( const auto& entry : result->unanswered ) {
        INFO( "unanswered: " << entry.reason.toStdString() );
        CHECK_FALSE( entry.reason.startsWith( QStringLiteral( "HTTP" ) ) );
        CHECK_FALSE( entry.reason.contains( QStringLiteral( "model list" ) ) );
    }
}

TEST_CASE( "ai local setup gives up on a server that never answers", "[ai][setup]" )
{
    // The probe timeout is what ends this detection; a slower machine only takes longer to get
    // here. No result within the test's patience would be a hang.
    constexpr int ShortProbeTimeoutMs = 200;
    LocalServerDetector detector( ShortProbeTimeoutMs );
    RoutedHttpServer silent;
    silent.routeNever( "GET /v1/models" );
    const auto result = detectNow( detector, { { QStringLiteral( "ollama" ), silent.baseUrl() } } );
    REQUIRE( result );
    CHECK( result->servers.empty() );
    CHECK_FALSE( result->cancelled );
    REQUIRE( result->unanswered.size() == 1 );
    CHECK( result->unanswered.front().reason.contains( QStringLiteral( "no answer within" ) ) );
}

TEST_CASE( "ai local setup adds the local endpoint address unless it is already probed", "[ai][setup]" )
{
    const auto defaults = defaultDetectTargets();
    const auto count = defaults.size();
    // The same base URL as a default target, also written with /v1.
    CHECK( withLocalEndpoint( defaults, QStringLiteral( "http://127.0.0.1:11434" ) ).size() == count );
    CHECK( withLocalEndpoint( defaults, QStringLiteral( "http://127.0.0.1:11434/v1" ) ).size() == count );
    // localhost may be a server listening only on ::1: probed itself.
    CHECK( withLocalEndpoint( defaults, QStringLiteral( "http://localhost:11434/v1" ) ).size() == count + 1 );
    CHECK( withLocalEndpoint( defaults, QString{} ).size() == count );
    // Not this PC: never added.
    CHECK( withLocalEndpoint( defaults, QStringLiteral( "http://192.168.1.5:11434" ) ).size() == count );
    // Another port, scheme or base path is another server.
    for ( const auto* url : { "http://127.0.0.1:9000", "https://127.0.0.1:8080", "http://127.0.0.1:8080/model" } ) {
        const auto targets = withLocalEndpoint( defaults, QString::fromLatin1( url ) );
        REQUIRE( targets.size() == count + 1 );
        CHECK( targets.back().baseUrl == normalizedBaseUrl( QUrl( QString::fromLatin1( url ) ) ) );
    }
    // On an engine's default port the engine is the guess.
    CHECK( withLocalEndpoint( defaults, QStringLiteral( "https://127.0.0.1:8080" ) ).back().engineId
           == QStringLiteral( "llamacpp" ) );
    CHECK( withLocalEndpoint( {}, QStringLiteral( "http://127.0.0.1:9000" ) ).back().engineId.isEmpty() );
}

TEST_CASE( "ai local setup detection can be cancelled or outlived", "[ai][setup]" )
{
    RoutedHttpServer silent;
    silent.routeNever( "GET /v1/models" );

    SECTION( "cancel reports at once" )
    {
        LocalServerDetector detector( ProbeTimeoutThatNeverFires );
        std::optional<DetectionResult> result;
        auto cancel = detector.detect( { { QString{}, silent.baseUrl() } },
                                       [ &result ]( const DetectionResult& done ) { result = done; } );
        REQUIRE( waitUntil( [ &silent ] { return !silent.requests.empty(); } ) );
        cancel();
        REQUIRE( result );
        CHECK( result->cancelled );
        cancel(); // safe after the end
    }
    SECTION( "a destroyed detector never calls back" )
    {
        bool called = false;
        {
            LocalServerDetector detector( ProbeTimeoutThatNeverFires );
            detector.detect( { { QString{}, silent.baseUrl() } },
                             [ &called ]( const DetectionResult& ) { called = true; } );
            REQUIRE( waitUntil( [ &silent ] { return !silent.requests.empty(); } ) );
        }
        waitUntil( [] { return false; }, 100 );
        CHECK_FALSE( called );
    }
    SECTION( "no targets still reports, later" )
    {
        LocalServerDetector detector;
        std::optional<DetectionResult> result;
        detector.detect( {}, [ &result ]( const DetectionResult& done ) { result = done; } );
        CHECK_FALSE( result ); // never from inside detect()
        REQUIRE( waitUntil( [ &result ] { return result.has_value(); } ) );
        CHECK( result->servers.empty() );
    }
}

TEST_CASE( "ai model catalog", "[ai][setup]" )
{
    const auto& builtIn = builtInModelCatalog();
    REQUIRE( builtIn.models.size() >= 4 );
    CHECK( builtIn.source == QStringLiteral( "built-in" ) );
    CHECK( std::any_of( builtIn.models.begin(), builtIn.models.end(),
                        []( const CatalogModel& model ) { return model.embedding; } ) );
    for ( const auto& model : builtIn.models ) {
        CHECK( model.url.startsWith( QStringLiteral( "https://" ) ) );
        CHECK( model.get.contains( QStringLiteral( "ollama" ) ) );
    }

    QString error;
    CHECK_FALSE( parseModelCatalog( "[]", &error ) );
    CHECK_FALSE( parseModelCatalog( R"({"version":2,"models":[]})", &error ) );
    CHECK( error.contains( QStringLiteral( "version" ) ) );
    CHECK_FALSE( parseModelCatalog( R"({"version":1,"models":[]})", &error ) );
    CHECK_FALSE( parseModelCatalog(
        R"({"version":1,"models":[{"id":"a","name":"A","kind":"vision","sizeGiB":1,"gpuGiB":0,"ramGiB":2,"get":{"ollama":"x"}}]})", &error ) );
    CHECK( error.contains( QStringLiteral( "kind" ) ) );
    CHECK_FALSE( parseModelCatalog(
        R"({"version":1,"models":[{"id":"a","name":"A","kind":"chat","sizeGiB":0,"gpuGiB":0,"ramGiB":2,"get":{"ollama":"x"}}]})", &error ) );
    CHECK( error.contains( QStringLiteral( "positive" ) ) );
    CHECK_FALSE( parseModelCatalog(
        R"({"version":1,"models":[{"id":"a","name":"A",)" ENTRY_A R"(},)"
        R"({"id":"a","name":"B",)" ENTRY_A R"(}]})", &error ) );
    CHECK( error.contains( QStringLiteral( "twice" ) ) );
    // A missing or mistyped size never quietly becomes 0.
    CHECK_FALSE( parseModelCatalog(
        R"({"version":1,"models":[{"id":"a","name":"A","kind":"chat","sizeGiB":1,"ramGiB":2,"get":{"ollama":"x"}}]})", &error ) );
    CHECK( error.contains( QStringLiteral( "gpuGiB must be a number" ) ) );
    CHECK_FALSE( parseModelCatalog(
        R"({"version":1,"models":[{"id":"a","name":"A","kind":"chat","sizeGiB":1,"gpuGiB":"4","ramGiB":2,"get":{"ollama":"x"}}]})", &error ) );
    CHECK( error.contains( QStringLiteral( "gpuGiB must be a number" ) ) );
    // Every model says how to get it.
    CHECK_FALSE( parseModelCatalog(
        R"({"version":1,"models":[{"id":"a","name":"A","kind":"chat","sizeGiB":1,"gpuGiB":0,"ramGiB":2,"get":{"ollama":" "}}]})", &error ) );
    CHECK( error.contains( QStringLiteral( "get" ) ) );

    // Only web links are kept: a catalog file cannot put another kind of link on the page.
    const auto parsed = parseModelCatalog(
        R"({"version":1,"models":[{"id":"a","name":"A","kind":"chat","sizeGiB":1,"gpuGiB":0,"ramGiB":2,)"
        R"("url":"file:///etc/passwd","get":{"ollama":"ollama pull a","other":7}}]})", &error );
    REQUIRE( parsed );
    CHECK( parsed->models.front().url.isEmpty() );
    CHECK( parsed->models.front().get.size() == 1 );

    SECTION( "a file next to the settings replaces the built-in catalog" )
    {
        QTemporaryDir dir;
        const auto path = dir.filePath( QStringLiteral( "ai_model_catalog.json" ) );
        QString warning;
        CHECK( loadModelCatalog( path, &warning ).source == QStringLiteral( "built-in" ) );
        CHECK( warning.isEmpty() );

        QFile file( path );
        REQUIRE( file.open( QIODevice::WriteOnly ) );
        file.write( R"({"version":1,"models":[{"id":"tiny","name":"Tiny","kind":"chat","sizeGiB":0.5,"gpuGiB":1,"ramGiB":1,"get":{"ollama":"ollama pull tiny"}}]})" );
        file.close();
        const auto loaded = loadModelCatalog( path, &warning );
        CHECK( loaded.source == path );
        REQUIRE( loaded.models.size() == 1 );
        CHECK( warning.isEmpty() );

        REQUIRE( file.open( QIODevice::WriteOnly | QIODevice::Truncate ) );
        file.write( "{ broken" );
        file.close();
        CHECK( loadModelCatalog( path, &warning ).source == QStringLiteral( "built-in" ) );
        CHECK( warning.contains( QStringLiteral( "was not used" ) ) );
    }
}

TEST_CASE( "ai model recommendation for the machine", "[ai][setup]" )
{
    const auto& catalog = builtInModelCatalog();

    SECTION( "the reference machine: 4 GB GPU, 32 GB RAM" )
    {
        const auto recommended = recommendModels( catalog, referenceMachine() );
        CHECK( ids( recommended )
               == std::vector<QString>{ "qwen3-4b/gpu", "qwen3-30b-a3b/offload", "qwen3-8b/offload",
                                        "nomic-embed-text-v1.5/gpu" } );
        CHECK( recommended.front().reason.contains( QStringLiteral( "wholly on the GPU" ) ) );
        CHECK( recommended[ 1 ].reason.contains( QStringLiteral( "part runs on the GPU" ) ) );
        const auto map = recommended.front().toVariantMap();
        CHECK( map.value( "fit" ).toString() == QStringLiteral( "gpu" ) );
        CHECK( map.value( "get" ).toMap().value( "ollama" ).toString()
               == QStringLiteral( "ollama pull qwen3:4b" ) );
    }
    SECTION( "no GPU memory reported, 16 GB RAM" )
    {
        MachineInfo machine;
        machine.ramBytes = 16 * GiB;
        CHECK( ids( recommendModels( catalog, machine ) )
               == std::vector<QString>{ "qwen3-8b/cpu", "qwen3-4b/cpu", "nomic-embed-text-v1.5/cpu" } );
    }
    SECTION( "Apple silicon, 16 GB unified memory" )
    {
        MachineInfo machine;
        machine.ramBytes = 16 * GiB;
        machine.unifiedMemory = true;
        const auto recommended = recommendModels( catalog, machine );
        CHECK( ids( recommended )
               == std::vector<QString>{ "qwen3-8b/gpu", "nomic-embed-text-v1.5/gpu" } );
        CHECK( recommended.front().reason.contains( QStringLiteral( "unified memory" ) ) );
    }
    SECTION( "a 24 GB GPU runs the mixture of experts model on the GPU" )
    {
        MachineInfo machine;
        machine.ramBytes = 64 * GiB;
        machine.gpuMemoryBytes = 24 * GiB;
        CHECK( ids( recommendModels( catalog, machine ) )
               == std::vector<QString>{ "qwen3-30b-a3b/gpu", "nomic-embed-text-v1.5/gpu" } );
    }
    SECTION( "a model not meant for the GPU runs on the CPU even with a GPU" )
    {
        QString error;
        const auto custom = parseModelCatalog(
            R"({"version":1,"models":[{"id":"cpu-only","name":"CPU only","kind":"chat","sizeGiB":2,)"
            R"("gpuGiB":0,"ramGiB":4,"get":{"ollama":"ollama pull cpu-only"}}]})", &error );
        REQUIRE( custom );
        const auto recommended = recommendModels( *custom, referenceMachine() );
        CHECK( ids( recommended ) == std::vector<QString>{ "cpu-only/cpu" } );
    }
    SECTION( "nothing fits" )
    {
        CHECK( recommendModels( catalog, MachineInfo{} ).empty() );
    }
    // The machine this test runs on reports some RAM.
    CHECK( detectMachine().ramBytes > 0 );
}

TEST_CASE( "ai speed test summary", "[ai][setup]" )
{
    Usage usage;
    CHECK( speedSummary( 1300, usage ) == QStringLiteral( "Connected in 1.3 s." ) );
    usage.outputTokens = 40;
    CHECK( speedSummary( 1300, usage ) == QStringLiteral( "Connected in 1.3 s, about 31 tokens/s." ) );
    usage.outputTokens = 3; // too few to measure
    CHECK( speedSummary( 250, usage ) == QStringLiteral( "Connected in 0.3 s." ) );
    const auto request = speedTestRequest();
    REQUIRE( request.messages.size() == 1 );
    CHECK( request.maxOutputTokens > 0 );
}

TEST_CASE( "ai local setup through the service and the preferences page", "[ai][setup][ui]" )
{
    RoutedHttpServer server;
    server.route( "GET /v1/models", 200, OllamaModels );
    server.route( "GET /api/version", 200, R"({"version":"0.12.3"})" );
    server.route( "GET /api/tags", 200, OllamaTags );

    auto& service = AiService::instance();
    AiService::LocalDetectionOverrides overrides;
    // No default ports: the server is found only through the address typed on the page.
    overrides.targets = std::vector<DetectTarget>{};
    overrides.machine = referenceMachine();
    overrides.catalogPath = QString{}; // the built-in catalog
    overrides.probeTimeoutMs = ProbeTimeoutThatNeverFires;
    service.setLocalDetectionOverrides( overrides );
    CHECK( service.localSetup().state == AiService::LocalSetup::State::Idle );
    CHECK( service.localSetup().toVariantMap().value( "state" ).toString() == QStringLiteral( "idle" ) );
    // Nothing is probed before someone asks.
    CHECK( server.requests.empty() );

    auto keys = std::make_shared<MemoryAiKeyStore>();
    AiSettingsWidget page( nullptr, keys );
    page.load( ProviderSettings{} );
    auto* group = page.findChild<QGroupBox*>( QStringLiteral( "aiLocalSetupGroup" ) );
    auto* find = page.findChild<QPushButton*>( QStringLiteral( "aiFindLocalButton" ) );
    auto* list = page.findChild<QTreeWidget*>( QStringLiteral( "aiLocalServersList" ) );
    auto* models = page.findChild<QComboBox*>( QStringLiteral( "aiDetectedModelBox" ) );
    auto* use = page.findChild<QPushButton*>( QStringLiteral( "aiUseServerButton" ) );
    REQUIRE( group );
    REQUIRE( find );
    REQUIRE( list );
    REQUIRE( models );
    REQUIRE( use );
    // Offered while AI is off: it is how a local provider gets set up.
    CHECK_FALSE( group->isHidden() );
    CHECK( page.localSetupText().contains( QStringLiteral( "Nothing is probed" ) ) );
    CHECK_FALSE( use->isEnabled() );

    // Typed, not saved: Find still probes it.
    auto settingsTyped = ProviderSettings{};
    settingsTyped.kind = ProviderKind::LocalEndpoint;
    settingsTyped.localBaseUrl = server.baseUrl().toString();
    page.load( settingsTyped );
    find->click();
    CHECK( service.localSetup().state == AiService::LocalSetup::State::Running );
    CHECK_FALSE( find->isEnabled() );
    // A second start while one runs does nothing.
    CHECK_FALSE( service.startLocalDetection() );
    REQUIRE( waitUntil( [ & ] { return service.localSetup().state == AiService::LocalSetup::State::Done; } ) );
    CHECK( find->isEnabled() );
    REQUIRE( list->topLevelItemCount() == 1 );
    CHECK( list->topLevelItem( 0 )->text( 0 ).contains( QStringLiteral( "Ollama" ) ) );
    // Only chat models are offered.
    REQUIRE( models->count() == 1 );
    CHECK( models->currentData().toString() == QStringLiteral( "qwen3:4b" ) );
    CHECK( page.machineText().contains( QStringLiteral( "NVIDIA GeForce GTX 1650 Ti" ) ) );
    CHECK( page.machineText().contains( QStringLiteral( "ollama pull qwen3:4b" ) ) );
    CHECK( page.machineText().contains( QStringLiteral( "https://ollama.com/download" ) ) );

    const auto map = service.localSetup().toVariantMap();
    CHECK( map.value( "state" ).toString() == QStringLiteral( "done" ) );
    REQUIRE( map.value( "servers" ).toList().size() == 1 );
    CHECK( map.value( "servers" ).toList().front().toMap().value( "engine" ).toString()
           == QStringLiteral( "ollama" ) );
    CHECK( map.value( "recommendations" ).toList().size() == 4 );
    CHECK( map.value( "machine" ).toMap().value( "gpuName" ).toString()
           == QStringLiteral( "NVIDIA GeForce GTX 1650 Ti" ) );

    // Use fills in the local endpoint; nothing is saved until OK.
    REQUIRE( use->isEnabled() );
    use->click();
    const auto settings = page.current();
    CHECK( settings.kind == ProviderKind::LocalEndpoint );
    CHECK( settings.localBaseUrl == server.baseUrl().toString() );
    CHECK( settings.localProtocol == Protocol::OpenAi );
    CHECK( settings.localModel == QStringLiteral( "qwen3:4b" ) );
    CHECK_FALSE( settings.localDecide );
    CHECK( page.testResultText().contains( QStringLiteral( "Test connection" ) ) );
    CHECK( validate( settings ).endpoint.has_value() );

    // A new search hides the rows of the previous one until it ends.
    find->click();
    CHECK( list->topLevelItemCount() == 0 );
    CHECK_FALSE( use->isEnabled() );
    REQUIRE( waitUntil( [ & ] { return service.localSetup().state == AiService::LocalSetup::State::Done; } ) );
    CHECK( list->topLevelItemCount() == 1 );
    CHECK( list->topLevelItem( 0 )->text( 2 ) == QStringLiteral( "OpenAI" ) );
    CHECK( list->topLevelItem( 0 )->text( 3 ).contains( QStringLiteral( "qwen3:4b" ) ) );

    service.setLocalDetectionOverrides( {} );
}
