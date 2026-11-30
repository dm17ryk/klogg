// Propose Changes, slice E16e (docs/plugin-repositories.md 4.8).
#include "../helpers/fake_git_environment.h"
#include "../helpers/https_catalog_server.h"
#include <catch2/catch.hpp>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDate>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QTemporaryDir>
#include <QThread>
#include <QUrlQuery>
#include <kzip.h>

#include <QApplication>
#include <QDialog>
#include <QMessageBox>
#include <QPushButton>
#include <QTimer>
#include <QTreeWidget>

#include "githubhost.h"
#include "packcanonical.h"
#include "packexportdialog.h"
#include "plugincatalog.h"
#include "pluginmanager.h"

using namespace cilogg::plugins;

namespace {
QJsonObject packEntry( const QJsonValue& sourceRepository = QJsonValue::Undefined,
                       const QString& id = QStringLiteral( "org.example.pack" ) )
{
    QJsonObject entry{ { "id", id },
                       { "name", "Example pack" },
                       { "version", "1.0.0" },
                       { "protocol_version", 1 },
                       { "kind", "config-pack" },
                       { "url", "https://example.com/packages/org.example.pack-1.0.0.zip" },
                       { "sha256", QString( 64, QLatin1Char( 'a' ) ) },
                       { "os", "any" },
                       { "arch", "any" } };
    if ( !sourceRepository.isUndefined() ) {
        entry.insert( "source_repository", sourceRepository );
    }
    return entry;
}

CatalogRead readEntries( const QJsonArray& entries )
{
    const QJsonObject document{ { "schema_version", 1 }, { "plugins", entries } };
    return readCatalog( QJsonDocument( document ).toJson(), "team", "26.5" );
}
} // namespace

TEST_CASE( "A pack's catalog entry names where it is authored", "[plugins][E16][E16e]" )
{
    const QJsonObject github{ { "url", "https://github.com/example/packs" },
                              { "path", "packs/example" },
                              { "branch", "main" } };
    const auto read
        = readEntries( { packEntry( github ), packEntry( QJsonValue::Undefined, "org.example.plain" ) } );
    REQUIRE( read.error.isEmpty() );
    REQUIRE( read.entries.size() == 2 );
    const auto authored = sourceRepository( read.entries.at( 0 ).toObject() );
    REQUIRE( authored );
    CHECK( authored->url == "https://github.com/example/packs" );
    CHECK( authored->path == "packs/example" );
    CHECK( authored->branch == "main" );
    CHECK( !sourceRepository( read.entries.at( 1 ).toObject() ) );
    // The root of the repository, and an Azure DevOps repository.
    CHECK( sourceRepositoryError( QJsonObject{
               { "url", "https://dev.azure.com/org/proj/_git/packs" }, { "path", "" }, { "branch", "release/2.0" } } )
               .isEmpty() );
}

TEST_CASE( "A catalog entry with an unusable source_repository is left out", "[plugins][E16][E16e]" )
{
    const QJsonObject good{ { "url", "https://github.com/example/packs" },
                            { "path", "packs/example" },
                            { "branch", "main" } };
    const auto with = [ &good ]( const QString& key, const QJsonValue& value ) {
        auto changed = good;
        if ( value.isUndefined() ) {
            changed.remove( key );
        }
        else {
            changed.insert( key, value );
        }
        return changed;
    };
    const QList<QJsonValue> bad{
        QJsonValue( "https://github.com/example/packs" ),
        with( "url", "http://github.com/example/packs" ),
        with( "url", "https://user@github.com/example/packs" ),
        with( "url", "https://github.com/example/packs?x=1" ),
        with( "url", "https://github.com/example/packs#top" ),
        with( "path", "../outside" ),
        with( "path", "/packs" ),
        with( "path", "packs/" ),
        with( "path", "packs//x" ),
        with( "path", "packs\\x" ),
        with( "branch", "has space" ),
        with( "branch", "a..b" ),
        with( "branch", "-leading" ),
        with( "branch", "topic.lock" ),
        with( "branch", ".hidden" ),
        with( "branch", "x@{1}" ),
        with( "branch", "" ),
        with( "branch", QJsonValue::Undefined ),
        // Codex review of #237: every key is there; "" is the root, a missing path is a mistake.
        with( "path", QJsonValue::Undefined ),
        with( "url", QJsonValue::Undefined ),
        with( "branch", 7 ),
        with( "extra", "x" ),
    };
    for ( const auto& value : bad ) {
        INFO( QJsonDocument( QJsonObject{ { "v", value } } ).toJson( QJsonDocument::Compact ).toStdString() );
        CHECK( !sourceRepositoryError( value ).isEmpty() );
        const auto read = readEntries( { packEntry( value ) } );
        CHECK( read.entries.isEmpty() );
        CHECK( read.warnings.size() == 1 );
        CHECK( read.warnings.first().contains( "source_repository" ) );
    }
}

TEST_CASE( "GitHub addresses and the branch names Propose gives", "[plugins][E16][E16e]" )
{
    const auto repository = parseGitHubRepository( "https://github.com/Example-Org/packs.git/" );
    REQUIRE( repository );
    CHECK( repository->owner == "Example-Org" );
    CHECK( repository->repository == "packs" );
    CHECK( repository->apiAddress() == "https://api.github.com/repos/Example-Org/packs" );
    for ( const auto* bad : { "http://github.com/a/b", "https://gitlab.com/a/b", "https://github.com/a",
                              "https://github.com/a/b/c", "https://u@github.com/a/b",
                              "https://github.com/a/b?x=1", "https://github.com/-a/b",
                              "https://github.com:8443/a/b" } ) {
        INFO( bad );
        CHECK( !parseGitHubRepository( QString::fromLatin1( bad ) ) );
    }
    const QDate date( 2026, 11, 30 );
    CHECK( proposeBranchName( "Jane.Doe", "org.example.pack", date )
           == "cilogg/jane.doe/org.example.pack-20261130" );
    CHECK( proposeBranchName( "jane.doe@example.com", "org.example.pack", date, 2 )
           == "cilogg/jane.doe/org.example.pack-20261130-2" );
    CHECK( proposeBranchName( "Ann Lee (Lab)", "p", date ) == "cilogg/ann-lee--lab-/p-20261130" );
    CHECK( proposeBranchName( ".x.lock", "p", date ) == "cilogg/x/p-20261130" );
    CHECK( proposeBranchName( "", "p", date ) == "cilogg/user/p-20261130" );
    // Codex review of #237: Git refuses ".." in a ref; a pack ID may hold it.
    CHECK( proposeBranchName( "a..b", "org..example...pack", date )
           == "cilogg/a.b/org.example.pack-20261130" );
    CHECK( authorizationForGitHubToken( "abc" ) == "Bearer abc" );
    // Independent review of #237: the source file names Propose writes below a local folder.
    for ( const auto* safe : { "filters.conf", "lua/demo.lua", "python/a.b.py", "Lua/Con-1.lua" } ) {
        INFO( safe );
        CHECK( safeSourcePath( QString::fromLatin1( safe ) ) );
    }
    for ( const auto* unsafe : { "", "/abs.lua", "lua\\..\\..\\evil.bat", "C:/x.lua", "notes.txt:stream",
                                 "a/../b", "./a", "a//b", "trailing.", "space ", "CON.lua", "lua/aux",
                                 "nul.txt", "COM1", "lpt9.conf", "tab\tname" } ) {
        INFO( unsafe );
        CHECK( !safeSourcePath( QString::fromLatin1( unsafe ) ) );
    }
}

