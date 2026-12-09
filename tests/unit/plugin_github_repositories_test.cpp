// Issue #242: plugin repositories whose catalog is in a private GitHub repository. api.github.com
// and downloads.example.test are answered by a local HTTPS server; `git credential` is
// tests/helpers/fake_git.cpp.
#include "../helpers/fake_git_environment.h"
#include "../helpers/https_catalog_server.h"
#include "githubaccount.h"
#include "githubhost.h"
#include "githubtokenstore.h"
#include "plugincatalog.h"
#include "pluginmanager.h"
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QThread>
#include <QUrl>
#include <QUrlQuery>
#include <catch2/catch.hpp>

using namespace cilogg::plugins;
using testgit::FakeGit;

TEST_CASE( "A GitHub catalog location is the repository, its branch and the catalog file",
           "[plugins][E15][github]" )
{
    const auto parsed = parseGitHubCatalog( "https://github.com/Owner/Packs.git", "main",
                                            "/catalog/plugins.json" );
    INFO( parsed.error.toStdString() );
    REQUIRE( parsed.location );
    CHECK( parsed.location->repositoryAddress() == "https://github.com/Owner/Packs" );
    CHECK( parsed.location->branch == "main" );
    CHECK( parsed.location->path == "catalog/plugins.json" );
    CHECK( parsed.location->contentsAddress()
           == "https://api.github.com/repos/Owner/Packs/contents/catalog/plugins.json?ref=main" );
    // No branch: the default one; no path: plugins.json.
    const auto plain = parseGitHubCatalog( "https://github.com/owner/packs", "", "" );
    REQUIRE( plain.location );
    CHECK( plain.location->contentsAddress()
           == "https://api.github.com/repos/owner/packs/contents/plugins.json" );
    // Names are encoded in the address.
    const auto spaced = parseGitHubCatalog( "https://github.com/owner/packs", "release/1.x",
                                            "my catalog/plugins.json" );
    REQUIRE( spaced.location );
    CHECK( spaced.location->contentsAddress()
           == "https://api.github.com/repos/owner/packs/contents/my%20catalog/plugins.json"
              "?ref=release%2F1.x" );

    for ( const auto* address : { "https://gitlab.com/owner/packs", "http://github.com/owner/packs",
                                  "https://github.com/owner", "https://user:pw@github.com/o/p",
                                  "https://github.com/owner/packs?x=1" } ) {
        INFO( address );
        CHECK_FALSE( parseGitHubCatalog( QString::fromLatin1( address ), {}, {} ).location );
    }
    for ( const auto* path : { "../plugins.json", "catalog/../x.json", "a\\b.json", "c:/x.json" } ) {
        INFO( path );
        CHECK_FALSE( parseGitHubCatalog( "https://github.com/o/p", {}, QString::fromLatin1( path ) )
                         .location );
    }
    for ( const auto* branch : { "a..b", "x y", "-x", "a~1", "refs?" } ) {
        INFO( branch );
        CHECK_FALSE( parseGitHubCatalog( "https://github.com/o/p", QString::fromLatin1( branch ), {} )
                         .location );
    }

    CHECK( isGitHubContentsAddress(
        "https://api.github.com/repos/o/p/contents/catalog/packages/x-1.0.0.zip" ) );
    CHECK( isGitHubContentsAddress( "https://api.github.com/repos/o/p/contents/x.zip?ref=main" ) );
    CHECK_FALSE( isGitHubContentsAddress( "https://api.github.com/repos/o/p/releases/1" ) );
    CHECK_FALSE( isGitHubContentsAddress( "https://example.com/repos/o/p/contents/x.zip" ) );
    CHECK_FALSE( isGitHubContentsAddress( "http://api.github.com/repos/o/p/contents/x.zip" ) );

    // Codex review of #253: a package of the same repository is read from the catalog's branch.
    const auto onMain = parseGitHubCatalog( "https://github.com/Owner/Packs", "release", "" ).location;
    REQUIRE( onMain );
    CHECK( onCatalogBranch( "https://api.github.com/repos/owner/packs/contents/p/x.zip", *onMain )
           == "https://api.github.com/repos/owner/packs/contents/p/x.zip?ref=release" );
    // A ref of its own, another repository, another host or the default branch: unchanged.
    for ( const auto* kept : { "https://api.github.com/repos/owner/packs/contents/x.zip?ref=v1",
                               "https://api.github.com/repos/other/packs/contents/x.zip",
                               "https://downloads.example.test/x.zip" } ) {
        INFO( kept );
        CHECK( onCatalogBranch( QString::fromLatin1( kept ), *onMain ) == QString::fromLatin1( kept ) );
    }
    CHECK( onCatalogBranch( "https://api.github.com/repos/o/p/contents/x.zip",
                            *parseGitHubCatalog( "https://github.com/o/p", "", "" ).location )
           == "https://api.github.com/repos/o/p/contents/x.zip" );
    // A branch with characters a query encodes is encoded once: GitHub reads the branch itself.
    for ( const auto* branch : { "release/1.x", "feature+one", "a&b=c" } ) {
        INFO( branch );
        const auto at = parseGitHubCatalog( "https://github.com/o/p", QString::fromLatin1( branch ), "" );
        REQUIRE( at.location );
        const QUrl result( onCatalogBranch( "https://api.github.com/repos/o/p/contents/x.zip", *at.location ) );
        CHECK( QUrlQuery( result ).queryItemValue( "ref", QUrl::FullyDecoded ) == QString::fromLatin1( branch ) );
        CHECK_FALSE( result.toString( QUrl::FullyEncoded ).contains( "%25" ) );
        // The catalog address carries the same branch.
        CHECK( QUrlQuery( QUrl( at.location->contentsAddress() ) ).queryItemValue( "ref", QUrl::FullyDecoded )
               == QString::fromLatin1( branch ) );
    }
}

