// #263 step 1: the AI provider layer (cloud and local endpoint providers, capability flags, the
// fake provider, settings and the preferences page).
#include <catch2/catch.hpp>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLineEdit>
#include <QMessageBox>
#include <QNetworkProxy>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>

#include <deque>
#include <thread>

#include "aifakeprovider.h"
#include "aihttpprovider.h"
#include "aiservice.h"
#include "aisettings.h"
#include "aisettingswidget.h"

using namespace cilogg::ai;

namespace {

// Full results (gcc -Werror=missing-field-initializers rejects partial aggregates).
ChatResult answered( const QString& text )
{
    ChatResult result;
    result.ok = true;
    result.text = text;
    return result;
}

template <typename Predicate>
bool waitUntil( Predicate done, int timeoutMs = 10000 )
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

// One-request-at-a-time HTTP server on 127.0.0.1 that records requests and replies from a script.
class TinyHttpServer {
public:
    struct Request {
        QByteArray method;
        QByteArray path;
        QMap<QByteArray, QByteArray> headers; // lower-case names
        QByteArray body;
    };
    struct Reply {
        int status = 200;
        QByteArray body;
        bool never = false;   // keep the connection open without answering
        bool trickle = false; // keep sending a byte now and then without finishing
        bool cut = false;     // announce a longer body than is sent, then close
    };

    TinyHttpServer()
    {
        REQUIRE( server_.listen( QHostAddress::LocalHost, 0 ) );
        QObject::connect( &server_, &QTcpServer::newConnection, [ this ] {
            while ( auto* socket = server_.nextPendingConnection() ) {
                auto buffer = std::make_shared<QByteArray>();
                QObject::connect( socket, &QTcpSocket::readyRead, socket, [ this, socket, buffer ] {
                    buffer->append( socket->readAll() );
                    handle( socket, *buffer );
                } );
            }
        } );
    }

    QString baseUrl() const
    {
        return QStringLiteral( "http://127.0.0.1:%1" ).arg( server_.serverPort() );
    }

    void queue( Reply reply )
    {
        replies_.push_back( std::move( reply ) );
    }
    void queue( int status, const QByteArray& body )
    {
        Reply reply;
        reply.status = status;
        reply.body = body;
        queue( reply );
    }
    void queueNever()
    {
        Reply reply;
        reply.never = true;
        queue( reply );
    }

    std::vector<Request> requests;

private:
    void handle( QTcpSocket* socket, QByteArray& buffer )
    {
        const auto headerEnd = buffer.indexOf( "\r\n\r\n" );
        if ( headerEnd < 0 ) {
            return;
        }
        Request request;
        const auto lines = buffer.left( headerEnd ).split( '\n' );
        const auto first = lines.first().trimmed().split( ' ' );
        request.method = first.value( 0 );
        request.path = first.value( 1 );
        for ( int i = 1; i < lines.size(); ++i ) {
            const auto colon = lines[ i ].indexOf( ':' );
            if ( colon > 0 ) {
                request.headers.insert( lines[ i ].left( colon ).trimmed().toLower(),
                                        lines[ i ].mid( colon + 1 ).trimmed() );
            }
        }
        const auto length = request.headers.value( "content-length" ).toInt();
        if ( buffer.size() < headerEnd + 4 + length ) {
            return;
        }
        request.body = buffer.mid( headerEnd + 4, length );
        buffer.clear();
        requests.push_back( request );

        Reply reply;
        if ( !replies_.empty() ) {
            reply = replies_.front();
            replies_.erase( replies_.begin() );
        }
        if ( reply.never ) {
            return;
        }
        if ( reply.trickle ) {
            // One byte every 300 ms of a long body: never silent, never finished.
            socket->write( "HTTP/1.1 200 X\r\nContent-Type: application/json\r\n"
                           "Content-Length: 100000\r\n\r\n{" );
            auto* timer = new QTimer( socket );
            QObject::connect( timer, &QTimer::timeout, socket, [ socket ] { socket->write( " " ); } );
            timer->start( 300 );
            return;
        }
        QByteArray response = "HTTP/1.1 " + QByteArray::number( reply.status ) + " X\r\n"
                              + "Content-Type: application/json\r\nContent-Length: "
                              + QByteArray::number( reply.body.size() + ( reply.cut ? 100 : 0 ) )
                              + "\r\nConnection: close\r\n\r\n" + reply.body;
        socket->write( response );
        socket->disconnectFromHost();
    }

    QTcpServer server_;
    std::vector<Reply> replies_;
};

ProviderSettings localSettings( const QString& url, Protocol protocol )
{
    ProviderSettings settings;
    settings.kind = ProviderKind::LocalEndpoint;
    settings.localBaseUrl = url;
    settings.localProtocol = protocol;
    settings.localModel = QStringLiteral( "qwen3" );
    return settings;
}

QJsonObject json( const QByteArray& bytes )
{
    return QJsonDocument::fromJson( bytes ).object();
}

ChatRequest oneQuestion( const QString& text )
{
    ChatRequest request;
    request.system = QStringLiteral( "You read logs." );
    request.messages.push_back( { ChatMessage::Role::User, text } );
    return request;
}

} // namespace

TEST_CASE( "ai provider is off by default and refuses nothing silently", "[ai]" )
{
    const ProviderSettings defaults;
    CHECK( defaults.kind == ProviderKind::Off );
    CHECK( defaults.privateMode );
    const auto validation = validate( defaults );
    CHECK_FALSE( validation.endpoint );
    CHECK_FALSE( validation.error.isEmpty() );
    QString error;
    CHECK_FALSE( makeProvider( defaults, {}, &error ) );
    CHECK_FALSE( error.isEmpty() );
}

TEST_CASE( "ai loopback detection never resolves names", "[ai]" )
{
    CHECK( isLoopbackUrl( QUrl( "http://localhost:8000" ) ) );
    CHECK( isLoopbackUrl( QUrl( "http://LOCALHOST:8000" ) ) );
    CHECK( isLoopbackUrl( QUrl( "http://127.0.0.1:1234/v1" ) ) );
    CHECK( isLoopbackUrl( QUrl( "http://127.8.9.10" ) ) );
    CHECK( isLoopbackUrl( QUrl( "http://[::1]:11434" ) ) );
    CHECK_FALSE( isLoopbackUrl( QUrl( "http://192.168.1.20:8000" ) ) );
    CHECK_FALSE( isLoopbackUrl( QUrl( "http://localhost.example.com" ) ) );
    CHECK_FALSE( isLoopbackUrl( QUrl( "https://api.anthropic.com" ) ) );
}

TEST_CASE( "ai private mode refuses non-loopback providers", "[ai]" )
{
    auto settings = localSettings( QStringLiteral( "http://192.168.1.20:8000" ), Protocol::OpenAi );
    auto validation = validate( settings );
    CHECK_FALSE( validation.endpoint );
    CHECK( validation.error.contains( QStringLiteral( "Private mode" ) ) );

    settings.privateMode = false;
    validation = validate( settings );
    REQUIRE( validation.endpoint );
    CHECK_FALSE( validation.endpoint->loopback );

    ProviderSettings cloud;
    cloud.kind = ProviderKind::Cloud;
    validation = validate( cloud );
    CHECK_FALSE( validation.endpoint );
    CHECK( validation.error.contains( QStringLiteral( "Private mode" ) ) );

    cloud.privateMode = false;
    validation = validate( cloud );
    REQUIRE( validation.endpoint );
    CHECK( validation.endpoint->cloud );
    CHECK( validation.endpoint->protocol == Protocol::Anthropic );
    CHECK( validation.endpoint->model == QStringLiteral( "claude-opus-5-5" ) );
    QString error;
    CHECK_FALSE( makeProvider( cloud, {}, &error ) );
    CHECK( error.contains( QStringLiteral( "API key" ) ) );
    CHECK( makeProvider( cloud, "sk-test", &error ) );

    cloud.cloudBaseUrl = QStringLiteral( "http://api.anthropic.com" );
    CHECK_FALSE( validate( cloud ).endpoint );
}