// The fixture needs the local TLS server (Qt 6.4 or newer with SSL): without it, only the cases
// above build (independent review of #237).
#ifdef CILOGG_TEST_HTTPS_SERVER
namespace {
constexpr auto ProposedPack = "org.example.pack";

bool waitUntil( const std::function<bool()>& predicate, int timeout = 20000 )
{
    QElapsedTimer timer;
    timer.start();
    while ( !predicate() && timer.elapsed() < timeout ) {
        QCoreApplication::processEvents( QEventLoop::AllEvents, 10 );
        QThread::msleep( 2 );
    }
    return predicate();
}

QVariantMap finishedJob( PluginManager& manager, const Result& started )
{
    INFO( started.error.toStdString() );
    REQUIRE( started.ok() );
    const auto id = started.payload.value( "jobId" ).toString();
    REQUIRE( waitUntil( [ & ] {
        const auto state = manager.job( id ).payload.value( "state" ).toString();
        return state == "completed" || state == "failed" || state == "cancelled";
    } ) );
    return manager.job( id ).payload;
}

// The filters file of a pack with filters `filters` (id -> pattern).
QByteArray filtersFile( const QList<QPair<QString, QString>>& filters )
{
    PackFiles files;
    QByteArray order;
    for ( const auto& [ id, pattern ] : filters ) {
        order += id.toUtf8() + '\n';
        files.insert( QStringLiteral( "filters/%1.json" ).arg( packcanonical::encodeName( id ) ),
                      packcanonical::itemBytes( QJsonObject{
                          { "filter", pattern }, { "id", id }, { "name", id }, { "regex", true } } ) );
    }
    files.insert( "filters/order.txt", order );
    QString error;
    const auto bytes = packcanonical::toFilters( files, &error );
    REQUIRE( error.isEmpty() );
    return bytes;
}

QByteArray packManifest()
{
    return QJsonDocument( QJsonObject{ { "id", ProposedPack },
                                       { "name", "Example pack" },
                                       { "version", "1.0.0" },
                                       { "protocol_version", 1 },
                                       { "kind", "config-pack" },
                                       { "pack_format", 1 },
                                       { "content", QJsonObject{ { "filters", "filters.conf" } } } } )
        .toJson();
}

QString blobId( const QString& path )
{
    return QString::fromLatin1(
        QCryptographicHash::hash( path.toUtf8(), QCryptographicHash::Sha1 ).toHex() );
}

QJsonObject requestJson( const testhttps::RecordedRequest& request )
{
    return QJsonDocument::fromJson( request.body ).object();
}

testhttps::Route json( int status, const QJsonObject& body )
{
    return { status, QJsonDocument( body ).toJson( QJsonDocument::Compact ), "application/json", 0 };
}

// A plugin manager with the example pack installed from repository "a", whose catalog names the
// pack's source repository; a fake GitHub and Azure DevOps host serve that repository's branch
// `main` with `tip` (pack-relative path -> bytes) under packs/example.
struct ProposeFixture {
    testhttps::CatalogServer server;
    testhttps::TrustingNetwork network;
    QTemporaryDir temp;
    QString data;
    MemoryPatStore* tokens = nullptr;
    std::unique_ptr<PluginManager> manager;
    QMap<QString, QByteArray> tip;
    QSet<QString> existingBranches;
    int failWrites = 0; // a status every write answers with
    int written = 0;
    bool refuseCredential = false; // GitHub answers 401 to every request
    int failPulls = 0;             // a status the pull request request answers with
    QString otherBranch;           // another source branch with the same tip as main
    bool refuseRefUpdate = false;  // Azure DevOps answers 200 with success: false to a ref update
    QString extraTreeEntry;        // another file name in the pack's folder on GitHub
    int failBranchWrite = 0;       // a status the GitHub ref or Azure DevOps push answers with
    bool redirectWrites = false;   // GitHub answers every write with a redirect to another host
    int failReads = 0;             // a status the GitHub commit read answers with

    explicit ProposeFixture( const QJsonValue& sourceRepository )
    {
        data = QDir( temp.path() ).filePath( "data" );
        REQUIRE( QDir().mkpath( data ) );
        {
            QSettings settings( QDir( data ).filePath( "settings.ini" ), QSettings::IniFormat );
            settings.setValue( "gitExecutable", testgit::FakeGit::path() );
        }
        network.hostToLocalPort.insert( "api.github.com", server.port() );
        network.hostToLocalPort.insert( "dev.azure.com", server.port() );
        tip = { { "plugin.json", packManifest() },
                { "filters.conf", filtersFile( { { "pf", "shipped" } } ) } };
        // The installed package: the pack as shipped.
        const auto folder = QDir( temp.path() ).filePath( "package" );
        for ( auto file = tip.cbegin(); file != tip.cend(); ++file ) {
            QDir().mkpath( folder );
            QFile out( QDir( folder ).filePath( file.key() ) );
            REQUIRE( out.open( QIODevice::WriteOnly ) );
            out.write( file.value() );
        }
        const auto zipPath = folder + ".zip";
        {
            KZip zip( zipPath );
            REQUIRE( zip.open( QIODevice::WriteOnly ) );
            REQUIRE( zip.addLocalDirectory( folder, "" ) );
            REQUIRE( zip.close() );
        }
        QFile archive( zipPath );
        REQUIRE( archive.open( QIODevice::ReadOnly ) );
        const auto package = archive.readAll();
        server.route( "/a/pack.zip", { 200, package, "application/zip", 0 } );
        QJsonObject entry{
            { "id", ProposedPack },          { "name", "Example pack" },
            { "version", "1.0.0" },          { "protocol_version", 1 },
            { "kind", "config-pack" },       { "contents", QJsonArray{ "filters" } },
            { "os", "any" },                 { "arch", "any" },
            { "url", server.url( "/a/pack.zip" ) },
            { "sha256", QString::fromLatin1(
                            QCryptographicHash::hash( package, QCryptographicHash::Sha256 ).toHex() ) } };
        if ( !sourceRepository.isUndefined() ) {
            entry.insert( "source_repository", sourceRepository );
        }
        server.route( "/a/plugins.json",
                      { 200,
                        QJsonDocument( QJsonObject{ { "schema_version", 1 },
                                                    { "plugins", QJsonArray{ entry } } } )
                            .toJson(),
                        "application/json", 0 } );
        server.handler = [ this ]( const testhttps::RecordedRequest& request ) {
            return answer( request );
        };
        manager = std::make_unique<PluginManager>( data, QDir( temp.path() ).filePath( "none" ),
                                                   nullptr, &network );
        auto store = std::make_unique<MemoryPatStore>();
        tokens = store.get();
        manager->setPatStore( std::move( store ) );
        REQUIRE( manager->manage( "repository_remove", {}, { { "repository", "default" } } ).ok() );
        REQUIRE( manager->manage( "repository_add", {}, { { "name", "A" }, { "url", server.url( "/a/plugins.json" ) } } )
                     .ok() );
        REQUIRE( finishedJob( *manager, manager->manage( "catalog", {}, {} ) )[ "state" ] == "completed" );
        const auto installed = finishedJob( *manager, manager->manage( "install", ProposedPack, {} ) );
        INFO( installed.value( "error" ).toString().toStdString() );
        REQUIRE( installed[ "state" ] == "completed" );
    }

    // Repository "a" now lists only a newer version of the pack (with the same source repository)
    // and is fetched again.
    void publishOnlyNewerVersion( const QJsonValue& sourceRepository )
    {
        QJsonObject entry{ { "id", ProposedPack },    { "name", "Example pack" },
                           { "version", "1.1.0" },    { "protocol_version", 1 },
                           { "kind", "config-pack" }, { "contents", QJsonArray{ "filters" } },
                           { "os", "any" },           { "arch", "any" },
                           { "url", server.url( "/a/pack-1.1.0.zip" ) },
                           { "sha256", QString( 64, QLatin1Char( 'b' ) ) },
                           { "source_repository", sourceRepository } };
        server.route( "/a/plugins.json",
                      { 200,
                        QJsonDocument( QJsonObject{ { "schema_version", 1 },
                                                    { "plugins", QJsonArray{ entry } } } )
                            .toJson(),
                        "application/json", 0 } );
        REQUIRE( finishedJob( *manager, manager->manage( "catalog", {}, {} ) )[ "state" ] == "completed" );
    }