TEST_CASE( "GitHub repositories are added with an address, a branch and a catalog path",
           "[plugins][E15][github]" )
{
    QTemporaryDir temp;
    PluginManager manager( QDir( temp.path() ).filePath( "data" ),
                           QDir( temp.path() ).filePath( "none" ) );
    manager.setPatStore( std::make_unique<MemoryPatStore>() );
    const auto add = [ & ]( const QVariantMap& options ) {
        return manager.manage( "repository_add", {}, options );
    };
    const auto added = add( { { "name", "Private packs" },
                              { "url", "https://github.com/Owner/Packs.git" },
                              { "branch", "main" },
                              { "path", "/catalog/plugins.json" },
                              { "sign_in", "github" } } );
    INFO( added.error.toStdString() );
    REQUIRE( added.ok() );
    const auto record = added.payload.value( "repository" ).toMap();
    CHECK( record.value( "url" ) == "https://github.com/Owner/Packs" );
    CHECK( record.value( "branch" ) == "main" );
    CHECK( record.value( "path" ) == "catalog/plugins.json" );
    CHECK( record.value( "signIn" ) == "github" );
    CHECK( record.value( "credentialSource" ) == "git-credential-manager" );
    CHECK( record.value( "signedIn" ) == false );
    CHECK_FALSE( manager.tokenKey( record.value( "id" ).toString() ).isEmpty() );

    // The same catalog, whatever the case of the owner and repository, is refused.
    CHECK( add( { { "name", "Again" },
                  { "url", "https://github.com/owner/packs" },
                  { "branch", "main" },
                  { "path", "catalog/plugins.json" },
                  { "sign_in", "github" } } )
               .error.contains( "already has this address" ) );
    // Another branch or file of the same repository is another repository.
    const auto other = add( { { "name", "Default branch" },
                              { "url", "https://github.com/Owner/Packs" },
                              { "sign_in", "github" },
                              { "credential_source", "personal-access-token" } } );
    INFO( other.error.toStdString() );
    REQUIRE( other.ok() );
    CHECK( other.payload.value( "repository" ).toMap().value( "branch" ) == "" );
    CHECK( other.payload.value( "repository" ).toMap().value( "path" ) == "plugins.json" );

    CHECK( add( { { "name", "Bad" }, { "url", "https://github.com/owner" }, { "sign_in", "github" } } )
               .error.contains( "https://github.com/<owner>/<repository>" ) );
    CHECK( add( { { "name", "Escape" },
                  { "url", "https://github.com/o/p" },
                  { "path", "../x.json" },
                  { "sign_in", "github" } } )
               .error.contains( "file in the repository" ) );
    CHECK( add( { { "name", "Source" },
                  { "url", "https://github.com/o/q" },
                  { "sign_in", "github" },
                  { "credential_source", "browser" } } )
               .error.contains( "credential_source" ) );

    const auto id = record.value( "id" ).toString();
    CHECK( manager.manage( "repository_update", {}, { { "repository", id }, { "branch", "dev" } } )
               .error.contains( "cannot be changed" ) );
    const auto switched = manager.manage(
        "repository_update", {}, { { "repository", id }, { "credential_source", "personal-access-token" } } );
    REQUIRE( switched.ok() );
    CHECK( switched.payload.value( "repository" ).toMap().value( "credentialSource" )
           == "personal-access-token" );
}