TEST_CASE( "ai endpoint validation", "[ai]" )
{
    auto settings = localSettings( QStringLiteral( "http://127.0.0.1:1234/v1/" ), Protocol::OpenAi );
    auto validation = validate( settings );
    REQUIRE( validation.endpoint );
    CHECK( validation.endpoint->baseUrl == QUrl( "http://127.0.0.1:1234" ) );
    CHECK( validation.endpoint->loopback );
    CHECK( validation.endpoint->capabilities == Capabilities{ true, false, false } );

    settings.localTools = true;
    settings.localDecide = true;
    CHECK( validate( settings ).endpoint->capabilities == Capabilities{ true, true, true } );

    settings.localModel.clear();
    CHECK_FALSE( validate( settings ).endpoint );

    settings = localSettings( QStringLiteral( "ftp://127.0.0.1" ), Protocol::OpenAi );
    CHECK_FALSE( validate( settings ).endpoint );
    settings = localSettings( QStringLiteral( "not a url" ), Protocol::OpenAi );
    CHECK_FALSE( validate( settings ).endpoint );
    settings = localSettings( QStringLiteral( "http://user:secret@127.0.0.1:8000" ),
                              Protocol::OpenAi );
    CHECK_FALSE( validate( settings ).endpoint );
}

TEST_CASE( "ai wire formats", "[ai]" )
{
    const auto request = oneQuestion( QStringLiteral( "What failed?" ) );

    const auto anthropic = wire::anthropicBody( request, QStringLiteral( "m" ), 100, true );
    CHECK( anthropic.value( "model" ).toString() == QStringLiteral( "m" ) );
    CHECK( anthropic.value( "max_tokens" ).toInt() == 100 );
    CHECK( anthropic.value( "system" ).toString() == QStringLiteral( "You read logs." ) );
    CHECK( anthropic.value( "messages" ).toArray().size() == 1 );
    CHECK_FALSE( anthropic.contains( "temperature" ) );

    const auto openAi = wire::openAiBody( request, QStringLiteral( "m" ), 100 );
    const auto messages = openAi.value( "messages" ).toArray();
    REQUIRE( messages.size() == 2 );
    CHECK( messages[ 0 ].toObject().value( "role" ).toString() == QStringLiteral( "system" ) );
    CHECK( messages[ 1 ].toObject().value( "content" ).toString()
           == QStringLiteral( "What failed?" ) );
    CHECK( openAi.value( "stream" ).toBool() == false );

    auto reply = wire::parseAnthropicReply(
        R"({"model":"m","stop_reason":"end_turn","content":[{"type":"thinking","thinking":""},
            {"type":"text","text":"Line 12 "},{"type":"text","text":"failed."}],
            "usage":{"input_tokens":10,"output_tokens":3}})" );
    CHECK( reply.ok );
    CHECK( reply.text == QStringLiteral( "Line 12 failed." ) );
    CHECK( reply.usage.inputTokens == 10 );
    CHECK( reply.usage.outputTokens == 3 );

    reply = wire::parseAnthropicReply( R"({"stop_reason":"refusal","content":[]})" );
    CHECK_FALSE( reply.ok );
    CHECK_FALSE( reply.error.isEmpty() );

    reply = wire::parseOpenAiReply(
        R"({"model":"q","choices":[{"message":{"role":"assistant","content":"Boot loop."},
            "finish_reason":"stop"}],"usage":{"prompt_tokens":7,"completion_tokens":2}})" );
    CHECK( reply.ok );
    CHECK( reply.text == QStringLiteral( "Boot loop." ) );
    CHECK( reply.usage.inputTokens == 7 );

    CHECK_FALSE( wire::parseOpenAiReply( "not json" ).ok );

    // A success status with no answer text is an error, never a blank answer.
    for ( const auto* body :
          { R"({"stop_reason":"end_turn","content":[]})",
            R"({"stop_reason":"tool_use","content":[{"type":"tool_use","id":"x","name":"f"}]})",
            R"({"stop_reason":"end_turn","content":[{"type":"text"}]})" } ) {
        reply = wire::parseAnthropicReply( body );
        CHECK_FALSE( reply.ok );
        CHECK( reply.error.contains( QStringLiteral( "no answer text" ) ) );
    }
    reply = wire::parseOpenAiReply(
        R"({"choices":[{"message":{"content":null},"finish_reason":"content_filter"}]})" );
    CHECK_FALSE( reply.ok );
    CHECK( reply.error.contains( QStringLiteral( "content_filter" ) ) );
    reply = wire::parseOpenAiReply(
        R"({"choices":[{"message":{"content":null,"refusal":"Not allowed."},"finish_reason":"stop"}]})" );
    CHECK_FALSE( reply.ok );
    CHECK( reply.error.contains( QStringLiteral( "Not allowed." ) ) );
    reply = wire::parseOpenAiReply(
        R"({"choices":[{"message":{"content":[{"type":"refusal","refusal":"No logs today."}]},
            "finish_reason":"stop"}]})" );
    CHECK_FALSE( reply.ok );
    CHECK( reply.error.contains( QStringLiteral( "No logs today." ) ) );
    reply = wire::parseOpenAiReply(
        R"({"choices":[{"message":{"tool_calls":[{"id":"t"}]},"finish_reason":"tool_calls"}]})" );
    CHECK_FALSE( reply.ok );
    CHECK( reply.error.contains( QStringLiteral( "tool_calls" ) ) );

    CHECK( wire::errorMessage( R"({"type":"error","error":{"type":"x","message":"bad key"}})" )
           == QStringLiteral( "bad key" ) );
}

TEST_CASE( "ai System One decisions", "[ai]" )
{
    DecideRequest request;
    request.state = QStringLiteral( "boot... boot... boot..." );
    request.questions.push_back( { QStringLiteral( "kind" ), DecideQuestion::Type::Choice,
                                   QStringLiteral( "What happened?" ),
                                   { QStringLiteral( "normal boot" ),
                                     QStringLiteral( "boot loop" ) } } );
    request.questions.push_back(
        { QStringLiteral( "new" ), DecideQuestion::Type::YesNo, QStringLiteral( "New issue?" ), {} } );

    const auto body = wire::systemOneBody( request, QStringLiteral( "jev" ) );
    const auto questions = body.value( "questions" ).toObject();
    CHECK( questions.value( "kind" ).toObject().value( "type" ).toString()
           == QStringLiteral( "choice" ) );
    CHECK( questions.value( "kind" ).toObject().value( "criteria" ).toObject().contains(
        QStringLiteral( "boot loop" ) ) );
    CHECK( questions.value( "new" ).toObject().value( "type" ).toString()
           == QStringLiteral( "noul" ) );

    const auto result = wire::parseSystemOneReply(
        request, R"({"answers":{"kind":{"type":"choice","choice":"boot loop",
            "probabilities":{"normal boot":0.1,"boot loop":0.9},"confidence":0.8},
            "new":{"type":"noul","noul":0.25}}})" );
    REQUIRE( result.ok );
    CHECK( result.native );
    CHECK( result.answers[ 0 ].choice == QStringLiteral( "boot loop" ) );
    CHECK( result.answers[ 0 ].probabilities.value( QStringLiteral( "boot loop" ) ) == Approx( 0.9 ) );
    CHECK( result.answers[ 1 ].yes == Approx( 0.25 ) );

    CHECK_FALSE( wire::parseSystemOneReply(
                     request, R"({"answers":{"kind":{"choice":"other"},"new":{"noul":1}}})" )
                     .ok );
    // Malformed answers are errors, not results: a yes/no answer needs a probability in 0..1,
    // a choice needs a probability in 0..1 for each of its labels and nothing else.
    const auto reply = []( const QString& kind, const QString& yes ) {
        return QStringLiteral( R"({"answers":{"kind":%1,"new":%2}})" ).arg( kind, yes ).toUtf8();
    };
    const auto goodKind = QStringLiteral(
        R"({"choice":"boot loop","probabilities":{"normal boot":0.1,"boot loop":0.9}})" );
    const auto goodYes = QStringLiteral( R"({"noul":0.5})" );
    CHECK( wire::parseSystemOneReply( request, reply( goodKind, goodYes ) ).ok );
    for ( const auto& yes : { R"({"type":"noul"})", R"({"noul":"0.5"})", R"({"noul":1.5})" } ) {
        CHECK_FALSE( wire::parseSystemOneReply( request, reply( goodKind, yes ) ).ok );
    }
    for ( const auto& kind :
          { R"({"choice":"boot loop"})",
            R"({"choice":"boot loop","probabilities":{"normal boot":"x","boot loop":0.9}})",
            R"({"choice":"boot loop","probabilities":{"normal boot":-0.1,"boot loop":1.1}})",
            R"({"choice":"boot loop","probabilities":{"boot loop":1}})",
            R"({"choice":"boot loop","probabilities":{"normal boot":0,"boot loop":1,"x":0}})",
            R"({"choice":"boot loop","probabilities":{"normal boot":0.7,"boot loop":0.3}})",
            R"({"choice":"boot loop","probabilities":{"normal boot":0.9,"boot loop":0.9}})",
            R"({"choice":"boot loop","probabilities":{"normal boot":0.1,"boot loop":0.9},
                "confidence":"high"})",
            // A coin flip reported as certain.
            R"({"choice":"boot loop","probabilities":{"normal boot":0.5,"boot loop":0.5},
                "confidence":1.0})" } ) {
        CHECK_FALSE( wire::parseSystemOneReply( request, reply( kind, goodYes ) ).ok );
    }
    const auto confident = QStringLiteral(
        R"({"choice":"boot loop","probabilities":{"normal boot":0.1,"boot loop":0.9},
            "confidence":0.9})" );
    const auto parsed = wire::parseSystemOneReply( request, reply( confident, goodYes ) );
    REQUIRE( parsed.ok );
    CHECK( parsed.answers[ 0 ].confidence == Approx( 0.9 ) );
}