    // The user's edit of the pack's filter.
    void editFilter( const QString& pattern )
    {
        REQUIRE( manager
                     ->manage( "pack_edit", ProposedPack,
                               { { "path", "filters/pf.json" },
                                 { "content", QString::fromUtf8( packcanonical::itemBytes( QJsonObject{
                                                  { "filter", pattern },
                                                  { "id", "pf" },
                                                  { "name", "pf" },
                                                  { "regex", true } } ) ) } } )
                     .ok() );
    }

    void signInToGitHub()
    {
        const auto signedIn = finishedJob(
            *manager, manager->manage( "github_sign_in", {},
                                       { { "method", "personal-access-token" }, { "token", "gh-token" } },
                                       RequestOriginCli ) );
        INFO( signedIn.value( "error" ).toString().toStdString() );
        REQUIRE( signedIn[ "state" ] == "completed" );
        CHECK( signedIn[ "result" ].toMap()[ "login" ] == "Jane.Doe" );
    }

    QList<testhttps::RecordedRequest> writes() const
    {
        QList<testhttps::RecordedRequest> found;
        for ( const auto& request : server.requests ) {
            if ( request.method != "GET" ) {
                found.append( request );
            }
        }
        return found;
    }

    std::optional<testhttps::Route> answer( const testhttps::RecordedRequest& request )
    {
        const auto target = QString::fromUtf8( request.target );
        const QUrl url( "https://host" + target );
        const auto path = url.path();
        const QUrlQuery query( url );
        // GitHub.
        const QString repo = "/repos/example/packs";
        if ( refuseCredential && ( path == "/user" || path.startsWith( "/repos/" ) ) ) {
            return json( 401, { { "message", "Bad credentials" } } );
        }
        if ( path == "/user" ) {
            return json( 200, { { "login", "Jane.Doe" } } );
        }
        if ( path.startsWith( repo + "/git/ref/heads/" ) ) {
            const auto branch = path.mid( ( repo + "/git/ref/heads/" ).size() );
            if ( branch == "main" || ( !otherBranch.isEmpty() && branch == otherBranch ) ) {
                return json( 200, { { "object", QJsonObject{ { "sha", "c1" } } } } );
            }
            return existingBranches.contains( branch )
                       ? std::optional<testhttps::Route>( json( 200, { { "ref", branch } } ) )
                       : std::optional<testhttps::Route>( json( 404, { { "message", "Not Found" } } ) );
        }
        if ( failReads && path == repo + "/git/commits/c1" ) {
            return json( failReads, { { "message", "API rate limit exceeded" } } );
        }
        if ( redirectWrites && request.method == "POST" && path.startsWith( repo ) ) {
            return testhttps::Route{ 302, {}, "text/plain", 0,
                                     { { "Location", "https://redirect.example.test/stolen" } } };
        }
        if ( failBranchWrite && request.method == "POST"
             && ( path == repo + "/git/refs" || path == "/org/proj/_apis/git/repositories/packs/pushes" ) ) {
            return json( failBranchWrite, { { "message", "branch write failed" } } );
        }
        if ( path == repo + "/git/commits/c1" ) {
            return json( 200, { { "tree", QJsonObject{ { "sha", "t1" } } } } );
        }
        if ( path == repo + "/git/trees/t1" ) {
            QJsonArray tree{ QJsonObject{ { "path", "README.md" }, { "type", "blob" }, { "sha", "r" } } };
            if ( !extraTreeEntry.isEmpty() ) {
                tree.append( QJsonObject{ { "path", "packs/example/" + extraTreeEntry },
                                          { "type", "blob" },
                                          { "sha", "x" } } );
            }
            for ( auto file = tip.cbegin(); file != tip.cend(); ++file ) {
                tree.append( QJsonObject{ { "path", "packs/example/" + file.key() },
                                          { "type", "blob" },
                                          { "mode", "100644" },
                                          { "sha", blobId( file.key() ) } } );
            }
            return json( 200, { { "tree", tree }, { "truncated", false } } );
        }
        if ( request.method == "GET" && path.startsWith( repo + "/git/blobs/" ) ) {
            const auto id = path.mid( ( repo + "/git/blobs/" ).size() );
            for ( auto file = tip.cbegin(); file != tip.cend(); ++file ) {
                if ( blobId( file.key() ) == id ) {
                    return json( 200, { { "content", QString::fromLatin1( file.value().toBase64() ) },
                                        { "encoding", "base64" } } );
                }
            }
            return json( 404, {} );
        }
        if ( request.method == "DELETE" && path.startsWith( repo + "/git/refs/heads/" ) ) {
            return testhttps::Route{ 204, {}, "application/json", 0 };
        }
        if ( failPulls && request.method == "POST"
             && ( path == repo + "/pulls" || path.endsWith( "/pullrequests" ) ) ) {
            return json( failPulls, { { "message", "Resource not accessible by integration" } } );
        }
        if ( request.method == "POST" && path.startsWith( repo ) ) {
            if ( failWrites ) {
                return json( failWrites, { { "message", "Resource not accessible" } } );
            }
            ++written;
            if ( path == repo + "/pulls" ) {
                return json( 201, { { "html_url", "https://github.com/example/packs/pull/7" },
                                    { "number", 7 } } );
            }
            return json( 201, { { "sha", QStringLiteral( "new%1" ).arg( written ) } } );
        }
        // Azure DevOps.
        const QString ado = "/org/proj/_apis/git/repositories/packs";
        if ( path == "/org/_apis/connectionData" ) {
            return json( 200, { { "authenticatedUser",
                                  QJsonObject{ { "providerDisplayName", "Jane Doe" },
                                               { "properties",
                                                 QJsonObject{ { "Account", QJsonObject{ { "$value",
                                                                                          "jane.doe@example.com" } } } } } } } } );
        }
        if ( request.method == "GET" && path == ado + "/refs" ) {
            const auto wanted = query.queryItemValue( "filter", QUrl::FullyDecoded ).mid( 6 ); // heads/
            QJsonArray refs;
            if ( wanted == "main" ) {
                refs.append( QJsonObject{ { "name", "refs/heads/main" }, { "objectId", "c1" } } );
            }
            else if ( existingBranches.contains( wanted ) ) {
                refs.append( QJsonObject{ { "name", "refs/heads/" + wanted }, { "objectId", "c9" } } );
            }
            return json( 200, { { "value", refs } } );
        }
        if ( path == ado + "/items" ) {
            if ( query.hasQueryItem( "scopePath" ) ) {
                QJsonArray items{ QJsonObject{ { "path", "/packs/example" }, { "isFolder", true } } };
                for ( auto file = tip.cbegin(); file != tip.cend(); ++file ) {
                    items.append( QJsonObject{ { "path", "/packs/example/" + file.key() } } );
                }
                return json( 200, { { "value", items } } );
            }
            const auto file = query.queryItemValue( "path", QUrl::FullyDecoded ).mid( QString( "/packs/example/" ).size() );
            return json( 200, { { "content", QString::fromUtf8( tip.value( file ) ) } } );
        }
        if ( request.method == "POST" && path.startsWith( ado ) ) {
            if ( failWrites ) {
                return json( failWrites, { { "message", "TF401027" } } );
            }
            ++written;
            if ( path == ado + "/pullrequests" ) {
                return json( 201, { { "pullRequestId", 12 },
                                    { "repository", QJsonObject{ { "webUrl", "https://dev.azure.com/org/proj/_git/packs" } } } } );
            }
            if ( path == ado + "/refs" ) {
                return json( 200, { { "value", QJsonArray{ refuseRefUpdate
                                                               ? QJsonObject{ { "success", false },
                                                                              { "updateStatus", "staleOldObjectId" } }
                                                               : QJsonObject{ { "success", true } } } } } );
            }
            return json( 201, { { "pushId", 3 },
                                { "refUpdates", QJsonArray{ QJsonObject{ { "newObjectId", "p1" } } } } } );
        }
        return std::nullopt;
    }
};

const QJsonObject GitHubSource{ { "url", "https://github.com/example/packs" },
                                { "path", "packs/example" },
                                { "branch", "main" } };

QString todaysBranch( int attempt = 1 )
{
    return proposeBranchName( "Jane.Doe", ProposedPack, QDate::currentDate(), attempt );
}
} // namespace
#endif // CILOGG_TEST_HTTPS_SERVER