#ifdef CILOGG_TEST_HTTPS_SERVER
namespace {
const QByteArray ContentsPath = "/repos/Owner/Packs/contents/catalog/plugins.json";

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

QByteArray serialized( const QVariant& value )
{
    return QJsonDocument::fromVariant( value ).toJson( QJsonDocument::Compact );
}

QList<testhttps::RecordedRequest> requestsTo( const testhttps::CatalogServer& server,
                                              const QByteArray& path )
{
    QList<testhttps::RecordedRequest> found;
    for ( const auto& request : server.requests ) {
        if ( request.target.startsWith( path ) ) {
            found.append( request );
        }
    }
    return found;
}

QJsonObject entry( const QString& id, const QString& url )
{
    return QJsonObject{ { "id", id },
                        { "name", id },
                        { "version", "1.0.0" },
                        { "protocol_version", 1 },
                        { "os", platformName() },
                        { "arch", QSysInfo::buildCpuArchitecture() },
                        { "url", url },
                        { "sha256", QString( 64, '0' ) } };
}

QByteArray catalogOf( const QJsonArray& entries )
{
    return QJsonDocument( QJsonObject{ { "schema_version", 1 }, { "plugins", entries } } ).toJson();
}

struct GitHubFixture {
    QTemporaryDir temp;
    testhttps::CatalogServer server;
    testhttps::TrustingNetwork network;
    QString data;
    MemoryPatStore* tokens = nullptr;
    std::unique_ptr<PluginManager> manager;

    GitHubFixture()
    {
        data = QDir( temp.path() ).filePath( "data" );
        REQUIRE( QDir().mkpath( data ) );
        {
            QSettings settings( QDir( data ).filePath( "settings.ini" ), QSettings::IniFormat );
            settings.setValue( "gitExecutable", FakeGit::path() );
        }
        network.hostToLocalPort.insert( "api.github.com", server.port() );
        network.hostToLocalPort.insert( "downloads.example.test", server.port() );
        manager = std::make_unique<PluginManager>( data, QDir( temp.path() ).filePath( "none" ),
                                                   nullptr, &network );
        auto store = std::make_unique<MemoryPatStore>();
        tokens = store.get();
        manager->setPatStore( std::move( store ) );
    }

    QString add( const QVariantMap& extra = {} )
    {
        QVariantMap options{ { "name", "Private packs" },
                             { "url", "https://github.com/Owner/Packs" },
                             { "branch", "main" },
                             { "path", "catalog/plugins.json" },
                             { "sign_in", "github" } };
        for ( auto it = extra.cbegin(); it != extra.cend(); ++it ) {
            options.insert( it.key(), it.value() );
        }
        const auto added = manager->manage( "repository_add", {}, options );
        INFO( added.error.toStdString() );
        REQUIRE( added.ok() );
        return added.payload.value( "repository" ).toMap().value( "id" ).toString();
    }

    QVariantMap repository( const QString& id ) const
    {
        for ( const auto& value : manager->repositories() ) {
            if ( value.toMap().value( "id" ) == id ) {
                return value.toMap();
            }
        }
        return {};
    }

    QVariantMap fetch( const QString& id, const QString& origin )
    {
        return finishedJob( *manager,
                            manager->manage( "catalog", {}, { { "repository", id } }, origin ) );
    }

    QByteArray settingsText() const
    {
        QFile file( QDir( data ).filePath( "settings.ini" ) );
        REQUIRE( file.open( QIODevice::ReadOnly ) );
        return file.readAll();
    }
};
} // namespace
#endif