TEST_CASE( "ai decide falls back to a prompt without the decide capability", "[ai]" )
{
    FakeAiProvider provider( { true, false, false } );
    provider.setSynchronous( true );
    provider.queueChat( answered( QStringLiteral( "Sure: ```{\"kind\": {\"choice\": \"boot loop\", "
                                                  "\"confidence\": 0.7}, \"new\": {\"yes\": 0.1}}```" ) ) );

    DecideRequest request;
    request.state = QStringLiteral( "log text" );
    request.questions.push_back( { QStringLiteral( "kind" ), DecideQuestion::Type::Choice, {},
                                   { QStringLiteral( "normal boot" ),
                                     QStringLiteral( "boot loop" ) } } );
    request.questions.push_back( { QStringLiteral( "new" ), DecideQuestion::Type::YesNo, {}, {} } );

    DecideResult result;
    provider.decide( request, [ &result ]( const DecideResult& r ) { result = r; } );
    REQUIRE( result.ok );
    CHECK_FALSE( result.native );
    CHECK( result.answers[ 0 ].choice == QStringLiteral( "boot loop" ) );
    CHECK( result.answers[ 0 ].confidence == Approx( 0.7 ) );
    CHECK( result.answers[ 1 ].yes == Approx( 0.1 ) );
    REQUIRE( provider.chatRequests().size() == 1 );
    CHECK( provider.chatRequests()[ 0 ].messages[ 0 ].text.contains( QStringLiteral( "log text" ) ) );
    CHECK( provider.decideRequests().empty() );

    provider.queueChat( answered( QStringLiteral( "{\"kind\": {\"choice\": \"maybe\"}, \"new\": "
                                                  "{\"yes\": 1}}" ) ) );
    provider.decide( request, [ &result ]( const DecideResult& r ) { result = r; } );
    CHECK_FALSE( result.ok );

    // Out-of-range values are errors, never clamped into certain answers.
    for ( const auto* answer :
          { R"({"kind": {"choice": "boot loop"}, "new": {"yes": -1}})",
            R"({"kind": {"choice": "boot loop"}, "new": {"yes": 2}})",
            R"({"kind": {"choice": "boot loop", "confidence": 1.5}, "new": {"yes": 0.5}})",
            R"({"kind": {"choice": "boot loop", "confidence": "high"}, "new": {"yes": 0.5}})" } ) {
        provider.queueChat( answered( QString::fromUtf8( answer ) ) );
        result = {};
        provider.decide( request, [ &result ]( const DecideResult& r ) { result = r; } );
        CHECK_FALSE( result.ok );
    }

    FakeAiProvider native( { true, false, true } );
    native.setSynchronous( true );
    native.decide( request, [ &result ]( const DecideResult& r ) { result = r; } );
    CHECK( result.ok );
    CHECK( result.native );
    CHECK( native.decideRequests().size() == 1 );
    CHECK( native.chatRequests().empty() );
}

TEST_CASE( "ai fake provider answers asynchronously and can be cancelled", "[ai]" )
{
    FakeAiProvider provider;
    int calls = 0;
    ChatResult result;
    provider.chat( oneQuestion( QStringLiteral( "a" ) ), [ & ]( const ChatResult& r ) {
        ++calls;
        result = r;
    } );
    CHECK( calls == 0 );
    REQUIRE( waitUntil( [ & ] { return calls == 1; } ) );
    CHECK( result.ok );

    auto cancel = provider.chat( oneQuestion( QStringLiteral( "b" ) ), [ & ]( const ChatResult& r ) {
        ++calls;
        result = r;
    } );
    cancel();
    CHECK( calls == 2 );
    CHECK( result.error == QStringLiteral( "Cancelled." ) );
    cancel();
    waitUntil( [] { return false; }, 50 );
    CHECK( calls == 2 );

    // A provider destroyed before it answers never calls back, not even through a kept Cancel.
    Cancel kept;
    {
        FakeAiProvider shortLived;
        kept = shortLived.chat( oneQuestion( QStringLiteral( "c" ) ),
                                [ & ]( const ChatResult& ) { ++calls; } );
    }
    waitUntil( [] { return false; }, 50 );
    kept();
    CHECK( calls == 2 );
}

TEST_CASE( "ai local endpoint over HTTP, OpenAI protocol", "[ai]" )
{
    TinyHttpServer server;
    server.queue( 200, R"({"model":"qwen3","choices":[{"message":{"content":"OK"},
                     "finish_reason":"stop"}]})" );
    auto settings = localSettings( server.baseUrl() + QStringLiteral( "/v1" ), Protocol::OpenAi );
    settings.localDecide = true;
    QString error;
    auto provider = makeProvider( settings, "local-key", &error );
    REQUIRE( provider );
    CHECK( provider->isLocal() );
    // A loopback endpoint never goes through a proxy; a remote one keeps the system proxy.
    auto* http = dynamic_cast<HttpAiProvider*>( provider.get() );
    REQUIRE( http );
    CHECK( http->proxy().type() == QNetworkProxy::NoProxy );
    auto remote = localSettings( QStringLiteral( "http://192.0.2.10:8000" ), Protocol::OpenAi );
    remote.privateMode = false;
    auto remoteProvider = makeProvider( remote, {}, nullptr );
    REQUIRE( remoteProvider );
    CHECK( dynamic_cast<HttpAiProvider*>( remoteProvider.get() )->proxy().type()
           == QNetworkProxy::DefaultProxy );
    CHECK( provider->capabilities() == Capabilities{ true, false, true } );

    std::optional<ChatResult> result;
    provider->chat( oneQuestion( QStringLiteral( "ping" ) ),
                    [ & ]( const ChatResult& r ) { result = r; } );
    REQUIRE( waitUntil( [ & ] { return result.has_value(); } ) );
    CHECK( result->ok );
    CHECK( result->text == QStringLiteral( "OK" ) );
    REQUIRE( server.requests.size() == 1 );
    const auto& request = server.requests[ 0 ];
    CHECK( request.method == "POST" );
    CHECK( request.path == "/v1/chat/completions" );
    CHECK( request.headers.value( "authorization" ) == "Bearer local-key" );
    CHECK_FALSE( request.headers.contains( "x-api-key" ) );
    CHECK( json( request.body ).value( "model" ).toString() == QStringLiteral( "qwen3" ) );

    // Native decisions go to /v1/systemone.
    server.queue( 200, R"({"answers":{"ok":{"type":"noul","noul":0.9}}})" );
    DecideRequest decide;
    decide.state = QStringLiteral( "x" );
    decide.questions.push_back( { QStringLiteral( "ok" ), DecideQuestion::Type::YesNo, {}, {} } );
    std::optional<DecideResult> decided;
    provider->decide( decide, [ & ]( const DecideResult& r ) { decided = r; } );
    REQUIRE( waitUntil( [ & ] { return decided.has_value(); } ) );
    CHECK( decided->ok );
    CHECK( decided->native );
    CHECK( decided->answers[ 0 ].yes == Approx( 0.9 ) );
    CHECK( server.requests.back().path == "/v1/systemone" );
}