TEST_CASE( "Propose Changes opens a pull request on GitHub with the changed pack files",
           "[plugins][E16][E16e][https]" )
{
#ifndef CILOGG_TEST_HTTPS_SERVER
    WARN( "This Qt build has no TLS server" );
    return;
#else
    ProposeFixture fixture( GitHubSource );
    if ( !fixture.server.listening() ) {
        WARN( "No TLS backend is available" );
        return;
    }
    auto& manager = *fixture.manager;
    // get_plugins names where the pack is authored.
    QVariantMap source;
    for ( const auto& plugin : manager.plugins() ) {
        if ( plugin.toMap().value( "id" ) == ProposedPack ) {
            source = plugin.toMap().value( "source" ).toMap().value( "sourceRepository" ).toMap();
        }
    }
    CHECK( source == GitHubSource.toVariantMap() );
    // Nothing to propose without edits; nothing is written without confirm.
    CHECK( manager.manage( "pack_propose", ProposedPack, { { "confirm", true } } ).error.contains( "no local changes" ) );
    fixture.editFilter( "edited" );
    CHECK( manager.manage( "pack_propose", ProposedPack, {} ).error.contains( "confirm: true" ) );
    CHECK( manager.manage( "pack_propose", ProposedPack, { { "confirm", "yes" } } ).error.contains( "confirm: true" ) );
    CHECK( manager.manage( "pack_propose", ProposedPack, { { "confirm", true }, { "draft", true } } )
               .error.contains( "Unknown pack_propose option" ) );
    // A token is accepted only from the GUI or the CLI.
    CHECK( manager.manage( "github_sign_in", {}, { { "method", "personal-access-token" }, { "token", "x" } }, "mcp" )
               .error.contains( "GUI or the CLI" ) );
    fixture.signInToGitHub();
    // The sign-in test sent the token to api.github.com only.
    bool tested = false;
    for ( const auto& request : fixture.server.requestsFor( "/user" ) ) {
        tested = tested || request.headers.value( "authorization" ) == "Bearer gh-token";
    }
    CHECK( tested );

    // Preview: what would be proposed, nothing written.
    const auto preview = finishedJob( manager, manager.manage( "pack_propose", ProposedPack, { { "preview", true } } ) );
    INFO( preview.value( "error" ).toString().toStdString() );
    REQUIRE( preview[ "state" ] == "completed" );
    const auto plan = preview[ "result" ].toMap();
    CHECK( plan[ "branch" ] == todaysBranch() );
    CHECK( plan[ "baseBranch" ] == "main" );
    CHECK( plan[ "files" ].toStringList() == QStringList{ "filters.conf" } );
    CHECK( plan[ "title" ] == "Example pack: changes from CILogg" );
    REQUIRE( plan[ "items" ].toList().size() == 1 );
    CHECK( plan[ "items" ].toList().first().toMap()[ "path" ] == "filters/pf.json" );
    CHECK( fixture.writes().isEmpty() );

    // Confirmed: blob, tree on the tip's, commit, branch and pull request.
    const auto proposed = finishedJob( manager, manager.manage( "pack_propose", ProposedPack, { { "confirm", true } } ) );
    INFO( proposed.value( "error" ).toString().toStdString() );
    REQUIRE( proposed[ "state" ] == "completed" );
    CHECK( proposed[ "result" ].toMap()[ "pullRequest" ] == "https://github.com/example/packs/pull/7" );
    const auto writes = fixture.writes();
    REQUIRE( writes.size() == 5 );
    CHECK( writes.at( 0 ).target == "/repos/example/packs/git/blobs" );
    QString error;
    const auto proposedFilters = packcanonical::fromFilters(
        QByteArray::fromBase64( requestJson( writes.at( 0 ) ).value( "content" ).toString().toLatin1() ), &error );
    REQUIRE( error.isEmpty() );
    CHECK( QJsonDocument::fromJson( proposedFilters.value( "filters/pf.json" ) ).object().value( "filter" )
           == "edited" );
    const auto tree = requestJson( writes.at( 1 ) );
    CHECK( writes.at( 1 ).target == "/repos/example/packs/git/trees" );
    CHECK( tree.value( "base_tree" ) == "t1" );
    REQUIRE( tree.value( "tree" ).toArray().size() == 1 );
    CHECK( tree.value( "tree" ).toArray().first().toObject().value( "path" ) == "packs/example/filters.conf" );
    const auto commit = requestJson( writes.at( 2 ) );
    CHECK( commit.value( "parents" ).toArray() == QJsonArray{ "c1" } );
    CHECK( commit.value( "message" ).toString().startsWith( "Example pack: changes from CILogg\n\n" ) );
    CHECK( requestJson( writes.at( 3 ) ).value( "ref" ) == "refs/heads/" + todaysBranch() );
    const auto pull = requestJson( writes.at( 4 ) );
    CHECK( pull.value( "head" ) == todaysBranch() );
    CHECK( pull.value( "base" ) == "main" );
    CHECK( pull.value( "title" ) == "Example pack: changes from CILogg" );
    CHECK( pull.value( "body" ).toString().contains( "filter pf (edited)" ) );
    // Every GitHub request carried the token; none was sent anywhere else.
    for ( const auto& request : fixture.server.requests ) {
        if ( request.target.startsWith( "/repos/" ) || request.target == "/user" ) {
            CHECK( request.headers.value( "authorization" ) == "Bearer gh-token" );
        }
        else {
            CHECK( !request.headers.contains( "authorization" ) );
        }
    }
#endif
}