TEST_CASE( "A GitHub catalog is read through the contents API with the Git credential manager",
           "[plugins][E15][github][https]" )
{
#ifndef CILOGG_TEST_HTTPS_SERVER
    WARN( "This Qt build has no TLS server" );
    return;
#else
    GitHubFixture fixture;
    if ( !fixture.server.listening() ) {
        WARN( "No TLS backend is available" );
        return;
    }
    FakeGit git( "bearer", "gcm-token" );
    fixture.server.route( ContentsPath, { 200, catalogOf( {} ) } );
    const auto id = fixture.add();

    const auto job = fixture.fetch( id, "mcp" );
    INFO( serialized( job ).toStdString() );
    REQUIRE( job.value( "state" ) == "completed" );
    const auto requests = requestsTo( fixture.server, ContentsPath );
    REQUIRE( requests.size() == 1 );
    CHECK( requests.at( 0 ).target == ContentsPath + "?ref=main" );
    CHECK( requests.at( 0 ).headers.value( "authorization" ) == "Bearer gcm-token" );
    CHECK( requests.at( 0 ).headers.value( "accept" ) == "application/vnd.github.raw" );
    // The Git credential manager's github.com credential, asked silently.
    CHECK( waitUntil( [ & ] { return git.verbs().size() == 2; } ) );
    CHECK( git.verbs() == QStringList{ "fill", "approve" } );
    CHECK( git.calls().at( 0 ).value( "stdin" ).toString().contains( "host=github.com\n" ) );
    CHECK( git.calls().at( 0 ).value( "GCM_INTERACTIVE" ).toString() == "never" );
    CHECK( fixture.repository( id ).value( "signedIn" ) == true );
    CHECK( fixture.repository( id ).value( "state" ) == "empty" );

    // The credential is never written out (design 3.6).
    CHECK_FALSE( fixture.settingsText().contains( "gcm-token" ) );
    CHECK_FALSE( serialized( job ).contains( "gcm-token" ) );
    CHECK_FALSE( serialized( fixture.manager->jobs() ).contains( "gcm-token" ) );
    CHECK_FALSE( serialized( fixture.manager->repositories() ).contains( "gcm-token" ) );
#endif
}

TEST_CASE( "GitHub's 404 and 403 need a sign-in; only a 401 is a refused credential",
           "[plugins][E15][github][https]" )
{
#ifndef CILOGG_TEST_HTTPS_SERVER
    WARN( "This Qt build has no TLS server" );
    return;
#else
    GitHubFixture fixture;
    if ( !fixture.server.listening() ) {
        WARN( "No TLS backend is available" );
        return;
    }
    FakeGit git( "bearer", "stale,fresh" );
    const auto id = fixture.add();

    // A private repository without access answers 404: sign-in needed, and the credential, which
    // may be fine for other repositories, is not rejected.
    fixture.server.route( ContentsPath, { 404, R"({"message":"Not Found"})", "application/json" } );
    auto job = fixture.fetch( id, RequestOriginGui );
    CHECK( job.value( "state" ) == "failed" );
    CHECK( job.value( "error" ).toString().contains( "no access" ) );
    CHECK( fixture.repository( id ).value( "state" ) == "sign_in_required" );
    CHECK( git.verbs().count( "reject" ) == 0 );
    fixture.server.route( ContentsPath, { 403, R"({"message":"Forbidden"})", "application/json" } );
    CHECK( fixture.fetch( id, "mcp" ).value( "error" ).toString().contains( "no access" ) );
    CHECK( git.verbs().count( "reject" ) == 0 );

    // Codex review of #253: a rate limit (403 with the limit used up or a retry time, or 429) is
    // temporary, not a sign-in to replace.
    for ( const auto& limited :
          { testhttps::Route{ 403, R"({"message":"API rate limit exceeded"})", "application/json", 0,
                              { { "x-ratelimit-remaining", "0" } } },
            testhttps::Route{ 403, R"({"message":"secondary rate limit"})", "application/json", 0,
                              { { "retry-after", "60" } } },
            testhttps::Route{ 429, R"({"message":"Too many"})", "application/json", 0 } } ) {
        fixture.server.route( ContentsPath, limited );
        const auto limitedJob = fixture.fetch( id, "mcp" );
        INFO( limited.status );
        CHECK( limitedJob.value( "error" ).toString().contains( "rate limit" ) );
        CHECK( fixture.repository( id ).value( "state" ) == "failed" );
    }
    CHECK( git.verbs().count( "reject" ) == 0 );

    // 401 refuses the credential: a silent check leaves it, the GUI rejects it and asks once more.
    fixture.server.route( ContentsPath, { 401, R"({"message":"Bad credentials"})", "application/json" } );
    auto before = git.verbs().size();
    job = fixture.fetch( id, "mcp" );
    CHECK( job.value( "error" ).toString().contains( "Sign-in needed" ) );
    CHECK( git.verbs().mid( before ) == QStringList{ "fill" } );
    before = git.verbs().size();
    fixture.fetch( id, RequestOriginGui );
    CHECK( git.verbs().mid( before ) == QStringList{ "fill", "reject", "fill" } );
    CHECK( git.calls().at( before + 1 ).value( "stdin" ).toString().contains( "host=github.com\n" ) );
#endif
}