TEST_CASE( "ai local endpoint over HTTP, Anthropic protocol and errors", "[ai]" )
{
    TinyHttpServer server;
    server.queue( 200, R"({"model":"m","stop_reason":"end_turn",
                     "content":[{"type":"text","text":"Fine."}]})" );
    server.queue( 401, R"({"type":"error","error":{"type":"auth","message":"invalid x-api-key"}})" );
    server.queueNever();
    auto provider
        = makeProvider( localSettings( server.baseUrl(), Protocol::Anthropic ), "k", nullptr );
    REQUIRE( provider );

    std::optional<ChatResult> result;
    provider->chat( oneQuestion( QStringLiteral( "ping" ) ),
                    [ & ]( const ChatResult& r ) { result = r; } );
    REQUIRE( waitUntil( [ & ] { return result.has_value(); } ) );
    CHECK( result->ok );
    CHECK( result->text == QStringLiteral( "Fine." ) );
    const auto& request = server.requests[ 0 ];
    CHECK( request.path == "/v1/messages" );
    CHECK( request.headers.value( "x-api-key" ) == "k" );
    CHECK( request.headers.value( "anthropic-version" ) == wire::LocalAnthropicVersion );
    CHECK_FALSE( request.headers.contains( "authorization" ) );

    result.reset();
    provider->chat( oneQuestion( QStringLiteral( "ping" ) ),
                    [ & ]( const ChatResult& r ) { result = r; } );
    REQUIRE( waitUntil( [ & ] { return result.has_value(); } ) );
    CHECK_FALSE( result->ok );
    CHECK( result->error == QStringLiteral( "HTTP 401: invalid x-api-key" ) );

    result.reset();
    auto cancel = provider->chat( oneQuestion( QStringLiteral( "hang" ) ),
                                  [ & ]( const ChatResult& r ) { result = r; } );
    REQUIRE( waitUntil( [ & ] { return server.requests.size() == 3; } ) );
    cancel();
    REQUIRE( waitUntil( [ & ] { return result.has_value(); } ) );
    CHECK_FALSE( result->ok );
    CHECK( result->error == QStringLiteral( "Cancelled." ) );
}

TEST_CASE( "ai request timeout is a deadline, not only an idle timeout", "[ai]" )
{
    TinyHttpServer server;
    TinyHttpServer::Reply trickle;
    trickle.trickle = true;
    server.queue( trickle );
    auto settings = localSettings( server.baseUrl(), Protocol::OpenAi );
    settings.timeoutSeconds = ProviderSettings::MinTimeoutSeconds;
    auto provider = makeProvider( settings, {}, nullptr );
    REQUIRE( provider );
    std::optional<ChatResult> result;
    provider->chat( oneQuestion( QStringLiteral( "slow" ) ),
                    [ & ]( const ChatResult& r ) { result = r; } );
    REQUIRE( waitUntil( [ & ] { return result.has_value(); }, 20000 ) );
    CHECK_FALSE( result->ok );
    CHECK( result->error == QStringLiteral( "No answer within 5 s." ) );
}

TEST_CASE( "ai provider kept alive only by its own callback is released safely", "[ai]" )
{
    // A caller (the Ask AI service) may hold the provider only in the answer callback, so the
    // provider is destroyed while its reply is being deleted. It must not delete that reply again.
    const QByteArray okBody = R"({"choices":[{"message":{"content":"OK"},"finish_reason":"stop"}]})";
    TinyHttpServer server;
    for ( int round = 0; round < 5; ++round ) {
        server.queue( 200, okBody );
    }
    for ( int round = 0; round < 10; ++round ) {
        // Even rounds: nothing listens on port 1, the connection is refused.
        const auto url = round % 2 == 0 ? QStringLiteral( "http://127.0.0.1:1" ) : server.baseUrl();
        std::optional<ChatResult> result;
        {
            std::shared_ptr<AiProvider> provider
                = makeProvider( localSettings( url, Protocol::OpenAi ), {}, nullptr );
            REQUIRE( provider );
            auto* raw = provider.get();
            raw->chat( oneQuestion( QStringLiteral( "q" ) ),
                       [ &result, provider ]( const ChatResult& r ) { result = r; } );
        }
        REQUIRE( waitUntil( [ & ] { return result.has_value(); } ) );
        CHECK( result->ok == ( round % 2 == 1 ) );
        waitUntil( [] { return false; }, 100 ); // the deferred deletions run here
    }

    // A provider destroyed before its reply arrives never calls back.
    server.queueNever();
    int calls = 0;
    {
        auto provider = makeProvider( localSettings( server.baseUrl(), Protocol::OpenAi ), {},
                                      nullptr );
        REQUIRE( provider );
        provider->chat( oneQuestion( QStringLiteral( "hang" ) ),
                        [ &calls ]( const ChatResult& ) { ++calls; } );
        const auto before = server.requests.size();
        REQUIRE( waitUntil( [ & ] { return server.requests.size() > before; } ) );
    }
    waitUntil( [] { return false; }, 200 );
    CHECK( calls == 0 );
}

TEST_CASE( "ai cut or oversized replies are errors, never parsed", "[ai]" )
{
    const QByteArray okBody = R"({"choices":[{"message":{"content":"OK"},"finish_reason":"stop"}]})";
    TinyHttpServer server;
    // A success status, a valid-looking body, then the connection drops before the announced end.
    TinyHttpServer::Reply cut;
    cut.body = okBody;
    cut.cut = true;
    server.queue( cut );
    server.queue( 200, okBody + QByteArray( 4096, ' ' ) );
    server.queue( 200, okBody );
    auto provider = makeProvider( localSettings( server.baseUrl(), Protocol::OpenAi ), {}, nullptr );
    REQUIRE( provider );
    auto* http = dynamic_cast<HttpAiProvider*>( provider.get() );
    REQUIRE( http );
    CHECK( HttpAiProvider::DefaultMaxReplyBytes == 16 * 1024 * 1024 );

    std::optional<ChatResult> result;
    const auto ask = [ & ] {
        result.reset();
        provider->chat( oneQuestion( QStringLiteral( "q" ) ),
                        [ & ]( const ChatResult& r ) { result = r; } );
        return waitUntil( [ & ] { return result.has_value(); } );
    };
    REQUIRE( ask() );
    CHECK_FALSE( result->ok );
    CHECK_FALSE( result->error.isEmpty() );

    http->setMaxReplyBytes( 1024 );
    REQUIRE( ask() );
    CHECK_FALSE( result->ok );
    CHECK( result->error.startsWith( QStringLiteral( "The reply is larger than" ) ) );

    // The same endpoint still answers a reply within the limit.
    REQUIRE( ask() );
    CHECK( result->ok );
    CHECK( result->text == QStringLiteral( "OK" ) );
}