TEST_CASE( "Propose Changes takes a free branch name, refuses without write access and without a "
           "source repository",
           "[plugins][E16][E16e][https]" )
{
#ifdef CILOGG_TEST_HTTPS_SERVER
    {
        ProposeFixture fixture( GitHubSource );
        if ( !fixture.server.listening() ) {
            WARN( "No TLS backend is available" );
            return;
        }
        fixture.editFilter( "edited" );
        fixture.signInToGitHub();
        // Codex review of #237: once the catalog lists only a newer version, the pack's source
        // repository is still known (it does not change with the version).
        fixture.publishOnlyNewerVersion( GitHubSource );
        bool known = false;
        for ( const auto& plugin : fixture.manager->plugins() ) {
            known = known
                    || ( plugin.toMap().value( "id" ) == ProposedPack
                         && plugin.toMap().value( "source" ).toMap().value( "sourceRepository" ).toMap()
                                == GitHubSource.toVariantMap() );
        }
        CHECK( known );
        fixture.existingBranches = { todaysBranch(), todaysBranch( 2 ) };
        const auto preview = finishedJob( *fixture.manager, fixture.manager->manage( "pack_propose", ProposedPack, { { "preview", true } } ) );
        REQUIRE( preview[ "state" ] == "completed" );
        CHECK( preview[ "result" ].toMap()[ "branch" ] == todaysBranch( 3 ) );
        // Codex review of #237: the confirmation is bound to the preview; a source that moved
        // since makes the proposal stop, write nothing and ask for a new preview.
        const auto revision = preview[ "result" ].toMap()[ "plan" ].toString();
        CHECK( revision.size() == 32 );
        fixture.tip[ "filters.conf" ] = filtersFile( { { "pf", "shipped" }, { "late", "added later" } } );
        const auto outdated = finishedJob(
            *fixture.manager, fixture.manager->manage( "pack_propose", ProposedPack,
                                                       { { "confirm", true }, { "plan", revision } } ) );
        CHECK( outdated[ "state" ] == "failed" );
        CHECK( outdated[ "result" ].toMap()[ "previewOutdated" ] == true );
        CHECK( outdated[ "error" ].toString().contains( "preview it again" ) );
        CHECK( fixture.writes().isEmpty() );
        // A pull request the host refuses after the branch was written: the branch goes again.
        fixture.failPulls = 403;
        const auto noPull = finishedJob( *fixture.manager, fixture.manager->manage( "pack_propose", ProposedPack, { { "confirm", true } } ) );
        CHECK( noPull[ "state" ] == "failed" );
        CHECK( noPull[ "error" ].toString().contains( "removed again" ) );
        CHECK( noPull[ "result" ].toMap()[ "pullRequestRefused" ] == true );
        CHECK( !noPull[ "result" ].toMap().contains( "forbidden" ) );
        const auto writes = fixture.writes();
        REQUIRE( !writes.isEmpty() );
        CHECK( writes.last().method == "DELETE" );
        CHECK( writes.last().target == "/repos/example/packs/git/refs/heads/" + todaysBranch( 3 ).toUtf8() );
        // Without a definitive refusal (a server error), the pull request may exist: the branch is
        // kept and the outcome is unknown.
        fixture.failPulls = 502;
        const auto unknown = finishedJob( *fixture.manager, fixture.manager->manage( "pack_propose", ProposedPack, { { "confirm", true } } ) );
        CHECK( unknown[ "state" ] == "failed" );
        CHECK( unknown[ "result" ].toMap()[ "pullRequestUnknown" ] == true );
        CHECK( unknown[ "result" ].toMap()[ "leftBranch" ] == todaysBranch( 3 ) );
        CHECK( fixture.writes().last().method == "POST" );
        CHECK( fixture.writes().last().target == "/repos/example/packs/pulls" );
        fixture.failPulls = 0;
        // A catalog that now names another base branch (same history): the preview is outdated.
        fixture.otherBranch = "release";
        const auto shown = finishedJob( *fixture.manager, fixture.manager->manage( "pack_propose", ProposedPack, { { "preview", true } } ) );
        REQUIRE( shown[ "state" ] == "completed" );
        auto moved = GitHubSource;
        moved.insert( "branch", "release" );
        fixture.publishOnlyNewerVersion( moved );
        const auto elsewhere = finishedJob(
            *fixture.manager, fixture.manager->manage( "pack_propose", ProposedPack,
                                                       { { "confirm", true },
                                                         { "plan", shown[ "result" ].toMap()[ "plan" ] } } ) );
        CHECK( elsewhere[ "state" ] == "failed" );
        CHECK( elsewhere[ "result" ].toMap()[ "previewOutdated" ] == true );
        fixture.publishOnlyNewerVersion( GitHubSource );
        // 403: signed in, without write access: Export Changes still works.
        fixture.failWrites = 403;
        const auto refused = finishedJob( *fixture.manager, fixture.manager->manage( "pack_propose", ProposedPack, { { "confirm", true } } ) );
        CHECK( refused[ "state" ] == "failed" );
        CHECK( refused[ "error" ].toString().contains( "Export Changes" ) );
        CHECK( refused[ "result" ].toMap()[ "forbidden" ] == true );
        CHECK( refused[ "result" ].toMap()[ "exportChanges" ] == true );
    }
    {
        // Without a GitHub sign-in the proposal says so.
        ProposeFixture fixture( GitHubSource );
        fixture.editFilter( "edited" );
        testgit::FakeGit git( "fail" );
        const auto unsigned_ = finishedJob( *fixture.manager, fixture.manager->manage( "pack_propose", ProposedPack, { { "preview", true } } ) );
        CHECK( unsigned_[ "state" ] == "failed" );
        CHECK( unsigned_[ "result" ].toMap()[ "signInNeeded" ] == true );
        CHECK( unsigned_[ "result" ].toMap()[ "host" ] == "github.com" );
    }
    {
        // Codex review of #237: a Git Credential Manager credential GitHub refuses is rejected
        // when the sign-in was started in the GUI, so the next sign-in asks again; not otherwise.
        ProposeFixture fixture( GitHubSource );
        fixture.refuseCredential = true;
        for ( const auto& origin : { RequestOriginGui, RequestOriginCli } ) {
            testgit::FakeGit git( "basic", "stale" );
            const auto refused = finishedJob(
                *fixture.manager,
                fixture.manager->manage( "github_sign_in", {}, { { "method", "git-credential-manager" } }, origin ) );
            CHECK( refused[ "state" ] == "failed" );
            CHECK( refused[ "result" ].toMap()[ "signInNeeded" ] == true );
            INFO( origin.toStdString() );
            REQUIRE( waitUntil( [ &git ] { return git.verbs().contains( "fill" ); } ) );
            if ( origin == RequestOriginGui ) {
                REQUIRE( waitUntil( [ &git ] { return git.verbs().contains( "reject" ); } ) );
            }
            else {
                CHECK( !git.verbs().contains( "reject" ) );
            }
        }
    }
    {
        ProposeFixture fixture( QJsonValue::Undefined );
        fixture.editFilter( "edited" );
        CHECK( fixture.manager->manage( "pack_propose", ProposedPack, { { "confirm", true } } )
                   .error.contains( "Export Changes" ) );
    }
    {
        ProposeFixture fixture( QJsonObject{ { "url", "https://gitlab.example.com/a/b" }, { "path", "" }, { "branch", "main" } } );
        fixture.editFilter( "edited" );
        CHECK( fixture.manager->manage( "pack_propose", ProposedPack, { { "confirm", true } } )
                   .error.contains( "GitHub or Azure DevOps" ) );
    }
#endif
}

TEST_CASE( "Propose Changes merges onto a source that moved past the installed version",
           "[plugins][E16][E16e][https]" )
{
#ifdef CILOGG_TEST_HTTPS_SERVER
    {
        // The source added a filter: the edit merges onto it, and the commit holds both.
        ProposeFixture fixture( GitHubSource );
        if ( !fixture.server.listening() ) {
            WARN( "No TLS backend is available" );
            return;
        }
        fixture.editFilter( "edited" );
        fixture.signInToGitHub();
        fixture.tip[ "filters.conf" ] = filtersFile( { { "pf", "shipped" }, { "new", "added upstream" } } );
        const auto proposed = finishedJob( *fixture.manager, fixture.manager->manage( "pack_propose", ProposedPack, { { "confirm", true } } ) );
        INFO( proposed.value( "error" ).toString().toStdString() );
        REQUIRE( proposed[ "state" ] == "completed" );
        QString error;
        const auto files = packcanonical::fromFilters(
            QByteArray::fromBase64( requestJson( fixture.writes().first() ).value( "content" ).toString().toLatin1() ), &error );
        REQUIRE( error.isEmpty() );
        CHECK( QJsonDocument::fromJson( files.value( "filters/pf.json" ) ).object().value( "filter" ) == "edited" );
        CHECK( QJsonDocument::fromJson( files.value( "filters/new.json" ) ).object().value( "filter" ) == "added upstream" );
    }
    {
        // The edit is already in the source: nothing to propose.
        ProposeFixture fixture( GitHubSource );
        fixture.editFilter( "edited" );
        fixture.signInToGitHub();
        fixture.tip[ "filters.conf" ] = filtersFile( { { "pf", "edited" } } );
        const auto none = finishedJob( *fixture.manager, fixture.manager->manage( "pack_propose", ProposedPack, { { "confirm", true } } ) );
        CHECK( none[ "state" ] == "failed" );
        CHECK( none[ "error" ].toString().contains( "already in the pack's source" ) );
    }
#endif
}