TEST_CASE( "A GitHub personal access token comes from the GUI or the CLI and stays with its repository",
           "[plugins][E15][github][https]" )
{
#ifndef CILOGG_TEST_HTTPS_SERVER
    WARN( "This Qt build has no TLS server" );
    return;
#else
    GitHubFixture fixture;
    if ( !fixture.server.listening() ) {
        WARN( "No TLS backend is available" );
        return;
    }
    FakeGit git( "fail" );
    fixture.server.route( ContentsPath, { 200, catalogOf( {} ) } );
    const auto id = fixture.add( { { "credential_source", "personal-access-token" } } );
    const auto key = fixture.manager->tokenKey( id );
    REQUIRE_FALSE( key.isEmpty() );
    const QVariantMap withToken{ { "repository", id },
                                 { "method", "personal-access-token" },
                                 { "token", "github_pat_secret" } };
    for ( const auto* origin : { "mcp", "python", "scenario", "" } ) {
        INFO( origin );
        CHECK( fixture.manager->manage( "repository_sign_in", {}, withToken, origin )
                   .error.contains( "only in the CILogg window" ) );
    }
    const auto signedIn = finishedJob(
        *fixture.manager,
        fixture.manager->manage( "repository_sign_in", {}, withToken, RequestOriginCli ) );
    INFO( serialized( signedIn ).toStdString() );
    REQUIRE( signedIn.value( "result" ).toMap().value( "signedIn" ) == true );
    CHECK( fixture.tokens->contains( key ) );
    // GitHub takes the token as a Bearer token.
    CHECK( requestsTo( fixture.server, ContentsPath ).last().headers.value( "authorization" )
           == "Bearer github_pat_secret" );
    CHECK( git.calls().isEmpty() );
    // A later silent check uses the stored token.
    REQUIRE( fixture.fetch( id, "mcp" ).value( "state" ) == "completed" );
    CHECK( requestsTo( fixture.server, ContentsPath ).last().headers.value( "authorization" )
           == "Bearer github_pat_secret" );
    CHECK_FALSE( fixture.settingsText().contains( "github_pat_secret" ) );
    CHECK_FALSE( serialized( fixture.manager->jobs() ).contains( "github_pat_secret" ) );

    // Sign Out deletes it; removing the repository deletes it too.
    finishedJob( *fixture.manager,
                 fixture.manager->manage( "repository_sign_out", {}, { { "repository", id } }, "mcp" ) );
    CHECK_FALSE( fixture.tokens->contains( key ) );
    // #339: without the repository's token (and without a GitHub sign-in) the catalog is read
    // without a token; a private repository answers 404 to that, which needs a sign-in.
    fixture.server.route( ContentsPath, { 404, R"({"message":"Not Found"})", "application/json" } );
    CHECK( fixture.fetch( id, "mcp" ).value( "error" ).toString().contains( "no access" ) );
    CHECK( fixture.repository( id ).value( "state" ) == "sign_in_required" );
    CHECK_FALSE( requestsTo( fixture.server, ContentsPath ).last().headers.contains( "authorization" ) );
    CHECK( git.calls().isEmpty() );
    fixture.server.route( ContentsPath, { 200, catalogOf( {} ) } );
    finishedJob( *fixture.manager,
                 fixture.manager->manage( "repository_sign_in", {}, withToken, RequestOriginGui ) );
    REQUIRE( fixture.tokens->contains( key ) );
    REQUIRE( fixture.manager->manage( "repository_remove", {}, { { "repository", id } } ).ok() );
    CHECK_FALSE( fixture.tokens->contains( key ) );
#endif
}