#if defined( Q_OS_LINUX )
TEST_CASE( "ai system key store works without a D-Bus session", "[ai]" )
{
    // A desktop session has a credential service that may be locked: this covers headless Linux
    // and CI containers, where libsecret can be loaded but no session bus exists.
    if ( !qEnvironmentVariableIsEmpty( "DBUS_SESSION_BUS_ADDRESS" ) ) {
        SUCCEED( "a D-Bus session exists" );
        return;
    }
    auto store = createSystemAiKeyStore();
    const auto slot = QStringLiteral( "local http://127.0.0.1:65000" );
    // Listed as holding a key, so the read goes to the store itself.
    auto& configuration = AiConfiguration::isInitialized() ? AiConfiguration::get()
                                                           : AiConfiguration::getSynced();
    configuration.setStoredKey( slot, true );
    std::optional<AiKeyStore::Status> status;
    std::optional<QByteArray> key;
    store->read( slot, [ & ]( std::optional<QByteArray> read, AiKeyStore::Status s ) {
        key = read;
        status = s;
    } );
    REQUIRE( waitUntil( [ & ] { return status.has_value(); } ) );
    CHECK( status->error.isEmpty() ); // no key, not a failure: a keyless endpoint can be asked
    CHECK_FALSE( key.has_value() );

    // With a credential store in the build, Forget cannot reach a key stored there earlier and
    // says so; a build without one keeps keys only in memory, where Forget removes them.
    status.reset();
    store->remove( slot, [ & ]( AiKeyStore::Status s ) { status = s; } );
    REQUIRE( waitUntil( [ & ] { return status.has_value(); } ) );
    if ( detail::platformHasCredentialStore() ) {
        CHECK( status->error.contains( QStringLiteral( "cannot be reached" ) ) );
    }
    else {
        CHECK( status->error.isEmpty() );
    }
    CHECK( status->sessionOnly );
    configuration.setStoredKey( slot, false );
}
#endif

TEST_CASE( "ai system key store does not ask the credential store for a slot without a key", "[ai]" )
{
    // A local endpoint without a key must not open a keychain or wallet: the read answers at
    // once, with no key and no error, without a job in the credential store.
    auto store = createSystemAiKeyStore();
    const auto slot = QStringLiteral( "local http://127.0.0.1:65001" );
    auto& configuration = AiConfiguration::isInitialized() ? AiConfiguration::get()
                                                           : AiConfiguration::getSynced();
    REQUIRE_FALSE( configuration.hasStoredKey( slot ) );
    bool answered = false;
    store->read( slot, [ & ]( std::optional<QByteArray> key, AiKeyStore::Status status ) {
        answered = true;
        CHECK_FALSE( key.has_value() );
        CHECK( status.error.isEmpty() );
    } );
    CHECK( answered ); // synchronously: nothing was started

    // The list of slots holds names only and survives a save.
    configuration.setStoredKey( slot, true );
    CHECK( configuration.hasStoredKey( slot ) );
    configuration.setStoredKey( slot, false );
    CHECK_FALSE( configuration.hasStoredKey( slot ) );
}

TEST_CASE( "ai key store runs the operations on a slot in order", "[ai]" )
{
    // Every operation finishes only when the test says so.
    struct ManualStore final : AiKeyStore {
        std::vector<QString> started;
        // A deque: finishing one operation starts the next, which appends while it runs.
        std::deque<std::function<void()>> finish;
        void read( const QString& slot, ReadDone done ) override
        {
            started.push_back( QStringLiteral( "read " ) + slot );
            finish.push_back( [ this, done ] { done( value, {} ); } );
        }
        void write( const QString& slot, const QByteArray& key, Done done ) override
        {
            started.push_back( QStringLiteral( "write " ) + slot + QLatin1Char( ' ' )
                               + QString::fromUtf8( key ) );
            finish.push_back( [ this, key, done ] {
                value = key;
                done( {} );
            } );
        }
        void remove( const QString& slot, Done done ) override
        {
            started.push_back( QStringLiteral( "remove " ) + slot );
            finish.push_back( [ this, done ] {
                value.reset();
                done( {} );
            } );
        }
        std::optional<QByteArray> value;
    };
    auto inner = std::make_shared<ManualStore>();
    SerializedAiKeyStore store( inner );
    std::vector<QString> done;
    std::optional<QByteArray> readKey;

    // Apply with key A, then key B before A is stored: B starts only after A finished, so B is
    // what stays; the read that follows sees B.
    store.write( "s", "A", [ & ]( AiKeyStore::Status ) { done.push_back( "A" ); } );
    store.write( "s", "B", [ & ]( AiKeyStore::Status ) { done.push_back( "B" ); } );
    store.read( "s", [ & ]( std::optional<QByteArray> key, AiKeyStore::Status ) {
        readKey = key;
        done.push_back( "read" );
    } );
    // Another slot does not wait.
    store.remove( "t", [ & ]( AiKeyStore::Status ) { done.push_back( "t" ); } );
    REQUIRE( inner->started == std::vector<QString>{ "write s A", "remove t" } );

    inner->finish[ 0 ]();
    REQUIRE( inner->started.size() == 3 );
    CHECK( inner->started[ 2 ] == QStringLiteral( "write s B" ) );
    inner->finish[ 1 ]();
    inner->finish[ 2 ]();
    REQUIRE( inner->started.size() == 4 );
    CHECK( inner->started[ 3 ] == QStringLiteral( "read s" ) );
    inner->finish[ 3 ]();
    CHECK( done == std::vector<QString>{ "A", "t", "B", "read" } );
    CHECK( readKey == QByteArray( "B" ) );

    // A store that answers at once still runs everything, in order.
    SerializedAiKeyStore immediate( std::make_shared<MemoryAiKeyStore>() );
    std::vector<QString> order;
    immediate.write( "s", "1", [ & ]( AiKeyStore::Status ) {
        order.push_back( "w1" );
        // Asked from inside a callback: it runs after the operation that called back.
        immediate.read( "s", [ & ]( std::optional<QByteArray> key, AiKeyStore::Status ) {
            order.push_back( "r" + QString::fromUtf8( key.value_or( "" ) ) );
        } );
    } );
    immediate.write( "s", "2", [ & ]( AiKeyStore::Status ) { order.push_back( "w2" ); } );
    CHECK( order == std::vector<QString>{ "w1", "r1", "w2" } );

    // A write asked for on another thread keeps its place: a later write on the application
    // thread does not overtake it, so the later key is the one that stays.
    SerializedAiKeyStore crossThread( std::make_shared<MemoryAiKeyStore>() );
    std::thread worker( [ & ] { crossThread.write( "s", "from-worker", []( AiKeyStore::Status ) {} ); } );
    worker.join();
    crossThread.write( "s", "from-gui", []( AiKeyStore::Status ) {} );
    std::optional<QByteArray> stored;
    crossThread.read( "s", [ & ]( std::optional<QByteArray> key, AiKeyStore::Status ) {
        stored = key.value_or( "none" );
    } );
    REQUIRE( waitUntil( [ & ] { return stored.has_value(); } ) );
    CHECK( stored == QByteArray( "from-gui" ) );
}