#ifdef CILOGG_TEST_HTTPS_SERVER
namespace {
// The filter `pf` of the pack the confirmed proposal wrote (its first write, the blob or push).
QString proposedFilter( const ProposeFixture& fixture )
{
    const auto writes = fixture.writes();
    REQUIRE( !writes.isEmpty() );
    QString error;
    const auto files = packcanonical::fromFilters(
        QByteArray::fromBase64( requestJson( writes.first() ).value( "content" ).toString().toLatin1() ),
        &error );
    REQUIRE( error.isEmpty() );
    return QJsonDocument::fromJson( files.value( "filters/pf.json" ) ).object().value( "filter" ).toString();
}
} // namespace
#endif

TEST_CASE( "Propose Changes merges conflicts with the source as an update does (E16e2)",
           "[plugins][E16][E16e][E16e2][https]" )
{
#ifdef CILOGG_TEST_HTTPS_SERVER
    // The source changed the filter the user edited. Proposing never changes the local pack, so one
    // fixture serves every way of settling the conflict.
    ProposeFixture fixture( GitHubSource );
    if ( !fixture.server.listening() ) {
        WARN( "No TLS backend is available" );
        return;
    }
    auto& manager = *fixture.manager;
    fixture.editFilter( "edited" );
    fixture.signInToGitHub();
    fixture.tip[ "filters.conf" ] = filtersFile( { { "pf", "changed upstream" } } );
    const auto propose = [ &manager ]( QVariantMap options ) {
        return finishedJob( manager, manager.manage( "pack_propose", ProposedPack, options ) );
    };

    // Without a strategy the conflict stays open: what the merge window shows, nothing written.
    const auto open = propose( { { "preview", true } } );
    CHECK( open[ "state" ] == "failed" );
    CHECK( open[ "error" ].toString().contains( "Merge it in Propose Changes" ) );
    const auto shown = open[ "result" ].toMap();
    CHECK( shown[ "needsMerge" ] == true );
    CHECK( !shown.contains( "updateFirst" ) );
    REQUIRE( shown[ "conflicts" ].toList().size() == 1 );
    const auto conflict = shown[ "conflicts" ].toList().first().toMap();
    CHECK( conflict[ "path" ] == "filters/pf.json" );
    CHECK( conflict[ "field" ] == "filter" );
    CHECK( shown[ "items" ].toMap().contains( "filters/pf.json" ) );
    const auto revision = shown[ "revision" ].toString();
    CHECK( !revision.isEmpty() );
    CHECK( fixture.writes().isEmpty() );
    // A confirmation without the merge stops the same way.
    CHECK( propose( { { "confirm", true } } )[ "result" ].toMap()[ "needsMerge" ] == true );
    CHECK( fixture.writes().isEmpty() );

    // The options are checked as an update checks them.
    CHECK( manager.manage( "pack_propose", ProposedPack, { { "preview", true }, { "strategy", "both" } } )
               .error.contains( "strategy is fail, keep_mine or take_theirs" ) );
    CHECK( manager.manage( "pack_propose", ProposedPack, { { "preview", true }, { "revision", 3 } } )
               .error.contains( "revision is the revision" ) );
    const QVariantList resolutions{ QVariantMap{
        { "path", "filters/pf.json" }, { "field", "filter" }, { "value", "resolved by hand" } } };
    const auto unbound = propose( { { "preview", true }, { "resolutions", resolutions } } );
    CHECK( unbound[ "state" ] == "failed" );
    CHECK( unbound[ "error" ].toString().contains( "revision of the failed proposal's result" ) );

    // Resolutions chosen in the merge window for this revision: the preview shows the merged
    // proposal, and the confirmation writes the resolved value.
    const QVariantMap merge{ { "resolutions", resolutions }, { "revision", revision } };
    auto previewOptions = merge;
    previewOptions.insert( "preview", true );
    const auto resolved = propose( previewOptions );
    INFO( resolved.value( "error" ).toString().toStdString() );
    REQUIRE( resolved[ "state" ] == "completed" );
    CHECK( resolved[ "result" ].toMap()[ "files" ].toStringList() == QStringList{ "filters.conf" } );
    auto confirmOptions = merge;
    confirmOptions.insert( "confirm", true );
    confirmOptions.insert( "plan", resolved[ "result" ].toMap()[ "plan" ] );
    const auto proposed = propose( confirmOptions );
    INFO( proposed.value( "error" ).toString().toStdString() );
    REQUIRE( proposed[ "state" ] == "completed" );
    CHECK( proposedFilter( fixture ) == "resolved by hand" );

    // Other resolutions for the same plan: the confirmation would write something else, so it
    // stops and asks for a new preview.
    auto otherChoice = merge;
    otherChoice.insert( "resolutions", QVariantList{ QVariantMap{
                                           { "path", "filters/pf.json" }, { "field", "filter" }, { "value", "other" } } } );
    otherChoice.insert( "confirm", true );
    otherChoice.insert( "plan", resolved[ "result" ].toMap()[ "plan" ] );
    CHECK( propose( otherChoice )[ "result" ].toMap()[ "previewOutdated" ] == true );

    // Resolutions chosen for another revision (the source or the edits moved since the merge was
    // shown) are not applied: the merge is asked for again.
    auto stale = merge;
    stale.insert( "revision", "0000000000:000000000000000000000000" );
    stale.insert( "preview", true );
    const auto outdated = propose( stale );
    CHECK( outdated[ "state" ] == "failed" );
    CHECK( outdated[ "error" ].toString().contains( "nothing was proposed" ) );
    CHECK( outdated[ "result" ].toMap()[ "needsMerge" ] == true );
    CHECK( outdated[ "result" ].toMap()[ "mergeOutdated" ] == true );

    // keep_mine proposes the edit over the source's change.
    fixture.server.requests.clear();
    const auto mine = propose( { { "confirm", true }, { "strategy", "keep_mine" } } );
    INFO( mine.value( "error" ).toString().toStdString() );
    REQUIRE( mine[ "state" ] == "completed" );
    CHECK( proposedFilter( fixture ) == "edited" );
    // take_theirs keeps the source's change, so nothing of the edit is left to propose.
    const auto theirs = propose( { { "preview", true }, { "strategy", "take_theirs" } } );
    CHECK( theirs[ "state" ] == "failed" );
    CHECK( theirs[ "error" ].toString().contains( "already in the pack's source" ) );

    // With a source that did not move there is nothing to merge: resolutions are refused, not
    // ignored.
    fixture.tip[ "filters.conf" ] = filtersFile( { { "pf", "shipped" } } );
    const auto unmoved = propose( previewOptions );
    CHECK( unmoved[ "state" ] == "failed" );
    CHECK( unmoved[ "error" ].toString().contains( "nothing to merge" ) );
    CHECK( unmoved[ "result" ].toMap()[ "nothingToMerge" ] == true );
    // A strategy has nothing to do then, as for an update without conflicts; no merge warning.
    const auto plain = propose( { { "preview", true }, { "strategy", "keep_mine" } } );
    INFO( plain.value( "error" ).toString().toStdString() );
    REQUIRE( plain[ "state" ] == "completed" );
    CHECK( !plain[ "result" ].toMap().contains( "warning" ) );

    // Codex review of #239: a source that no longer has the edited document drops the edit with
    // a warning; with nothing else edited, nothing is left, and the job says why instead of
    // "already in the pack's source".
    auto manifest = QJsonDocument::fromJson( packManifest() ).object();
    manifest.insert( "content", QJsonObject{ { "highlights", "highlights.conf" } } );
    fixture.tip = { { "plugin.json", QJsonDocument( manifest ).toJson() },
                    { "highlights.conf", "[HighlighterSetCollection]\nversion=2\nsets\\size=0\n" } };
    const auto dropped = propose( { { "preview", true } } );
    INFO( dropped.value( "error" ).toString().toStdString() );
    CHECK( dropped[ "state" ] == "failed" );
    CHECK( dropped[ "error" ].toString().contains( "Nothing is left to propose" ) );
    CHECK( !dropped[ "error" ].toString().contains( "already in the pack's source" ) );
    CHECK( dropped[ "result" ].toMap()[ "droppedEdits" ] == true );
    CHECK( dropped[ "result" ].toMap()[ "warning" ].toString().contains( "no longer has" ) );
#endif
}