TEST_CASE( "Packages of a GitHub catalog get the credential only on api.github.com",
           "[plugins][E15][github][https]" )
{
#ifndef CILOGG_TEST_HTTPS_SERVER
    WARN( "This Qt build has no TLS server" );
    return;
#else
    GitHubFixture fixture;
    if ( !fixture.server.listening() ) {
        WARN( "No TLS backend is available" );
        return;
    }
    FakeGit git( "bearer", "package-token" );
    const QByteArray insidePath = "/repos/Owner/Packs/contents/catalog/packages/org.test.inside-1.0.0.zip";
    fixture.server.route(
        ContentsPath,
        { 200, catalogOf( { entry( "org.test.inside", "https://api.github.com" + QString::fromLatin1( insidePath ) ),
                            entry( "org.test.outside",
                                   "https://downloads.example.test/outside-1.0.0.zip" ) } ) } );
    fixture.server.route( insidePath, { 200, "not a zip", "application/octet-stream" } );
    fixture.server.route( "/outside-1.0.0.zip", { 200, "not a zip", "application/zip" } );
    const auto id = fixture.add();
    REQUIRE( fixture.fetch( id, "mcp" ).value( "state" ) == "completed" );

    // The package is downloaded as written, with the credential and the raw Accept header; the
    // bytes are then checked (here they do not match the SHA-256).
    const auto inside
        = finishedJob( *fixture.manager, fixture.manager->manage( "install", "org.test.inside", {} ) );
    CHECK( inside.value( "error" ).toString().contains( "SHA-256" ) );
    const auto insideRequests = requestsTo( fixture.server, insidePath );
    REQUIRE( insideRequests.size() == 1 );
    // From the catalog's branch, as the catalog was read (Codex review of #253).
    CHECK( insideRequests.at( 0 ).target == insidePath + "?ref=main" );
    CHECK( insideRequests.at( 0 ).headers.value( "authorization" ) == "Bearer package-token" );
    CHECK( insideRequests.at( 0 ).headers.value( "accept" ) == "application/vnd.github.raw" );

    // Another host gets no credential.
    const auto outside = finishedJob(
        *fixture.manager, fixture.manager->manage( "install", "org.test.outside", {} ) );
    CHECK( outside.value( "error" ).toString().contains( "SHA-256" ) );
    const auto outsideRequests = requestsTo( fixture.server, "/outside-1.0.0.zip" );
    REQUIRE( outsideRequests.size() == 1 );
    CHECK_FALSE( outsideRequests.at( 0 ).headers.contains( "authorization" ) );
    CHECK_FALSE( serialized( fixture.manager->jobs() ).contains( "package-token" ) );

    // A redirect away from api.github.com drops the credential.
    fixture.server.route( insidePath,
                          testhttps::Route{ 302, {}, "text/plain", 0,
                                            { { "Location", "https://downloads.example.test/moved.zip" } } } );
    fixture.server.route( "/moved.zip", { 200, "moved", "application/zip" } );
    finishedJob( *fixture.manager, fixture.manager->manage( "install", "org.test.inside", {} ) );
    const auto moved = requestsTo( fixture.server, "/moved.zip" );
    REQUIRE( moved.size() == 1 );
    CHECK_FALSE( moved.at( 0 ).headers.contains( "authorization" ) );
#endif
}

#ifdef CILOGG_TEST_HTTPS_SERVER
namespace {
constexpr auto SignInToken = "gho_signin_token_339";

// #339: an account signed in with GitHub, read from its (memory) store like at start.
std::unique_ptr<cilogg::github::GitHubAccount>
signedInGitHubAccount( const char* token = SignInToken )
{
    using namespace cilogg::github;
    auto store = std::make_unique<MemoryTokenStore>();
    store->write( QJsonDocument( QJsonObject{ { "token", QString::fromLatin1( token ) },
                                              { "login", "octo" } } )
                      .toJson( QJsonDocument::Compact ),
                  {} );
    // Its own requests (the revocation at sign-out) go nowhere: port 9 on this computer.
    const Endpoints nowhere{ QUrl( "https://127.0.0.1:9/login/oauth/authorize" ),
                             QUrl( "https://127.0.0.1:9/login/oauth/access_token" ),
                             QUrl( "https://127.0.0.1:9" ) };
    auto account = std::make_unique<GitHubAccount>( OAuthApp{ "test-client", "test-secret" },
                                                    nowhere, std::move( store ) );
    account->load();
    REQUIRE( account->state() == GitHubAccount::State::SignedIn );
    return account;
}
} // namespace
#endif