TEST_CASE( "ai settings round-trip and keys stay out of the settings file", "[ai]" )
{
    QTemporaryDir dir;
    REQUIRE( dir.isValid() );
    const auto path = dir.filePath( QStringLiteral( "settings.ini" ) );
    auto settings = localSettings( QStringLiteral( "http://127.0.0.1:11434/v1" ), Protocol::Anthropic );
    settings.localTools = true;
    settings.timeoutSeconds = 30;
    settings.maxOutputTokens = 2000;
    settings.privateMode = false;
    {
        QSettings storage( path, QSettings::IniFormat );
        AiConfiguration configuration;
        configuration.setSettings( settings );
        configuration.saveToStorage( storage );
    }
    QSettings storage( path, QSettings::IniFormat );
    AiConfiguration loaded;
    loaded.retrieveFromStorage( storage );
    CHECK( loaded.settings() == settings );
    for ( const auto& key : storage.allKeys() ) {
        CHECK_FALSE( key.contains( QStringLiteral( "key" ), Qt::CaseInsensitive ) );
    }

    QSettings empty( dir.filePath( QStringLiteral( "empty.ini" ) ), QSettings::IniFormat );
    AiConfiguration fresh;
    fresh.retrieveFromStorage( empty );
    CHECK( fresh.settings() == ProviderSettings{} );

    // Credentials in a URL never reach the settings file.
    const auto withCredentials = dir.filePath( QStringLiteral( "credentials.ini" ) );
    {
        QSettings credentialStorage( withCredentials, QSettings::IniFormat );
        auto risky = localSettings( QStringLiteral( "http://user:hunter2@localhost:8000/v1" ),
                                    Protocol::OpenAi );
        risky.cloudBaseUrl = QStringLiteral( "https://me:Pw4Cloud9@api.anthropic.com" );
        AiConfiguration configuration;
        configuration.setSettings( risky );
        configuration.saveToStorage( credentialStorage );
    }
    QFile file( withCredentials );
    REQUIRE( file.open( QIODevice::ReadOnly ) );
    const auto text = file.readAll();
    CHECK_FALSE( text.contains( "hunter2" ) );
    CHECK_FALSE( text.contains( "Pw4Cloud9" ) );

    // A URL that does not parse (here a bad port) loses its credentials too. Its own file: the
    // one above is still open, and Windows does not let QSettings replace an open file.
    const auto malformedPath = dir.filePath( QStringLiteral( "malformed.ini" ) );
    {
        QSettings malformedStorage( malformedPath, QSettings::IniFormat );
        auto malformed = localSettings( QStringLiteral( "http://user:Pw4Bad7@localhost:invalid/v1" ),
                                        Protocol::OpenAi );
        AiConfiguration configuration;
        configuration.setSettings( malformed );
        configuration.saveToStorage( malformedStorage );
    }
    QFile malformedFile( malformedPath );
    REQUIRE( malformedFile.open( QIODevice::ReadOnly ) );
    const auto malformedText = malformedFile.readAll();
    CHECK_FALSE( malformedText.contains( "Pw4Bad7" ) );
    CHECK( malformedText.contains( "localhost:invalid/v1" ) );

    // Only the authority's user info goes: a "://" in a query is not a scheme, and an '@' in a
    // path or query is not user info.
    CHECK( urlWithoutUserInfo( "//user:pw@localhost/v1?next=http://other" )
           == "//localhost/v1?next=http://other" );
    CHECK( urlWithoutUserInfo( "user:pw@localhost:8000/v1" ) == "localhost:8000/v1" );
    CHECK( urlWithoutUserInfo( "http://localhost/v1/user@name" ) == "http://localhost/v1/user@name" );
    CHECK( urlWithoutUserInfo( "/v1/user@name" ) == "/v1/user@name" );
    CHECK( urlWithoutUserInfo( "?contact=user@example.com" ) == "?contact=user@example.com" );
    CHECK( urlWithoutUserInfo( "http://a:b@[::1]:8000/v1" ) == "http://[::1]:8000/v1" );
    CHECK( urlWithoutUserInfo( "" ).isEmpty() );
    // A mistyped scheme does not hide the user info.
    CHECK( urlWithoutUserInfo( "https ://user:secret@localhost:8000/v1" )
           == "https ://localhost:8000/v1" );
    CHECK( urlWithoutUserInfo( "http://localhost:8000/v1?u=a@b#c@d" )
           == "http://localhost:8000/v1?u=a@b#c@d" );
    CHECK( urlWithoutUserInfo( "http://u:p@host?x=1" ) == "http://host?x=1" );
    // A "//" later in a path is not the start of the authority.
    CHECK( urlWithoutUserInfo( "user:secret@localhost:8000/v1//models" )
           == "localhost:8000/v1//models" );
    // Not a usable address, and a ':' comes before the '@': it could be a password, so the text
    // loses everything through the '@'; only an http(s) scheme is kept (an endpoint is never a
    // file path).
    CHECK( urlWithoutUserInfo( "file:/C:/models//user@name" ) == "name" );
    CHECK( urlWithoutUserInfo( "http://host:8000/a//b@c" ) == "http://host:8000/a//b@c" );
    // Malformed separators keep no credentials either.
    CHECK( urlWithoutUserInfo( "https:/user:secret@host/v1" ) == "https:/host/v1" );
    CHECK( urlWithoutUserInfo( "https:///user:secret@host" ) == "https:///host" );
    CHECK( urlWithoutUserInfo( "https:/TOKEN@host" ) == "https:/host" );
    CHECK( urlWithoutUserInfo( "http:user:pw@host" ) == "host" );
    CHECK( urlWithoutUserInfo( "localhost:8000/v1" ) == "localhost:8000/v1" );
    // Passwords with an unencoded '/', '?' or '#', or with "//" in them, are not kept either.
    CHECK( urlWithoutUserInfo( "http://bob:pa#ss@host:8000/v1" ) == "http://host:8000/v1" );
    CHECK( urlWithoutUserInfo( "http://bob:pa?ss@host/v1" ) == "http://host/v1" );
    CHECK( urlWithoutUserInfo( "http://bob:pa/ss@host/v1" ) == "http://host/v1" );
    CHECK( urlWithoutUserInfo( "bob:p//w@host" ) == "host" );
    CHECK( urlWithoutUserInfo( "john-doe:pa?ss@host/v1" ) == "host/v1" );
    CHECK( urlWithoutUserInfo( "///user:pw@host" ) == "host" );
    CHECK( urlWithoutUserInfo( "http://host/v1?q=a|b@c" ) == "http://host/v1?q=a|b@c" );
    CHECK( urlWithoutUserInfo( "host/v1//x@y" ) == "host/v1//x@y" );
    // A path with ':' and '@' (a model tag) is not user info.
    CHECK( urlWithoutUserInfo( "http://host/v1/models/llama3:8b@q4" )
           == "http://host/v1/models/llama3:8b@q4" );
    CHECK( text.contains( "localhost:8000/v1" ) );
}

TEST_CASE( "ai settings page reads no key while AI is off", "[ai][ui]" )
{
    struct CountingStore final : AiKeyStore {
        std::vector<QString> reads;
        void read( const QString& slot, ReadDone done ) override
        {
            reads.push_back( slot );
            done( std::nullopt, {} );
        }
        void write( const QString&, const QByteArray&, Done done ) override
        {
            done( {} );
        }
        void remove( const QString&, Done done ) override
        {
            done( {} );
        }
    };
    auto store = std::make_shared<CountingStore>();
    AiSettingsWidget page( nullptr, store );
    page.load( ProviderSettings{} );
    CHECK( store->reads.empty() );

    // Choosing a provider looks up only its key.
    auto* provider = page.findChild<QComboBox*>( QStringLiteral( "aiProviderBox" ) );
    provider->setCurrentIndex( provider->findData( providerKindId( ProviderKind::LocalEndpoint ) ) );
    REQUIRE_FALSE( store->reads.empty() );
    for ( const auto& slot : store->reads ) {
        CHECK( slot.startsWith( QStringLiteral( "local" ) ) );
    }
}