#ifdef CILOGG_TEST_HTTPS_SERVER
namespace {
// Runs `step` once the modal window named `objectName` is open (the dialogs run their own loop).
// The timer belongs to `context`, so it stops with the test that set it up; a step reports what is
// wrong through its own checks instead of throwing out of a Qt slot.
void whenOpen( QObject* context, const QString& objectName, std::function<void( QWidget* )> step )
{
    auto* timer = new QTimer( context );
    auto clock = std::make_shared<QElapsedTimer>();
    clock->start();
    timer->setInterval( 20 );
    QObject::connect( timer, &QTimer::timeout, context, [ timer, clock, objectName, step ] {
        auto* widget = QApplication::activeModalWidget();
        const bool found = widget && widget->objectName() == objectName;
        if ( found || clock->elapsed() > 20000 ) {
            timer->stop();
            timer->deleteLater();
            if ( found ) {
                step( widget );
            }
        }
    } );
    timer->start();
}

// Clicks the button, or closes the window when it is missing (the test then fails on what the
// flow did not reach).
void clickIn( QWidget* window, const char* name, QStringList* problems )
{
    if ( auto* found = window->findChild<QPushButton*>( name ) ) {
        found->click();
        return;
    }
    problems->append( QStringLiteral( "no button %1" ).arg( QLatin1String( name ) ) );
    if ( auto* dialog = qobject_cast<QDialog*>( window ) ) {
        dialog->reject();
    }
}
} // namespace
#endif

TEST_CASE( "Propose Changes in the GUI opens the merge window and proposes its result (E16e2)",
           "[plugins][E16][E16e][E16e2][https][packeditors]" )
{
#ifdef CILOGG_TEST_HTTPS_SERVER
    ProposeFixture fixture( GitHubSource );
    if ( !fixture.server.listening() ) {
        WARN( "No TLS backend is available" );
        return;
    }
    auto& manager = *fixture.manager;
    fixture.editFilter( "edited" );
    fixture.signInToGitHub();
    fixture.tip[ "filters.conf" ] = filtersFile( { { "pf", "changed upstream" } } );
    const pluginsui::Executor executor = [ &manager ]( const CommanderRequest& request ) {
        const auto result = manager.manage( request.pluginOperation, request.pluginId,
                                            request.pluginArguments, RequestOriginGui );
        CommanderResult answer;
        answer.payload = result.payload;
        if ( !result.ok() ) {
            answer.code = CommanderResultCode::ExecutionFailed;
            answer.message = result.error;
        }
        return answer;
    };
    // The merge window over the conflict; the field takes the source's value, then Apply. The
    // confirmation shows the merged proposal; Propose, then the pull request's link.
    QStringList seen;
    QStringList problems;
    // The flow ends when its window is gone, so it needs one; it also owns the dialog timers.
    QWidget window;
    auto* context = &window;
    whenOpen( context, "packMergeDialog", [ &seen, &problems, context ]( QWidget* dialog ) {
        // Worded for the source, without Keep Both: a proposal does not change the local pack.
        seen << dialog->windowTitle();
        auto* keepBoth = dialog->findChild<QPushButton*>( "packMergeKeepBoth" );
        if ( !keepBoth || !keepBoth->isHidden() ) {
            problems << "Keep Both offered";
        }
        auto* tree = dialog->findChild<QTreeWidget*>( "packMergeTree" );
        if ( !tree || tree->topLevelItemCount() != 1 ) {
            problems << "no single conflicting item";
        }
        else {
            seen << tree->topLevelItem( 0 )->text( 0 );
        }
        // Keep Mine is the default choice.
        whenOpen( context, "packProposeDialog", [ &seen, &problems, context ]( QWidget* confirm ) {
            seen << "confirm";
            whenOpen( context, "packProposeDone", [ &seen ]( QWidget* done ) {
                seen << "done";
                if ( auto* box = qobject_cast<QMessageBox*>( done ) ) {
                    box->accept();
                }
            } );
            clickIn( confirm, "packProposeConfirm", &problems );
        } );
        clickIn( dialog, "packMergeApply", &problems );
    } );
    QString status;
    pluginsui::proposePackChanges( &window, fixture.manager.get(), executor, ProposedPack,
                                   "Example pack", "1.0.0",
                                   [ &status ]( const QString& text ) { status = text; } );
    waitUntil( [ &status ] { return status.startsWith( "Pull request opened" ); }, 30000 );
    INFO( "status: " << status.toStdString() << "; seen: " << seen.join( ", " ).toStdString() );
    CHECK( problems.isEmpty() );
    REQUIRE( status.startsWith( "Pull request opened" ) );
    REQUIRE( seen.size() == 4 );
    CHECK( seen.at( 0 ).contains( "Source" ) );
    CHECK( seen.at( 1 ).contains( "pf" ) );
    CHECK( seen.mid( 2 ) == QStringList{ "confirm", "done" } );
    CHECK( proposedFilter( fixture ) == "edited" );
#endif
}