TEST_CASE( "GitHub repositories use the repository token, then the GitHub sign-in, then none",
           "[plugins][github][https][signin]" )
{
#ifndef CILOGG_TEST_HTTPS_SERVER
    WARN( "This Qt build has no TLS server" );
    return;
#else
    GitHubFixture fixture;
    if ( !fixture.server.listening() ) {
        WARN( "No TLS backend is available" );
        return;
    }
    FakeGit git( "fail" );
    auto account = signedInGitHubAccount();
    fixture.manager->setGitHubAccount( account.get() );
    fixture.server.route( ContentsPath, { 200, catalogOf( {} ) } );
    const auto id = fixture.add( { { "credential_source", "personal-access-token" } } );
    const auto signInBearer = QByteArray( "Bearer " ) + SignInToken;

    // No token of its own: the GitHub sign-in.
    auto job = fixture.fetch( id, "mcp" );
    INFO( serialized( job ).toStdString() );
    REQUIRE( job.value( "state" ) == "completed" );
    CHECK( requestsTo( fixture.server, ContentsPath ).last().headers.value( "authorization" )
           == signInBearer );
    CHECK( git.calls().isEmpty() );
    CHECK_FALSE( serialized( fixture.manager->jobs() ).contains( SignInToken ) );
    CHECK_FALSE( serialized( fixture.manager->repositories() ).contains( SignInToken ) );
    CHECK_FALSE( fixture.settingsText().contains( SignInToken ) );

    // The repository's own token wins over the sign-in.
    const QVariantMap withToken{ { "repository", id },
                                 { "method", "personal-access-token" },
                                 { "token", "github_pat_repository" } };
    finishedJob( *fixture.manager,
                 fixture.manager->manage( "repository_sign_in", {}, withToken, RequestOriginCli ) );
    REQUIRE( fixture.fetch( id, "mcp" ).value( "state" ) == "completed" );
    CHECK( requestsTo( fixture.server, ContentsPath ).last().headers.value( "authorization" )
           == "Bearer github_pat_repository" );
    finishedJob( *fixture.manager,
                 fixture.manager->manage( "repository_sign_out", {}, { { "repository", id } }, "mcp" ) );

    // GitHub refuses the sign-in: it is expired, and the catalog is read once more without it.
    fixture.server.handler = [ signInBearer ]( const testhttps::RecordedRequest& request )
        -> std::optional<testhttps::Route> {
        if ( request.headers.value( "authorization" ) == signInBearer ) {
            return testhttps::Route{ 401, R"({"message":"Bad credentials"})", "application/json" };
        }
        return std::nullopt;
    };
    QSignalSpy expired( account.get(), &cilogg::github::GitHubAccount::signInExpired );
    const auto before = requestsTo( fixture.server, ContentsPath ).size();
    job = fixture.fetch( id, "mcp" );
    INFO( serialized( job ).toStdString() );
    CHECK( job.value( "state" ) == "completed" );
    const auto retried = requestsTo( fixture.server, ContentsPath ).mid( before );
    REQUIRE( retried.size() == 2 );
    CHECK( retried.at( 0 ).headers.value( "authorization" ) == signInBearer );
    CHECK_FALSE( retried.at( 1 ).headers.contains( "authorization" ) );
    CHECK( expired.size() == 1 );
    CHECK( account->state() == cilogg::github::GitHubAccount::State::Expired );

    // From then on: no token at all.
    REQUIRE( fixture.fetch( id, "mcp" ).value( "state" ) == "completed" );
    CHECK_FALSE( requestsTo( fixture.server, ContentsPath ).last().headers.contains( "authorization" ) );
    CHECK( git.calls().isEmpty() );
#endif
}

TEST_CASE( "A GitHub sign-in comes before the Git credential manager",
           "[plugins][github][https][signin]" )
{
#ifndef CILOGG_TEST_HTTPS_SERVER
    WARN( "This Qt build has no TLS server" );
    return;
#else
    GitHubFixture fixture;
    if ( !fixture.server.listening() ) {
        WARN( "No TLS backend is available" );
        return;
    }
    FakeGit git( "bearer", "gcm-token" );
    auto account = signedInGitHubAccount();
    fixture.manager->setGitHubAccount( account.get() );
    fixture.server.route( ContentsPath, { 200, catalogOf( {} ) } );
    const auto id = fixture.add();

    REQUIRE( fixture.fetch( id, "mcp" ).value( "state" ) == "completed" );
    CHECK( requestsTo( fixture.server, ContentsPath ).last().headers.value( "authorization" )
           == QByteArray( "Bearer " ) + SignInToken );
    CHECK( git.calls().isEmpty() );

    // Signed out: the Git credential manager as before #339.
    account->signOut();
    REQUIRE( fixture.fetch( id, "mcp" ).value( "state" ) == "completed" );
    CHECK( requestsTo( fixture.server, ContentsPath ).last().headers.value( "authorization" )
           == "Bearer gcm-token" );
    CHECK( waitUntil( [ & ] { return !git.verbs().isEmpty(); } ) );
    CHECK( git.verbs().first() == "fill" );
#endif
}