TEST_CASE( "ai settings page", "[ai][ui]" )
{
    auto keys = std::make_shared<MemoryAiKeyStore>();
    AiSettingsWidget page( nullptr, keys );
    page.load( ProviderSettings{} );
    auto* provider = page.findChild<QComboBox*>( QStringLiteral( "aiProviderBox" ) );
    auto* test = page.findChild<QPushButton*>( QStringLiteral( "aiTestButton" ) );
    REQUIRE( provider );
    REQUIRE( test );
    CHECK( page.current().kind == ProviderKind::Off );
    CHECK_FALSE( test->isEnabled() );
    // Local first: after Off, the local endpoint is the first choice; the cloud comes after it.
    CHECK( provider->itemData( 1 ).toString() == providerKindId( ProviderKind::LocalEndpoint ) );
    CHECK( provider->itemData( 2 ).toString() == providerKindId( ProviderKind::Cloud ) );

    auto settings = localSettings( QStringLiteral( "http://10.0.0.5:8000" ), Protocol::OpenAi );
    page.load( settings );
    CHECK( page.statusText().contains( QStringLiteral( "Private mode" ) ) );
    CHECK_FALSE( test->isEnabled() );

    settings.localBaseUrl = QStringLiteral( "http://127.0.0.1:8000" );
    page.load( settings );
    CHECK( page.current() == settings );
    CHECK( page.statusText().contains( QStringLiteral( "Local only" ) ) );
    REQUIRE( test->isEnabled() );

    // "Test connection" sends one short prompt with the typed key.
    FakeAiProvider* fake = nullptr;
    QByteArray usedKey;
    page.setProviderFactory( [ & ]( const ProviderSettings&, const QByteArray& key, QString* ) {
        usedKey = key;
        auto created = std::make_unique<FakeAiProvider>();
        fake = created.get();
        return std::unique_ptr<AiProvider>( std::move( created ) );
    } );
    page.findChild<QLineEdit*>( QStringLiteral( "aiLocalKeyEdit" ) )->setText( QStringLiteral( "typed" ) );
    std::optional<bool> ok;
    int finished = 0;
    QObject::connect( &page, &AiSettingsWidget::testFinished, [ & ]( bool value ) {
        ok = value;
        ++finished;
    } );
    test->click();
    // While the test runs a second click starts nothing; an edit of what it tests drops it.
    CHECK_FALSE( test->isEnabled() );
    test->click();
    CHECK( fake->chatRequests().size() == 1 );
    page.findChild<QLineEdit*>( QStringLiteral( "aiLocalModelEdit" ) )->setText( "qwen3-b" );
    CHECK( page.testResultText().contains( QStringLiteral( "test again" ) ) );
    CHECK( test->isEnabled() );
    waitUntil( [] { return false; }, 50 );
    CHECK( finished == 0 ); // the dropped test never reports "Connected"
    CHECK_FALSE( page.testResultText().contains( QStringLiteral( "Connected" ) ) );

    // The test of the current settings reports.
    test->click();
    REQUIRE( waitUntil( [ & ] { return ok.has_value(); } ) );
    CHECK( finished == 1 );
    CHECK( *ok );
    CHECK( test->isEnabled() );
    CHECK( usedKey == "typed" );
    REQUIRE( fake );
    CHECK( fake->chatRequests().size() == 1 );
    CHECK( page.testResultText().contains( QStringLiteral( "OK" ) ) );
    page.findChild<QLineEdit*>( QStringLiteral( "aiLocalModelEdit" ) )->setText( "qwen3" );
    // A finished result does not stay next to settings it did not test.
    CHECK_FALSE( page.testResultText().contains( QStringLiteral( "OK" ) ) );
    CHECK( page.testResultText().contains( QStringLiteral( "test again" ) ) );

    // Without a typed key the stored one is used.
    keys->write( AiKeyStore::slotFor( settings, ProviderKind::LocalEndpoint ), "stored",
                 []( AiKeyStore::Status ) {} );
    page.findChild<QLineEdit*>( QStringLiteral( "aiLocalKeyEdit" ) )->clear();
    ok.reset();
    test->click();
    REQUIRE( waitUntil( [ & ] { return ok.has_value(); } ) );
    CHECK( usedKey == "stored" );

    // A key belongs to its address: after the address changes the old key is not sent.
    page.findChild<QLineEdit*>( QStringLiteral( "aiLocalUrlEdit" ) )
        ->setText( QStringLiteral( "http://127.0.0.1:9000" ) );
    CHECK( page.findChild<QLineEdit*>( QStringLiteral( "aiLocalKeyEdit" ) )->placeholderText()
           == QStringLiteral( "not set" ) );
    ok.reset();
    test->click();
    REQUIRE( waitUntil( [ & ] { return ok.has_value(); } ) );
    CHECK( usedKey.isEmpty() );
    CHECK( AiKeyStore::slotFor( settings, ProviderKind::LocalEndpoint )
           == QStringLiteral( "local http://127.0.0.1:8000" ) );
    page.findChild<QLineEdit*>( QStringLiteral( "aiLocalUrlEdit" ) )
        ->setText( QStringLiteral( "http://127.0.0.1:8000" ) );

    // A key kept only in memory is shown as such, not as stored in the credential store.
    page.load( settings );
    CHECK( page.findChild<QLineEdit*>( QStringLiteral( "aiLocalKeyEdit" ) )
               ->placeholderText()
               .contains( QStringLiteral( "until CILogg exits" ) ) );
}

TEST_CASE( "ai key write failing after the preferences closed is still reported", "[ai][ui]" )
{
    // The store answers only after the page is gone, as after OK in the preferences.
    struct SlowFailingStore final : AiKeyStore {
        Done pending;
        void read( const QString&, ReadDone done ) override
        {
            done( std::nullopt, {} );
        }
        void write( const QString&, const QByteArray&, Done done ) override
        {
            pending = std::move( done );
        }
        void remove( const QString&, Done done ) override
        {
            pending = std::move( done );
        }
    };
    auto store = std::make_shared<SlowFailingStore>();
    // apply() saves the settings; the shared test configuration keeps AI off for other tests.
    auto& configuration = AiConfiguration::isInitialized() ? AiConfiguration::get()
                                                           : AiConfiguration::getSynced();
    const auto saved = configuration.settings();
    struct Restore {
        AiConfiguration& configuration;
        ProviderSettings settings;
        ~Restore()
        {
            configuration.setSettings( settings );
            configuration.save();
        }
    } restore{ configuration, saved };
    {
        AiSettingsWidget page( nullptr, store );
        page.load( localSettings( QStringLiteral( "http://127.0.0.1:8000" ), Protocol::OpenAi ) );
        page.findChild<QLineEdit*>( QStringLiteral( "aiLocalKeyEdit" ) )
            ->setText( QStringLiteral( "secret" ) );
        page.apply();
    }
    const auto reported = [ & ]( const AiKeyStore::Status& status ) {
        REQUIRE( store->pending );
        store->pending( status );
        QString text;
        for ( auto* widget : QApplication::topLevelWidgets() ) {
            auto* box = qobject_cast<QMessageBox*>( widget );
            if ( box && box->objectName() == QStringLiteral( "aiKeyStoreFailure" )
                 && box->isVisible() ) {
                text = box->text();
                box->close();
            }
        }
        waitUntil( [] { return false; }, 20 ); // the closed box is deleted
        return text;
    };
    CHECK( reported( { QStringLiteral( "The credential store did not accept the key." ), false } )
               .contains( QStringLiteral( "did not accept" ) ) );

    // A late fallback to memory is reported too: the key disappears when CILogg exits.
    {
        AiSettingsWidget page( nullptr, store );
        page.load( localSettings( QStringLiteral( "http://127.0.0.1:8000" ), Protocol::OpenAi ) );
        page.findChild<QLineEdit*>( QStringLiteral( "aiLocalKeyEdit" ) )
            ->setText( QStringLiteral( "secret" ) );
        page.apply();
    }
    CHECK( reported( { {}, true } ).contains( QStringLiteral( "until CILogg exits" ) ) );

    // A "Forget stored key" that fails after the preferences closed is reported too.
    {
        AiSettingsWidget page( nullptr, store );
        page.load( localSettings( QStringLiteral( "http://127.0.0.1:8000" ), Protocol::OpenAi ) );
        page.findChild<QPushButton*>( QStringLiteral( "aiForgetKeyButton" ) )->click();
    }
    CHECK( reported( { QStringLiteral( "access denied" ), false } )
               .contains( QStringLiteral( "was not removed" ) ) );
}