TEST_CASE( "Propose Changes pushes a branch and opens a pull request on Azure DevOps",
           "[plugins][E16][E16e][https]" )
{
#ifdef CILOGG_TEST_HTTPS_SERVER
    ProposeFixture fixture( QJsonObject{ { "url", "https://dev.azure.com/org/proj/_git/packs" },
                                         { "path", "packs/example" },
                                         { "branch", "main" } } );
    if ( !fixture.server.listening() ) {
        WARN( "No TLS backend is available" );
        return;
    }
    fixture.editFilter( "edited" );
    testgit::FakeGit git( "bearer", "ado-token" );
    const auto proposed = finishedJob( *fixture.manager, fixture.manager->manage( "pack_propose", ProposedPack, { { "confirm", true } } ) );
    INFO( proposed.value( "error" ).toString().toStdString() );
    REQUIRE( proposed[ "state" ] == "completed" );
    CHECK( proposed[ "result" ].toMap()[ "pullRequest" ] == "https://dev.azure.com/org/proj/_git/packs/pullrequest/12" );
    // Codex review of #237: the Git Credential Manager credential the host accepted is approved.
    REQUIRE( waitUntil( [ &git ] { return git.verbs().contains( "approve" ); } ) );
    CHECK( proposed[ "result" ].toMap()[ "branch" ] == todaysBranch() );
    const auto writes = fixture.writes();
    REQUIRE( writes.size() == 2 );
    CHECK( writes.at( 0 ).target.startsWith( "/org/proj/_apis/git/repositories/packs/pushes" ) );
    const auto push = requestJson( writes.at( 0 ) );
    const auto refUpdate = push.value( "refUpdates" ).toArray().first().toObject();
    CHECK( refUpdate.value( "name" ) == "refs/heads/" + todaysBranch() );
    const auto pushed = push.value( "commits" ).toArray().first().toObject();
    CHECK( pushed.value( "parents" ).toArray() == QJsonArray{ "c1" } );
    const auto change = pushed.value( "changes" ).toArray().first().toObject();
    CHECK( change.value( "item" ).toObject().value( "path" ) == "/packs/example/filters.conf" );
    QString error;
    const auto files = packcanonical::fromFilters(
        QByteArray::fromBase64( change.value( "newContent" ).toObject().value( "content" ).toString().toLatin1() ), &error );
    REQUIRE( error.isEmpty() );
    CHECK( QJsonDocument::fromJson( files.value( "filters/pf.json" ) ).object().value( "filter" ) == "edited" );
    const auto pull = requestJson( writes.at( 1 ) );
    CHECK( pull.value( "sourceRefName" ) == "refs/heads/" + todaysBranch() );
    CHECK( pull.value( "targetRefName" ) == "refs/heads/main" );
    CHECK( pull.value( "title" ) == "Example pack: changes from CILogg" );
    // The Azure DevOps credential went to dev.azure.com only.
    for ( const auto& request : fixture.server.requests ) {
        CHECK( request.headers.contains( "authorization" ) == request.target.startsWith( "/org/" ) );
    }
    // A refused pull request: the pushed branch is deleted again (its ref set to none).
    fixture.failPulls = 403;
    const auto noPull = finishedJob( *fixture.manager, fixture.manager->manage( "pack_propose", ProposedPack, { { "confirm", true } } ) );
    CHECK( noPull[ "state" ] == "failed" );
    CHECK( noPull[ "result" ].toMap()[ "pullRequestRefused" ] == true );
    const auto last = fixture.writes().last();
    CHECK( last.target.startsWith( "/org/proj/_apis/git/repositories/packs/refs" ) );
    const auto removal = QJsonDocument::fromJson( last.body ).array().first().toObject();
    CHECK( removal.value( "oldObjectId" ) == "p1" );
    CHECK( removal.value( "newObjectId" ) == QString( 40, QLatin1Char( '0' ) ) );
    CHECK( !noPull[ "result" ].toMap().contains( "leftBranch" ) );
    // Codex review of #237: a ref update Azure DevOps refuses inside a 200 answer leaves the
    // branch, and the proposal names it.
    fixture.refuseRefUpdate = true;
    const auto left = finishedJob( *fixture.manager, fixture.manager->manage( "pack_propose", ProposedPack, { { "confirm", true } } ) );
    CHECK( left[ "state" ] == "failed" );
    CHECK( left[ "result" ].toMap()[ "leftBranch" ] == todaysBranch() );
    CHECK( left[ "error" ].toString().contains( "is left in the repository" ) );
    // Codex review of #237: a credential refused at the pull request (it expired since the branch
    // was written) is rejected too, for a proposal started in the GUI.
    CHECK( !git.verbs().contains( "reject" ) );
    fixture.refuseRefUpdate = false;
    fixture.failPulls = 401;
    const auto expired = finishedJob(
        *fixture.manager, fixture.manager->manage( "pack_propose", ProposedPack, { { "confirm", true } },
                                                   RequestOriginGui ) );
    CHECK( expired[ "state" ] == "failed" );
    REQUIRE( waitUntil( [ &git ] { return git.verbs().contains( "reject" ); } ) );
#endif
}

#ifdef CILOGG_TEST_HTTPS_SERVER
namespace {
// A credential store whose writes fail (a locked keychain, say).
class FailingPatStore final : public MemoryPatStore {
public:
    void write( const QString&, const QByteArray&, Done done ) override
    {
        done( { QStringLiteral( "The credential store is locked." ), false } );
    }
};
} // namespace
#endif

TEST_CASE( "Propose Changes refuses unsafe source names and redirects, and tells what it cannot know",
           "[plugins][E16][E16e][https]" )
{
#ifdef CILOGG_TEST_HTTPS_SERVER
    // Independent review of #237.
    ProposeFixture fixture( GitHubSource );
    if ( !fixture.server.listening() ) {
        WARN( "No TLS backend is available" );
        return;
    }
    fixture.editFilter( "edited" );
    fixture.signInToGitHub();
    const auto preview = [ &fixture ] {
        return finishedJob( *fixture.manager,
                            fixture.manager->manage( "pack_propose", ProposedPack, { { "preview", true } } ) );
    };
    const auto confirm = [ &fixture ] {
        return finishedJob( *fixture.manager,
                            fixture.manager->manage( "pack_propose", ProposedPack, { { "confirm", true } } ) );
    };
    // Other files of the source repository with names this PC could not hold (ordinary on Linux
    // and macOS) are never read or written, so they do not stop the proposal; the names it does
    // read and write are checked (safeSourcePath, below and in the GitHub address case).
    for ( const auto* unrelated : { "lua\\..\\..\\..\\evil.bat", "aux.h", "notes.txt:v2", "trailing." } ) {
        INFO( unrelated );
        fixture.extraTreeEntry = QString::fromLatin1( unrelated );
        CHECK( preview()[ "state" ] == "completed" );
    }
    CHECK( !QFileInfo::exists( QDir( fixture.temp.path() ).filePath( "evil.bat" ) ) );
    fixture.extraTreeEntry.clear();

    // A 403 to a read (a rate limit) is not "no write access".
    fixture.failReads = 403;
    const auto limited = preview();
    CHECK( limited[ "state" ] == "failed" );
    CHECK( !limited[ "result" ].toMap().contains( "forbidden" ) );
    CHECK( limited[ "error" ].toString().contains( "403" ) );
    CHECK( !limited[ "error" ].toString().contains( "Export Changes" ) );
    fixture.failReads = 0;

    // A write answered with a redirect is not sent on, and the token never reaches the other host.
    fixture.network.hostToLocalPort.insert( "redirect.example.test", fixture.server.port() );
    fixture.redirectWrites = true;
    const auto redirected = confirm();
    CHECK( redirected[ "state" ] == "failed" );
    CHECK( redirected[ "error" ].toString().contains( "redirect" ) );
    CHECK( fixture.server.requestsFor( "/stolen" ).isEmpty() );
    fixture.redirectWrites = false;

    // The branch write without a definitive answer: the branch may exist, so it is named; a
    // refusal created nothing.
    fixture.failBranchWrite = 502;
    const auto unknown = confirm();
    CHECK( unknown[ "state" ] == "failed" );
    CHECK( unknown[ "result" ].toMap()[ "branchUnknown" ] == true );
    CHECK( unknown[ "result" ].toMap()[ "leftBranch" ] == todaysBranch() );
    fixture.failBranchWrite = 422;
    const auto refusedWrite = confirm();
    CHECK( refusedWrite[ "state" ] == "failed" );
    CHECK( !refusedWrite[ "result" ].toMap().contains( "branchUnknown" ) );
    fixture.failBranchWrite = 0;
#endif
}

TEST_CASE( "A GitHub token the store cannot keep leaves the sign-in that worked",
           "[plugins][E16][E16e][https]" )
{
#ifdef CILOGG_TEST_HTTPS_SERVER
    // Independent review of #237: the sign-in method switches only once the token is stored.
    ProposeFixture fixture( GitHubSource );
    if ( !fixture.server.listening() ) {
        WARN( "No TLS backend is available" );
        return;
    }
    fixture.editFilter( "edited" );
    testgit::FakeGit git( "basic", "gcm-token" );
    const auto gcm = finishedJob(
        *fixture.manager, fixture.manager->manage( "github_sign_in", {}, { { "method", "git-credential-manager" } },
                                                   RequestOriginGui ) );
    REQUIRE( gcm[ "state" ] == "completed" );
    fixture.manager->setPatStore( std::make_unique<FailingPatStore>() );
    const auto token = finishedJob(
        *fixture.manager, fixture.manager->manage( "github_sign_in", {},
                                                   { { "method", "personal-access-token" }, { "token", "new" } },
                                                   RequestOriginCli ) );
    CHECK( token[ "state" ] == "failed" );
    CHECK( token[ "error" ].toString().contains( "locked" ) );
    // The proposal still signs in through the Git Credential Manager.
    const auto preview = finishedJob(
        *fixture.manager, fixture.manager->manage( "pack_propose", ProposedPack, { { "preview", true } } ) );
    INFO( preview.value( "error" ).toString().toStdString() );
    CHECK( preview[ "state" ] == "completed" );
#endif
}