TEST_CASE( "A 401 for a sign-in replaced meanwhile repeats the request with the new one",
           "[plugins][github][https][signin]" )
{
#ifndef CILOGG_TEST_HTTPS_SERVER
    WARN( "This Qt build has no TLS server" );
    return;
#else
    GitHubFixture fixture;
    if ( !fixture.server.listening() ) {
        WARN( "No TLS backend is available" );
        return;
    }
    FakeGit git( "fail" );
    auto oldAccount = signedInGitHubAccount();
    auto newAccount = signedInGitHubAccount( "gho_new_signin_token_339" );
    fixture.manager->setGitHubAccount( oldAccount.get() );
    const auto oldBearer = QByteArray( "Bearer " ) + SignInToken;
    fixture.server.route( ContentsPath, { 200, catalogOf( {} ) } );
    auto* manager = fixture.manager.get();
    auto* replacement = newAccount.get();
    // While the request with the old sign-in runs, the user signs out and in again.
    fixture.server.handler = [ oldBearer, manager, replacement ](
                                 const testhttps::RecordedRequest& request )
        -> std::optional<testhttps::Route> {
        if ( request.headers.value( "authorization" ) == oldBearer ) {
            manager->setGitHubAccount( replacement );
            return testhttps::Route{ 401, R"({"message":"Bad credentials"})", "application/json" };
        }
        return std::nullopt;
    };
    const auto id = fixture.add();

    const auto job = fixture.fetch( id, "mcp" );
    INFO( serialized( job ).toStdString() );
    CHECK( job.value( "state" ) == "completed" );
    const auto requests = requestsTo( fixture.server, ContentsPath );
    REQUIRE( requests.size() == 2 );
    CHECK( requests.at( 0 ).headers.value( "authorization" ) == oldBearer );
    CHECK( requests.at( 1 ).headers.value( "authorization" ) == "Bearer gho_new_signin_token_339" );
    // The new sign-in was not the one refused: it stays.
    CHECK( newAccount->state() == cilogg::github::GitHubAccount::State::SignedIn );
    CHECK( git.calls().isEmpty() );
#endif
}

TEST_CASE( "A refused GitHub sign-in leaves the Git credential manager its own recovery",
           "[plugins][github][https][signin]" )
{
#ifndef CILOGG_TEST_HTTPS_SERVER
    WARN( "This Qt build has no TLS server" );
    return;
#else
    GitHubFixture fixture;
    if ( !fixture.server.listening() ) {
        WARN( "No TLS backend is available" );
        return;
    }
    // The credential manager's cached credential is stale too; asked again, it has a fresh one.
    FakeGit git( "bearer", "stale,fresh" );
    auto account = signedInGitHubAccount();
    fixture.manager->setGitHubAccount( account.get() );
    const auto signInBearer = QByteArray( "Bearer " ) + SignInToken;
    fixture.server.route( ContentsPath, { 200, catalogOf( {} ) } );
    fixture.server.handler = [ signInBearer ]( const testhttps::RecordedRequest& request )
        -> std::optional<testhttps::Route> {
        const auto authorization = request.headers.value( "authorization" );
        if ( authorization == signInBearer || authorization == "Bearer stale" ) {
            return testhttps::Route{ 401, R"({"message":"Bad credentials"})", "application/json" };
        }
        return std::nullopt;
    };
    const auto id = fixture.add();

    // In the GUI: the sign-in is refused and expires, the stale credential is refused and
    // rejected, and the fresh one reads the catalog.
    const auto job = fixture.fetch( id, RequestOriginGui );
    INFO( serialized( job ).toStdString() );
    CHECK( job.value( "state" ) == "completed" );
    CHECK( account->state() == cilogg::github::GitHubAccount::State::Expired );
    const auto requests = requestsTo( fixture.server, ContentsPath );
    REQUIRE( requests.size() == 3 );
    CHECK( requests.at( 0 ).headers.value( "authorization" ) == signInBearer );
    CHECK( requests.at( 1 ).headers.value( "authorization" ) == "Bearer stale" );
    CHECK( requests.at( 2 ).headers.value( "authorization" ) == "Bearer fresh" );
    CHECK( waitUntil( [ & ] { return git.verbs().size() >= 3; } ) );
    CHECK( git.verbs().mid( 0, 3 ) == QStringList{ "fill", "reject", "fill" } );
#endif
}