TEST_CASE( "ai settings page stores the key of a separate embeddings address", "[ai][ui]" )
{
    auto keys = std::make_shared<MemoryAiKeyStore>();
    // apply() saves the settings; the shared test configuration keeps AI off for other tests.
    auto& configuration = AiConfiguration::isInitialized() ? AiConfiguration::get()
                                                           : AiConfiguration::getSynced();
    struct Restore {
        AiConfiguration& configuration;
        ProviderSettings settings;
        AskSettings ask;
        ~Restore()
        {
            configuration.setSettings( settings );
            configuration.setAskSettings( ask );
            configuration.save();
            AiService::instance().reloadSettings();
        }
    } restore{ configuration, configuration.settings(), configuration.askSettings() };
    const auto stored = [ &keys ]( const QString& slot ) {
        QByteArray value;
        keys->read( slot, [ &value ]( auto key, auto ) { value = key.value_or( QByteArray{} ); } );
        return value;
    };

    AiSettingsWidget page( nullptr, keys );
    auto settings = localSettings( QStringLiteral( "http://127.0.0.1:8000" ), Protocol::OpenAi );
    settings.embeddingModel = QStringLiteral( "nomic-embed-text" );
    page.load( settings );
    auto* embeddingKey = page.findChild<QLineEdit*>( QStringLiteral( "aiEmbeddingKeyEdit" ) );
    auto* embeddingUrl = page.findChild<QLineEdit*>( QStringLiteral( "aiEmbeddingUrlEdit" ) );
    REQUIRE( embeddingKey );
    REQUIRE( embeddingUrl );
    // On the local endpoint's server the local key applies: no second key to enter.
    CHECK_FALSE( embeddingKey->isEnabled() );

    embeddingUrl->setText( QStringLiteral( "http://127.0.0.1:9000" ) );
    REQUIRE( embeddingKey->isEnabled() );
    embeddingKey->setText( QStringLiteral( "embed-secret" ) );
    page.findChild<QLineEdit*>( QStringLiteral( "aiLocalKeyEdit" ) )
        ->setText( QStringLiteral( "local-secret" ) );
    page.apply();
    const auto current = page.current();
    CHECK( AiKeyStore::embeddingSlotFor( current )
           == QStringLiteral( "local http://127.0.0.1:9000" ) );
    CHECK( stored( AiKeyStore::embeddingSlotFor( current ) ) == "embed-secret" );
    CHECK( stored( AiKeyStore::slotFor( current, ProviderKind::LocalEndpoint ) )
           == "local-secret" );
    CHECK( embeddingKey->text().isEmpty() );

    // A key typed for one embeddings address is not kept for another.
    embeddingKey->setText( QStringLiteral( "typed" ) );
    embeddingUrl->setText( QStringLiteral( "http://127.0.0.1:9100" ) );
    CHECK( embeddingKey->text().isEmpty() );
}

TEST_CASE( "ai settings page keeps keys with their address", "[ai][ui]" )
{
    // Reads answer only when the test says so, in any order.
    struct DeferredStore final : AiKeyStore {
        std::vector<std::pair<QString, ReadDone>> reads;
        void read( const QString& slot, ReadDone done ) override
        {
            reads.emplace_back( slot, std::move( done ) );
        }
        void write( const QString&, const QByteArray&, Done done ) override
        {
            done( {} );
        }
        void remove( const QString&, Done done ) override
        {
            done( {} );
        }
    };
    auto store = std::make_shared<DeferredStore>();
    AiSettingsWidget page( nullptr, store );
    page.load( localSettings( QStringLiteral( "http://127.0.0.1:8000" ), Protocol::OpenAi ) );
    auto* url = page.findChild<QLineEdit*>( QStringLiteral( "aiLocalUrlEdit" ) );
    auto* key = page.findChild<QLineEdit*>( QStringLiteral( "aiLocalKeyEdit" ) );

    // A key typed for one address is not kept when the address changes.
    key->setText( QStringLiteral( "for-8000" ) );
    url->setText( QStringLiteral( "http://127.0.0.1:9000" ) );
    CHECK( key->text().isEmpty() );

    // Out-of-order reads, including an older read of the same address: only the latest read of
    // the field counts.
    url->setText( QStringLiteral( "http://127.0.0.1:9100" ) );
    url->setText( QStringLiteral( "http://127.0.0.1:9200" ) );
    url->setText( QStringLiteral( "http://127.0.0.1:9100" ) );
    const auto latest = store->reads.size() - 1; // the last read is for the local field
    REQUIRE( store->reads[ latest ].first == QStringLiteral( "local http://127.0.0.1:9100" ) );
    store->reads[ latest ].second( std::nullopt, {} ); // the current address has no key
    for ( size_t i = 0; i < latest; ++i ) {
        store->reads[ i ].second( QByteArray( "old" ), {} ); // stale answers arrive last
    }
    CHECK( key->placeholderText() == QStringLiteral( "not set" ) );
}

TEST_CASE( "ai settings page drops a test when the key changes", "[ai][ui]" )
{
    auto keys = std::make_shared<MemoryAiKeyStore>();
    AiSettingsWidget page( nullptr, keys );
    page.load( localSettings( QStringLiteral( "http://127.0.0.1:8000" ), Protocol::OpenAi ) );
    page.setProviderFactory( []( const ProviderSettings&, const QByteArray&, QString* ) {
        return std::unique_ptr<AiProvider>( std::make_unique<FakeAiProvider>() );
    } );
    int finished = 0;
    QObject::connect( &page, &AiSettingsWidget::testFinished, [ & ]( bool ) { ++finished; } );
    auto* key = page.findChild<QLineEdit*>( QStringLiteral( "aiLocalKeyEdit" ) );
    key->setText( QStringLiteral( "first" ) );
    page.findChild<QPushButton*>( QStringLiteral( "aiTestButton" ) )->click();
    key->setText( QStringLiteral( "second" ) );
    CHECK( page.testResultText().contains( QStringLiteral( "test again" ) ) );
    // The new key can be tested right away.
    CHECK( page.findChild<QPushButton*>( QStringLiteral( "aiTestButton" ) )->isEnabled() );

    // A timeout change or "Forget stored key" also drops a running test.
    auto* test = page.findChild<QPushButton*>( QStringLiteral( "aiTestButton" ) );
    test->click();
    page.findChild<QSpinBox*>( QStringLiteral( "aiTimeoutSpin" ) )->setValue( 42 );
    CHECK( page.testResultText().contains( QStringLiteral( "test again" ) ) );
    key->clear();
    test->click();
    page.findChild<QPushButton*>( QStringLiteral( "aiForgetKeyButton" ) )->click();
    waitUntil( [] { return false; }, 50 );
    CHECK( finished == 0 );
    CHECK_FALSE( page.testResultText().contains( QStringLiteral( "Connected" ) ) );
    waitUntil( [] { return false; }, 50 );
    CHECK( finished == 0 );
}

TEST_CASE( "ai settings page stops a test when the credential store fails", "[ai][ui]" )
{
    struct FailingStore final : AiKeyStore {
        void read( const QString&, ReadDone done ) override
        {
            done( std::nullopt, { QStringLiteral( "The credential store is locked." ), false } );
        }
        void write( const QString&, const QByteArray&, Done done ) override
        {
            done( {} );
        }
        void remove( const QString&, Done done ) override
        {
            done( {} );
        }
    };
    AiSettingsWidget page( nullptr, std::make_shared<FailingStore>() );
    page.load( localSettings( QStringLiteral( "http://127.0.0.1:8000" ), Protocol::OpenAi ) );
    CHECK( page.findChild<QLineEdit*>( QStringLiteral( "aiLocalKeyEdit" ) )->placeholderText()
           == QStringLiteral( "The credential store is locked." ) );
    bool factoryCalled = false;
    page.setProviderFactory( [ & ]( const ProviderSettings&, const QByteArray&, QString* ) {
        factoryCalled = true;
        return std::unique_ptr<AiProvider>( std::make_unique<FakeAiProvider>() );
    } );
    std::optional<bool> ok;
    QObject::connect( &page, &AiSettingsWidget::testFinished, [ & ]( bool value ) { ok = value; } );
    page.findChild<QPushButton*>( QStringLiteral( "aiTestButton" ) )->click();
    REQUIRE( waitUntil( [ & ] { return ok.has_value(); } ) );
    CHECK_FALSE( *ok );
    CHECK_FALSE( factoryCalled );
    CHECK( page.testResultText().contains( QStringLiteral( "locked" ) ) );
}
