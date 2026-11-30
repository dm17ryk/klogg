// Propose Changes, slice E16e1 (docs/plugin-repositories.md 4.8; decisions of 2026-11-30 in
// issue #149): pack_propose reads the pack's folder at the tip of its source branch through the
// GitHub or Azure DevOps REST API, merges the local edits onto it (refused with the conflicts when
// they do not merge cleanly: update the pack first), and writes the changed pack files as one
// commit on a new branch cilogg/<login>/<pack>-<date> with a pull request. Nothing is written
// without confirm: true; preview: true returns the plan. The GitHub sign-in is github_sign_in.
#include "pluginmanager.h"

#include "azuredevops.h"
#include "configpack.h"
#include "githubhost.h"
#include "log.h"
#include "packcanonical.h"
#include "packstore.h"
#include "pluginmanifest.h"
#include <QCryptographicHash>
#include <QDate>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPointer>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <algorithm>

namespace cilogg::plugins {
namespace {
constexpr qint64 MaxAnswerBytes = 1024 * 1024;     // one JSON answer
constexpr qint64 MaxTreeBytes = 16 * 1024 * 1024;  // a repository tree listing
constexpr qint64 MaxFileAnswerBytes = 4 * 1024 * 1024; // one file, base64 or JSON-encoded
constexpr int MaxPackSourceFiles = 64;             // the files of one pack read from its source
constexpr int MaxBranchAttempts = 20;
const QString ZeroObjectId = QString( 40, QLatin1Char( '0' ) );
const QString GitHubCredentialKey = QStringLiteral( "github/credentialSource" );

QString encodeSegments( const QString& path )
{
    QStringList parts;
    for ( const auto& part : path.split( '/' ) ) {
        parts.append( QString::fromLatin1( QUrl::toPercentEncoding( part ) ) );
    }
    return parts.join( '/' );
}

QString shortHash( const QString& text )
{
    return QString::fromLatin1(
        QCryptographicHash::hash( text.toUtf8(), QCryptographicHash::Sha256 ).toHex().left( 16 ) );
}

// The pack-relative file a store path is written to (as pluginmanagerpacks.cpp documentOf).
QString documentFor( const QString& storePath, const PackContent& content )
{
    const auto kind = packcanonical::kindOf( storePath );
    if ( kind == QLatin1String( "preview" ) || kind == QLatin1String( "block" )
         || kind == QLatin1String( "order" ) || kind == QLatin1String( "meta" ) ) {
        return content.previews;
    }
    if ( kind.startsWith( QLatin1String( "filter" ) ) ) {
        return content.filters;
    }
    if ( kind.startsWith( QLatin1String( "highlight" ) ) ) {
        return content.highlights;
    }
    if ( kind.startsWith( QLatin1String( "action" ) ) || kind.startsWith( QLatin1String( "response" ) ) ) {
        return content.actions;
    }
    return kind == QLatin1String( "file" ) ? packcanonical::itemOf( storePath ) : QString{};
}

QMap<QString, QByteArray> folderFiles( const QString& folder )
{
    QMap<QString, QByteArray> files;
    const QDir root( folder );
    QDirIterator it( folder, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories );
    while ( it.hasNext() ) {
        const auto path = it.next();
        QFile file( path );
        if ( file.open( QIODevice::ReadOnly ) ) {
            files.insert( root.relativeFilePath( path ), file.readAll() );
        }
    }
    return files;
}

// A file name from the source repository that is safe to write below a local folder (independent
// review of #237): relative, "/"-separated, no "\" (a separator on Windows), ":" (drives,
// alternate data streams), "." or ".." parts, control characters or Windows device names.
bool safeRemotePath( const QString& path )
{
    if ( path.isEmpty() || path.size() > 512 || path.startsWith( '/' ) || path.contains( '\\' )
         || path.contains( ':' ) ) {
        return false;
    }
    static const QRegularExpression device( QStringLiteral( "^(con|prn|aux|nul|com[0-9]|lpt[0-9])(\\..*)?$" ),
                                            QRegularExpression::CaseInsensitiveOption );
    const auto parts = path.split( '/' );
    return std::none_of( parts.cbegin(), parts.cend(), []( const QString& part ) {
        return part.isEmpty() || part == QLatin1String( "." ) || part == QLatin1String( ".." )
               || part.endsWith( '.' ) || part.endsWith( ' ' ) || device.match( part ).hasMatch()
               || std::any_of( part.cbegin(), part.cend(),
                               []( QChar c ) { return c.unicode() < 0x20 || c.unicode() == 0x7f; } );
    } );
}

QString writeFiles( const QString& folder, const QMap<QString, QByteArray>& files )
{
    const auto root = QDir::cleanPath( QDir( folder ).absolutePath() ) + '/';
    for ( auto file = files.cbegin(); file != files.cend(); ++file ) {
        const auto path = QDir( folder ).filePath( file.key() );
        // Never outside the folder, whatever a name says.
        if ( !safeRemotePath( file.key() )
             || !QDir::cleanPath( QFileInfo( path ).absoluteFilePath() ).startsWith( root ) ) {
            return QStringLiteral( "The source holds a file name CILogg does not accept: %1" )
                .arg( file.key().left( 128 ) );
        }
        QDir().mkpath( QFileInfo( path ).absolutePath() );
        QFile out( path );
        if ( !out.open( QIODevice::WriteOnly ) || out.write( file.value() ) != file.value().size() ) {
            return QStringLiteral( "Cannot write a temporary file." );
        }
    }
    return {};
}
} // namespace

struct PluginManager::ProposeState {
    QString jobId;
    QString packId;
    QString packName;
    bool interactive = false;
    bool preview = false;
    QString title;
    QString description;
    SourceRepository source;
    std::optional<GitHubRepository> github;
    std::optional<AzureDevOpsLocation> azure;
    QString azureApi; // https://dev.azure.com/<org>/<project>/_apis/git/repositories/<repo>
    DownloadAuth auth;
    QString login;
    // The source branch's tip, and the pack folder's files there (pack-relative path -> bytes).
    QString tipCommit;
    QString tipTree;
    QMap<QString, QString> fileRefs;  // pack-relative path -> blob ID (GitHub) or item path (Azure)
    QMap<QString, QString> fileModes; // pack-relative path -> Git mode (GitHub)
    QStringList toFetch;
    QMap<QString, QByteArray> tipFiles;
    // The plan: the files that change (pack-relative path -> new bytes) and the changed items.
    QMap<QString, QByteArray> changed;
    QVariantList items;
    QString branch;
    int attempt = 1;
    // The plan's revision (tip commit, branch and the changed files' bytes), and the one the
    // confirmation was given for: a different plan is not written (Codex review of #237).
    QString revision;
    QString expectedRevision;
    // GitHub: the blobs written, by pack-relative path.
    QMap<QString, QString> blobs;

    QString fullPath( const QString& relative ) const
    {
        return source.path.isEmpty() ? relative : source.path + '/' + relative;
    }
};

bool PluginManager::proposeOperation( const QString& operation )
{
    return operation == QLatin1String( "pack_propose" )
           || operation == QLatin1String( "github_sign_in" )
           || operation == QLatin1String( "github_sign_out" );
}

QString PluginManager::gitHubTokenKey() const
{
    auto profile = QFileInfo( dataRoot_ ).canonicalFilePath();
    if ( profile.isEmpty() ) {
        profile = QDir::cleanPath( QFileInfo( dataRoot_ ).absoluteFilePath() );
    }
#ifdef Q_OS_WIN
    profile = profile.toLower();
#endif
    return QStringLiteral( "%1/github/%2" ).arg( shortHash( profile ), GitHubHost );
}

std::optional<SourceRepository> PluginManager::packSourceRepository( const QString& id ) const
{
    const auto installed = repositories_.source( id );
    if ( installed.repository.isEmpty() ) {
        return std::nullopt;
    }
    const auto catalog = catalogs_.find( installed.repository );
    if ( catalog == catalogs_.end() ) {
        return std::nullopt;
    }
    // The installed version's entry; once the catalog lists only newer versions (Codex review of
    // #237), the newest entry of the pack in that repository: where a pack is authored does not
    // change with its version.
    QList<QJsonObject> same;
    for ( const auto& value : catalog->second ) {
        const auto entry = value.toObject();
        if ( entry.value( "id" ).toString() != id ) {
            continue;
        }
        if ( entry.value( "version" ).toString() == installed.version ) {
            return sourceRepository( entry );
        }
        same.append( entry );
    }
    return same.isEmpty() ? std::nullopt : sourceRepository( newestEntry( same ) );
}

Result PluginManager::manageProposal( const QString& operation, const QString& id,
                                      const QVariantMap& options, const QString& origin )
{
    if ( operation == QLatin1String( "github_sign_in" ) ) {
        return githubSignIn( options, origin );
    }
    if ( operation == QLatin1String( "github_sign_out" ) ) {
        return githubSignOut( options );
    }
    for ( auto option = options.cbegin(); option != options.cend(); ++option ) {
        static const QStringList known{ "confirm", "preview", "title", "description", "plan" };
        if ( !known.contains( option.key() ) ) {
            return { QStringLiteral( "Unknown pack_propose option: %1." ).arg( option.key().left( 64 ) ),
                     {} };
        }
    }
    const bool preview = options.value( "preview" ).toBool();
    // Nothing is pushed without confirmation (design 4.8).
    if ( !preview && options.value( "confirm" ) != QVariant( true ) ) {
        return { "pack_propose writes a branch and a pull request: give confirm: true (or "
                 "preview: true to see what it would propose).",
                 {} };
    }
    for ( const auto* key : { "title", "description", "plan" } ) {
        if ( options.contains( QLatin1String( key ) )
             && options.value( QLatin1String( key ) ).typeId() != QMetaType::QString ) {
            return { QStringLiteral( "%1 is text." ).arg( QLatin1String( key ) ), {} };
        }
    }
    const auto it = entries_.find( id );
    if ( it == entries_.end() ) {
        return { "Plugin not found.", {} };
    }
    const auto& manifest = it->second->manifest;
    if ( !isConfigPack( manifest.json ) || !manifest.valid() ) {
        return { "Propose Changes applies to valid configuration packs only.", {} };
    }
    const auto source = packSourceRepository( id );
    if ( !source ) {
        return { "The pack's catalog entry names no source repository, so its changes can only be "
                 "exported: use Export Changes and send the patch to the pack's maintainer.",
                 {} };
    }
    auto state = std::make_shared<ProposeState>();
    state->packId = id;
    state->packName = manifest.json.value( "name" ).toString( id );
    state->source = *source;
    state->preview = preview;
    state->interactive = origin == RequestOriginGui;
    state->title = options.value( "title" ).toString().trimmed();
    if ( state->title.isEmpty() ) {
        state->title = QStringLiteral( "%1: changes from CILogg" ).arg( state->packName );
    }
    state->description = options.value( "description" ).toString();
    state->expectedRevision = options.value( "plan" ).toString();
    state->github = parseGitHubRepository( source->url );
    if ( !state->github ) {
        // Only the organization, project and repository are used; the path is the pack's own.
        const auto address = parseAzureDevOpsAddress( source->url, source->branch );
        if ( address.location ) {
            state->azure = address.location;
            state->azureApi = QStringLiteral( "https://%1/%2/%3/_apis/git/repositories/%4" )
                                  .arg( AzureDevOpsHost, encodeSegments( state->azure->organization ),
                                        encodeSegments( state->azure->project ),
                                        encodeSegments( state->azure->repository ) );
        }
    }
    if ( !state->github && !state->azure ) {
        return { "Propose Changes works for packs authored on GitHub or Azure DevOps; this pack's "
                 "source is elsewhere, so use Export Changes.",
                 {} };
    }
    {
        PackStore store( packStoreRoot(), id );
        if ( !store.exists() || store.localEdits().isEmpty() ) {
            return { "The pack has no local changes to propose.", {} };
        }
    }
    state->jobId = addJob( id, QStringLiteral( "pack_propose" ),
                           { { "preview", preview }, { "repository", source->url } } );
    if ( state->jobId.isEmpty() ) {
        return { "Too many jobs.", {} };
    }
    LOG_INFO << "Pack proposal started id=" << id.toStdString() << " host="
             << ( state->github ? "github" : "azure-devops" ) << " preview=" << preview;
    proposeCredential( state, [ this, state ] {
        proposeLogin( state, [ this, state ] {
            proposeReadTip( state, [ this, state ] {
                proposeFetchFiles( state, [ this, state ] {
                    proposePlan( state, [ this, state ] {
                        proposeFreeBranch( state, [ this, state ] {
                            // What is written is what the preview showed, or nothing.
                            QCryptographicHash hash( QCryptographicHash::Sha256 );
                            // The source shown (Codex review of #237), the tip, the branch, the bytes.
                            hash.addData( ( state->source.url + '\n' + state->source.path + '\n'
                                            + state->source.branch + '\n' + state->tipCommit + '\n'
                                            + state->branch + '\n' )
                                              .toUtf8() );
                            for ( auto file = state->changed.cbegin(); file != state->changed.cend(); ++file ) {
                                hash.addData( file.key().toUtf8() + '\n' );
                                hash.addData( QCryptographicHash::hash( file.value(), QCryptographicHash::Sha256 ) );
                            }
                            state->revision = QString::fromLatin1( hash.result().toHex().left( 32 ) );
                            if ( !state->preview && !state->expectedRevision.isEmpty()
                                 && state->expectedRevision != state->revision ) {
                                proposeFail( state,
                                             QStringLiteral( "The pack's source or the proposal changed "
                                                             "since the preview: preview it again." ),
                                             {}, { { "previewOutdated", true } } );
                                return;
                            }
                            if ( state->preview ) {
                                QStringList files = state->changed.keys();
                                finishJob( state->jobId, {},
                                           { { "plugin", state->packId },
                                             { "repository", state->source.url },
                                             { "path", state->source.path },
                                             { "baseBranch", state->source.branch },
                                             { "branch", state->branch },
                                             { "title", state->title },
                                             { "description", state->description },
                                             { "plan", state->revision },
                                             { "items", state->items },
                                             { "files", files } } );
                                return;
                            }
                            if ( state->github ) {
                                proposeWriteGitHub( state );
                            }
                            else {
                                proposeWriteAzure( state );
                            }
                        } );
                    } );
                } );
            } );
        } );
    } );
    return job( state->jobId );
}

void PluginManager::proposeFail( const std::shared_ptr<ProposeState>& state, const QString& error )
{
    proposeFail( state, error, RestOutcome{}, {} );
}

void PluginManager::proposeFail( const std::shared_ptr<ProposeState>& state, const QString& error,
                                 const RestOutcome& outcome, const QVariantMap& extra )
{
    auto result = extra;
    if ( outcome.forbidden ) {
        // Without write access, Export Changes still works (design 4.8).
        result.insert( "forbidden", true );
        result.insert( "exportChanges", true );
    }
    if ( outcome.signInNeeded ) {
        result.insert( "signInNeeded", true );
        result.insert( "host", state->github ? GitHubHost : AzureDevOpsHost );
    }
    LOG_WARNING << "Pack proposal failed id=" << state->packId.toStdString() << " "
                << error.toStdString();
    finishJob( state->jobId,
               outcome.forbidden
                   ? QStringLiteral( "You have no write access to the pack's source repository. "
                                     "Use Export Changes and send the patch to the maintainer." )
                   : error,
               result );
}

void PluginManager::proposeCall( const std::shared_ptr<ProposeState>& state,
                                 const QByteArray& method, const QString& url,
                                 const QJsonObject& body, qint64 limit,
                                 std::function<void( const QJsonObject&, int )> next,
                                 const QList<int>& acceptedErrors )
{
    restCall( method, url,
              method == "GET" ? QByteArray{} : QJsonDocument( body ).toJson( QJsonDocument::Compact ),
              limit, state->jobId,
              [ this, state, next, acceptedErrors ]( const QByteArray& bytes,
                                                     const RestOutcome& outcome ) {
                  if ( !outcome.error.isEmpty() && !acceptedErrors.contains( outcome.status ) ) {
                      rejectRefusedCredential( state, outcome );
                      proposeFail( state, outcome.error, outcome );
                      return;
                  }
                  next( QJsonDocument::fromJson( bytes ).object(), outcome.status );
              },
              state->auth );
}

void PluginManager::rejectRefusedCredential( const std::shared_ptr<ProposeState>& state,
                                             const RestOutcome& outcome )
{
    // A Git Credential Manager credential the host refused (401) goes when the proposal was
    // started in the GUI, so the sign-in it offers asks again (the repository sign-in's rule).
    const auto& credential = state->auth.credential;
    if ( outcome.signInNeeded && state->interactive && credential
         && credential->source() == Credential::Source::GitCredentialManager ) {
        GitCredentialHelper::reject( gitExecutable(), *credential, this );
    }
}

void PluginManager::approveWorkingCredential( const std::shared_ptr<ProposeState>& state )
{
    // A Git Credential Manager credential the host accepted is approved, as every other request
    // that used one does (design 3.5; Codex review of #237): the preview and the confirmation are
    // separate jobs, and the second one takes the same credential again.
    const auto& credential = state->auth.credential;
    if ( credential && credential->source() == Credential::Source::GitCredentialManager ) {
        GitCredentialHelper::approve( gitExecutable(), *credential, this );
    }
}

void PluginManager::proposeCredential( const std::shared_ptr<ProposeState>& state, ProposeStep next )
{
    QPointer<PluginManager> self( this );
    const auto give = [ self, state, next ]( CredentialPtr credential, const QString& error,
                                             CredentialScope scope, bool azure ) {
        if ( !self ) {
            return;
        }
        const auto it = self->jobs_.find( state->jobId );
        if ( it == self->jobs_.end() || it->second.cancelRequested || self->shuttingDown_ ) {
            return;
        }
        if ( !credential ) {
            RestOutcome outcome;
            outcome.signInNeeded = true;
            self->proposeFail( state,
                               QStringLiteral( "Sign in to %1 first: %2" )
                                   .arg( azure ? AzureDevOpsHost : GitHubHost, error ),
                               outcome );
            return;
        }
        state->auth = DownloadAuth{ credential, scope, azure };
        next();
    };
    if ( state->github ) {
        const auto scope = CredentialScope::forHost( GitHubApiHost );
        if ( settings_.value( GitHubCredentialKey ).toString() == CredentialSourcePersonalAccessToken ) {
            patStore_->read( gitHubTokenKey(), [ give, scope ]( std::optional<QByteArray> token,
                                                                PatStore::Status status ) {
                if ( !token || token->isEmpty() ) {
                    give( nullptr,
                          status.error.isEmpty()
                              ? QStringLiteral( "sign in with a GitHub personal access token." )
                              : status.error,
                          scope, false );
                    return;
                }
                auto credential = std::make_shared<const Credential>(
                    Credential::Source::PersonalAccessToken, authorizationForGitHubToken( *token ) );
                wipeSecret( *token );
                give( credential, {}, scope, false );
            } );
            return;
        }
        GitCredentialHelper::fill( gitExecutable(), GitHubHost, state->interactive, this,
                                   [ give, scope ]( CredentialPtr credential,
                                                    GitCredentialHelper::Outcome outcome ) {
                                       give( credential, GitCredentialHelper::outcomeText( outcome ),
                                             scope, false );
                                   } );
        return;
    }
    // Azure DevOps: the credential of the repository the pack was installed from when it is in the
    // same organization (its PAT or the Git Credential Manager), otherwise the Git Credential
    // Manager for the source repository.
    const auto location = *state->azure;
    const auto scope = CredentialScope::forAzureDevOps( location );
    const auto installed = repositories_.find( repositories_.source( state->packId ).repository );
    if ( installed && installed->isAzureDevOps() && installed->azureDevOps()
         && installed->azureDevOps()->organization.compare( location.organization, Qt::CaseInsensitive )
                == 0 ) {
        SignInRequest request;
        request.interactive = state->interactive;
        acquireCredential( *installed, location, request,
                           [ give, scope ]( CredentialPtr credential, const QString& error ) {
                               give( credential, error, scope, true );
                           } );
        return;
    }
    GitCredentialHelper::fill( gitExecutable(), location, state->interactive, this,
                               [ give, scope ]( CredentialPtr credential,
                                                GitCredentialHelper::Outcome outcome ) {
                                   give( credential, GitCredentialHelper::outcomeText( outcome ),
                                         scope, true );
                               } );
}

void PluginManager::proposeLogin( const std::shared_ptr<ProposeState>& state, ProposeStep next )
{
    if ( state->github ) {
        proposeCall( state, "GET", QStringLiteral( "https://%1/user" ).arg( GitHubApiHost ), {},
                     MaxAnswerBytes, [ this, state, next ]( const QJsonObject& answer, int ) {
                         approveWorkingCredential( state );
                         state->login = answer.value( "login" ).toString();
                         next();
                     } );
        return;
    }
    proposeCall( state, "GET",
                 QStringLiteral( "https://%1/%2/_apis/connectionData?api-version=7.1-preview" )
                     .arg( AzureDevOpsHost, encodeSegments( state->azure->organization ) ),
                 {}, MaxAnswerBytes, [ this, state, next ]( const QJsonObject& answer, int ) {
                     approveWorkingCredential( state );
                     const auto user = answer.value( "authenticatedUser" ).toObject();
                     const auto account = user.value( "properties" )
                                              .toObject()
                                              .value( "Account" )
                                              .toObject()
                                              .value( "$value" )
                                              .toString();
                     state->login = account.isEmpty()
                                        ? user.value( "providerDisplayName" ).toString()
                                        : account;
                     next();
                 } );
}

void PluginManager::proposeReadTip( const std::shared_ptr<ProposeState>& state, ProposeStep next )
{
    const auto prefix = state->source.path.isEmpty() ? QString{} : state->source.path + '/';
    if ( state->github ) {
        const auto api = state->github->apiAddress();
        proposeCall(
            state, "GET", api + QStringLiteral( "/git/ref/heads/" ) + encodeSegments( state->source.branch ),
            {}, MaxAnswerBytes,
            [ this, state, api, prefix, next ]( const QJsonObject& reference, int status ) {
                if ( status == 404 ) {
                    proposeFail( state, QStringLiteral( "The pack's source branch %1 does not exist." )
                                            .arg( state->source.branch ) );
                    return;
                }
                state->tipCommit = reference.value( "object" ).toObject().value( "sha" ).toString();
                proposeCall(
                    state, "GET", api + QStringLiteral( "/git/commits/" ) + state->tipCommit, {},
                    MaxAnswerBytes,
                    [ this, state, api, prefix, next ]( const QJsonObject& commit, int ) {
                        state->tipTree = commit.value( "tree" ).toObject().value( "sha" ).toString();
                        proposeCall(
                            state, "GET",
                            api + QStringLiteral( "/git/trees/" ) + state->tipTree
                                + QStringLiteral( "?recursive=1" ),
                            {}, MaxTreeBytes,
                            [ this, state, prefix, next ]( const QJsonObject& tree, int ) {
                                if ( tree.value( "truncated" ).toBool() ) {
                                    proposeFail( state, QStringLiteral( "The source repository is too "
                                                                        "large to read." ) );
                                    return;
                                }
                                for ( const auto& value : tree.value( "tree" ).toArray() ) {
                                    const auto item = value.toObject();
                                    const auto path = item.value( "path" ).toString();
                                    if ( item.value( "type" ) == QLatin1String( "blob" )
                                         && path.startsWith( prefix ) ) {
                                        if ( !safeRemotePath( path.mid( prefix.size() ) ) ) {
                                            proposeFail( state, QStringLiteral( "The source holds a file "
                                                                                "name CILogg does not "
                                                                                "accept: %1" )
                                                                    .arg( path.left( 128 ) ) );
                                            return;
                                        }
                                        state->fileRefs.insert( path.mid( prefix.size() ),
                                                                item.value( "sha" ).toString() );
                                        state->fileModes.insert( path.mid( prefix.size() ),
                                                                 item.value( "mode" ).toString() );
                                    }
                                }
                                next();
                            },
                            { 404 } );
                    } );
            },
            { 404 } );
        return;
    }
    // Azure DevOps: the branch's commit, then the folder's items at that commit.
    proposeCall(
        state, "GET",
        state->azureApi + QStringLiteral( "/refs?filter=heads/%1&api-version=7.1" )
                              .arg( QString::fromLatin1( QUrl::toPercentEncoding( state->source.branch, "/" ) ) ),
        {}, MaxAnswerBytes,
        [ this, state, prefix, next ]( const QJsonObject& refs, int ) {
            const auto wanted = QStringLiteral( "refs/heads/" ) + state->source.branch;
            for ( const auto& value : refs.value( "value" ).toArray() ) {
                if ( value.toObject().value( "name" ).toString() == wanted ) {
                    state->tipCommit = value.toObject().value( "objectId" ).toString();
                }
            }
            if ( state->tipCommit.isEmpty() ) {
                proposeFail( state, QStringLiteral( "The pack's source branch %1 does not exist." )
                                        .arg( state->source.branch ) );
                return;
            }
            QUrlQuery query;
            query.addQueryItem( "scopePath", '/' + state->source.path );
            query.addQueryItem( "recursionLevel", "Full" );
            query.addQueryItem( "versionDescriptor.version", state->tipCommit );
            query.addQueryItem( "versionDescriptor.versionType", "commit" );
            query.addQueryItem( "api-version", "7.1" );
            proposeCall( state, "GET",
                         state->azureApi + QStringLiteral( "/items?" )
                             + query.toString( QUrl::FullyEncoded ),
                         {}, MaxTreeBytes,
                         [ this, state, prefix, next ]( const QJsonObject& items, int ) {
                             for ( const auto& value : items.value( "value" ).toArray() ) {
                                 const auto item = value.toObject();
                                 auto path = item.value( "path" ).toString();
                                 if ( path.startsWith( '/' ) ) {
                                     path.remove( 0, 1 );
                                 }
                                 if ( !item.value( "isFolder" ).toBool() && path.startsWith( prefix ) ) {
                                     if ( !safeRemotePath( path.mid( prefix.size() ) ) ) {
                                         proposeFail( state, QStringLiteral( "The source holds a file "
                                                                             "name CILogg does not "
                                                                             "accept: %1" )
                                                                 .arg( path.left( 128 ) ) );
                                         return;
                                     }
                                     state->fileRefs.insert( path.mid( prefix.size() ),
                                                             item.value( "path" ).toString() );
                                 }
                             }
                             next();
                         } );
        } );
}

void PluginManager::proposeFetchFiles( const std::shared_ptr<ProposeState>& state, ProposeStep next )
{
    // plugin.json first: it names the files the pack has.
    if ( state->tipFiles.isEmpty() && state->toFetch.isEmpty() ) {
        if ( !state->fileRefs.contains( QStringLiteral( "plugin.json" ) ) ) {
            proposeFail( state, QStringLiteral( "The source branch has no pack at %1." )
                                    .arg( state->source.path.isEmpty() ? QStringLiteral( "its root" )
                                                                       : state->source.path ) );
            return;
        }
        state->toFetch = { QStringLiteral( "plugin.json" ) };
    }
    if ( state->toFetch.isEmpty() ) {
        next();
        return;
    }
    const auto relative = state->toFetch.takeFirst();
    const auto stored = [ this, state, relative, next ]( const QByteArray& bytes ) {
        state->tipFiles.insert( relative, bytes );
        if ( relative == QLatin1String( "plugin.json" ) ) {
            // The pack's documents, its listed files and every file of its Lua folder (an
            // unlisted one makes the pack invalid, as on install).
            const auto manifest = QJsonDocument::fromJson( bytes ).object();
            PackContent content;
            if ( manifest.value( "id" ).toString() != state->packId
                 || !validatePackManifest( manifest, &content ).isEmpty() ) {
                proposeFail( state, QStringLiteral( "The source branch holds another pack, or a pack "
                                                    "this CILogg cannot read, at that path." ) );
                return;
            }
            QStringList wanted{ content.previews, content.filters, content.highlights, content.actions };
            for ( const auto& storePath : packcanonical::listedFiles( manifest ) ) {
                wanted.append( packcanonical::itemOf( storePath ) );
            }
            if ( !content.luaFolder.isEmpty() ) {
                for ( auto ref = state->fileRefs.cbegin(); ref != state->fileRefs.cend(); ++ref ) {
                    if ( ref.key().startsWith( content.luaFolder + '/' ) ) {
                        wanted.append( ref.key() );
                    }
                }
            }
            wanted.removeAll( QString{} );
            wanted.removeDuplicates();
            if ( wanted.size() > MaxPackSourceFiles ) {
                proposeFail( state, QStringLiteral( "The pack in the source branch has too many files." ) );
                return;
            }
            for ( const auto& file : wanted ) {
                if ( !state->fileRefs.contains( file ) ) {
                    proposeFail( state, QStringLiteral( "The pack in the source branch lacks a file "
                                                        "its manifest lists: %1" )
                                            .arg( file.left( 128 ) ) );
                    return;
                }
            }
            state->toFetch = wanted;
        }
        proposeFetchFiles( state, next );
    };
    if ( state->github ) {
        proposeCall( state, "GET",
                     state->github->apiAddress() + QStringLiteral( "/git/blobs/" )
                         + state->fileRefs.value( relative ),
                     {}, MaxFileAnswerBytes,
                     [ this, state, stored ]( const QJsonObject& blob, int ) {
                         if ( blob.value( "encoding" ).toString() != QLatin1String( "base64" ) ) {
                             proposeFail( state, QStringLiteral( "A file of the source could not be read." ) );
                             return;
                         }
                         const auto bytes = QByteArray::fromBase64(
                             blob.value( "content" ).toString().toLatin1().replace( '\n', "" ) );
                         if ( bytes.size() > MaxPackFileBytes ) {
                             proposeFail( state, QStringLiteral( "A file of the source exceeds 1 MiB." ) );
                             return;
                         }
                         stored( bytes );
                     } );
        return;
    }
    QUrlQuery query;
    query.addQueryItem( "path", state->fileRefs.value( relative ) );
    query.addQueryItem( "versionDescriptor.version", state->tipCommit );
    query.addQueryItem( "versionDescriptor.versionType", "commit" );
    query.addQueryItem( "includeContent", "true" );
    query.addQueryItem( "$format", "json" );
    query.addQueryItem( "api-version", "7.1" );
    proposeCall( state, "GET",
                 state->azureApi + QStringLiteral( "/items?" ) + query.toString( QUrl::FullyEncoded ),
                 {}, MaxFileAnswerBytes, [ this, state, stored ]( const QJsonObject& item, int ) {
                     if ( item.value( "contentMetadata" ).toObject().value( "isBinary" ).toBool() ) {
                         proposeFail( state, QStringLiteral( "A file of the source is not text." ) );
                         return;
                     }
                     const auto bytes = item.value( "content" ).toString().toUtf8();
                     if ( bytes.size() > MaxPackFileBytes ) {
                         proposeFail( state, QStringLiteral( "A file of the source exceeds 1 MiB." ) );
                         return;
                     }
                     stored( bytes );
                 } );
}

void PluginManager::proposePlan( const std::shared_ptr<ProposeState>& state, ProposeStep next )
{
    QTemporaryDir directory;
    if ( !directory.isValid() ) {
        proposeFail( state, QStringLiteral( "Cannot create a temporary folder." ) );
        return;
    }
    const auto tipFolder = directory.filePath( QStringLiteral( "tip" ) );
    if ( const auto error = writeFiles( tipFolder, state->tipFiles ); !error.isEmpty() ) {
        proposeFail( state, error );
        return;
    }
    const auto tip = Manifest::read( tipFolder );
    if ( !tip.valid() ) {
        proposeFail( state, QStringLiteral( "The pack in the source branch is not valid: %1" )
                                .arg( tip.error ) );
        return;
    }
    QString error;
    const auto theirs = packcanonical::fromPackFolder( tip.json, tipFolder, &error );
    if ( !error.isEmpty() ) {
        proposeFail( state, QStringLiteral( "The pack in the source branch cannot be read: %1" ).arg( error ) );
        return;
    }
    const PackStore store( packStoreRoot(), state->packId );
    const auto base = store.upstreamFiles();
    auto merged = store.files();
    if ( theirs != base ) {
        // The source moved past the installed version: the edits merge onto it as an update
        // would merge them, or the proposal stops (E16e1; the merge window in Propose is E16e2).
        const auto plan = store.planUpdate( theirs, MergeStrategy::Fail );
        if ( !plan.error.isEmpty() ) {
            proposeFail( state, plan.error );
            return;
        }
        if ( !plan.conflicts.isEmpty() ) {
            QVariantList conflicts;
            for ( const auto& conflict : plan.conflicts ) {
                conflicts.append( QVariantMap{ { "path", conflict.path },
                                               { "kind", conflict.kind },
                                               { "item", conflict.item },
                                               { "field", conflict.field } } );
            }
            proposeFail( state,
                         QStringLiteral( "The pack's source changed in the same places as your edits. "
                                         "Update the pack first (Update shows the merge window), then "
                                         "propose again." ),
                         {}, { { "conflicts", conflicts }, { "updateFirst", true } } );
            return;
        }
        merged = plan.merged;
    }
    // The documents and files whose items differ from the source tip, written as CILogg writes
    // the content folder; every other file stays as it is.
    PackContent content;
    validatePackManifest( tip.json, &content );
    QSet<QString> documents;
    auto paths = merged.keys() + theirs.keys();
    paths.removeDuplicates();
    paths.sort();
    for ( const auto& storePath : paths ) {
        if ( merged.value( storePath ) == theirs.value( storePath )
             && merged.contains( storePath ) == theirs.contains( storePath ) ) {
            continue;
        }
        const auto kind = packcanonical::kindOf( storePath );
        const auto state0 = !theirs.contains( storePath )   ? QStringLiteral( "added" )
                            : !merged.contains( storePath ) ? QStringLiteral( "deleted" )
                                                            : QStringLiteral( "edited" );
        state->items.append( QVariantMap{ { "path", storePath },
                                          { "kind", kind },
                                          { "item", packcanonical::itemOf( storePath ) },
                                          { "state", state0 } } );
        const auto document = documentFor( storePath, content );
        if ( !document.isEmpty() ) {
            documents.insert( QDir::cleanPath( document ) );
        }
    }
    const auto mineFolder = directory.filePath( QStringLiteral( "mine" ) );
    if ( const auto written = PackStore::writeFolder( mineFolder, merged, tip.json ); !written.isEmpty() ) {
        proposeFail( state, written );
        return;
    }
    const auto mine = folderFiles( mineFolder );
    for ( const auto& document : documents ) {
        if ( mine.contains( document ) && mine.value( document ) != state->tipFiles.value( document ) ) {
            state->changed.insert( document, mine.value( document ) );
        }
    }
    if ( state->changed.isEmpty() ) {
        proposeFail( state, QStringLiteral( "Your changes are already in the pack's source branch." ) );
        return;
    }
    if ( state->description.isEmpty() ) {
        // The changed items, as View Changes lists them (decided on 2026-11-30).
        QStringList lines{ QStringLiteral( "Changes to %1 made in CILogg:" ).arg( state->packName ), {} };
        for ( const auto& entry : state->items ) {
            const auto item = entry.toMap();
            lines.append( QStringLiteral( "- %1 %2 (%3)" )
                              .arg( item.value( "kind" ).toString(), item.value( "item" ).toString(),
                                    item.value( "state" ).toString() ) );
        }
        state->description = lines.join( '\n' );
    }
    next();
}

void PluginManager::proposeFreeBranch( const std::shared_ptr<ProposeState>& state, ProposeStep next )
{
    if ( state->attempt > MaxBranchAttempts ) {
        proposeFail( state, QStringLiteral( "No free branch name for the proposal." ) );
        return;
    }
    state->branch = proposeBranchName( state->login, state->packId, QDate::currentDate(), state->attempt );
    if ( state->github ) {
        proposeCall( state, "GET",
                     state->github->apiAddress() + QStringLiteral( "/git/ref/heads/" )
                         + encodeSegments( state->branch ),
                     {}, MaxAnswerBytes,
                     [ this, state, next ]( const QJsonObject&, int status ) {
                         if ( status == 404 ) {
                             next();
                             return;
                         }
                         ++state->attempt;
                         proposeFreeBranch( state, next );
                     },
                     { 404 } );
        return;
    }
    proposeCall( state, "GET",
                 state->azureApi + QStringLiteral( "/refs?filter=heads/%1&api-version=7.1" )
                                       .arg( QString::fromLatin1( QUrl::toPercentEncoding( state->branch, "/" ) ) ),
                 {}, MaxAnswerBytes, [ this, state, next ]( const QJsonObject& refs, int ) {
                     const auto wanted = QStringLiteral( "refs/heads/" ) + state->branch;
                     for ( const auto& value : refs.value( "value" ).toArray() ) {
                         if ( value.toObject().value( "name" ).toString() == wanted ) {
                             ++state->attempt;
                             proposeFreeBranch( state, next );
                             return;
                         }
                     }
                     next();
                 } );
}

void PluginManager::noteBranchInJob( const std::shared_ptr<ProposeState>& state )
{
    // A job cancelled while it writes still says which branch it was writing (independent review
    // of #237): get_plugin_job shows its context.
    const auto it = jobs_.find( state->jobId );
    if ( it != jobs_.end() ) {
        it->second.context.insert( QStringLiteral( "branch" ), state->branch );
    }
}

void PluginManager::proposeWriteGitHub( const std::shared_ptr<ProposeState>& state )
{
    noteBranchInJob( state );
    const auto api = state->github->apiAddress();
    // One blob per changed file, then the tree on the tip's, the commit, the branch and the PR.
    const auto pending = state->changed.keys();
    for ( const auto& relative : pending ) {
        if ( !state->blobs.contains( relative ) ) {
            proposeCall( state, "POST", api + QStringLiteral( "/git/blobs" ),
                         { { "content", QString::fromLatin1( state->changed.value( relative ).toBase64() ) },
                           { "encoding", "base64" } },
                         MaxAnswerBytes, [ this, state, relative ]( const QJsonObject& blob, int ) {
                             state->blobs.insert( relative, blob.value( "sha" ).toString() );
                             proposeWriteGitHub( state );
                         } );
            return;
        }
    }
    QJsonArray tree;
    for ( auto blob = state->blobs.cbegin(); blob != state->blobs.cend(); ++blob ) {
        const auto mode = state->fileModes.value( blob.key() );
        tree.append( QJsonObject{ { "path", state->fullPath( blob.key() ) },
                                  { "mode", mode.isEmpty() ? QStringLiteral( "100644" ) : mode },
                                  { "type", "blob" },
                                  { "sha", blob.value() } } );
    }
    proposeCall(
        state, "POST", api + QStringLiteral( "/git/trees" ),
        { { "base_tree", state->tipTree }, { "tree", tree } }, MaxAnswerBytes,
        [ this, state, api ]( const QJsonObject& newTree, int ) {
            proposeCall(
                state, "POST", api + QStringLiteral( "/git/commits" ),
                { { "message", state->title + QStringLiteral( "\n\n" ) + state->description },
                  { "tree", newTree.value( "sha" ).toString() },
                  { "parents", QJsonArray{ state->tipCommit } } },
                MaxAnswerBytes, [ this, state, api ]( const QJsonObject& commit, int ) {
                    const auto sha = commit.value( "sha" ).toString();
                    proposeBranchWrite(
                        state, api + QStringLiteral( "/git/refs" ),
                        { { "ref", QStringLiteral( "refs/heads/" ) + state->branch }, { "sha", sha } },
                        [ this, state, api ]( const QJsonObject& ) {
                            proposePullRequest(
                                state, api + QStringLiteral( "/pulls" ),
                                { { "title", state->title },
                                  { "head", state->branch },
                                  { "base", state->source.branch },
                                  { "body", state->description } },
                                [ this, state ]( const QJsonObject& pull ) {
                                    const auto url = pull.value( "html_url" ).toString();
                                    LOG_INFO << "Pack proposal opened id=" << state->packId.toStdString()
                                             << " number=" << pull.value( "number" ).toInt();
                                    finishJob( state->jobId, {},
                                               { { "plugin", state->packId },
                                                 { "pullRequest", url },
                                                 { "number", pull.value( "number" ).toInt() },
                                                 { "branch", state->branch },
                                                 { "baseBranch", state->source.branch },
                                                 { "files", QStringList( state->changed.keys() ) },
                                                 { "items", state->items } } );
                                },
                                [ this, state, api ]( RestHandler removed ) {
                                    restCall( "DELETE",
                                              api + QStringLiteral( "/git/refs/heads/" )
                                                  + encodeSegments( state->branch ),
                                              {}, MaxAnswerBytes, state->jobId, std::move( removed ),
                                              state->auth );
                                } );
                        } );
                } );
        } );
}

void PluginManager::proposeBranchWrite( const std::shared_ptr<ProposeState>& state,
                                        const QString& url, const QJsonObject& body,
                                        std::function<void( const QJsonObject& )> written )
{
    restCall( "POST", url, QJsonDocument( body ).toJson( QJsonDocument::Compact ), MaxAnswerBytes,
              state->jobId,
              [ this, state, written ]( const QByteArray& bytes, const RestOutcome& outcome ) {
                  if ( outcome.error.isEmpty() ) {
                      written( QJsonDocument::fromJson( bytes ).object() );
                      return;
                  }
                  rejectRefusedCredential( state, outcome );
                  // A refusal (4xx) created nothing. Without an answer, or with a server error,
                  // the branch may exist (independent review of #237).
                  if ( outcome.status >= 400 && outcome.status < 500 ) {
                      proposeFail( state, outcome.error, outcome );
                      return;
                  }
                  proposeFail( state,
                               QStringLiteral( "It is not known whether the branch %1 was created "
                                               "(%2): look for it in the repository before proposing "
                                               "again." )
                                   .arg( state->branch, outcome.error ),
                               RestOutcome{}, { { "branchUnknown", true }, { "leftBranch", state->branch } } );
              },
              state->auth );
}

void PluginManager::proposePullRequest( const std::shared_ptr<ProposeState>& state,
                                        const QString& url, const QJsonObject& body,
                                        std::function<void( const QJsonObject& )> opened,
                                        std::function<void( RestHandler )> removeBranch )
{
    restCall(
        "POST", url, QJsonDocument( body ).toJson( QJsonDocument::Compact ), MaxAnswerBytes,
        state->jobId,
        [ this, state, opened, removeBranch ]( const QByteArray& bytes, const RestOutcome& outcome ) {
            if ( outcome.error.isEmpty() ) {
                opened( QJsonDocument::fromJson( bytes ).object() );
                return;
            }
            // A credential refused here (it expired since the branch was written) goes as on any
            // other call (Codex review of #237).
            rejectRefusedCredential( state, outcome );
            // Only a definitive refusal (4xx) removes the branch. Without an answer, or with a
            // server error, the pull request may have been opened, so the branch stays and the
            // outcome is unknown (Codex review of #237).
            if ( outcome.status < 400 || outcome.status >= 500 ) {
                LOG_WARNING << "Pack proposal pull request outcome unknown id="
                            << state->packId.toStdString() << " status=" << outcome.status;
                proposeFail( state,
                             QStringLiteral( "It is not known whether the pull request was opened "
                                             "(%1). The branch %2 is kept: look for the pull request "
                                             "in the repository before proposing again." )
                                 .arg( outcome.error, state->branch ),
                             {}, { { "pullRequestUnknown", true }, { "leftBranch", state->branch } } );
                return;
            }
            // No branch is left behind for a pull request that was not opened (Codex review of
            // #237): a retry starts clean; a branch that cannot be removed is named.
            removeBranch( [ this, state, outcome ]( const QByteArray&, const RestOutcome& removal ) {
                const bool removed = removal.error.isEmpty();
                LOG_WARNING << "Pack proposal branch " << ( removed ? "removed" : "left" )
                            << " after the pull request failed id=" << state->packId.toStdString();
                auto shown = outcome;
                shown.forbidden = false; // the branch was written: the access is there, the PR not
                proposeFail( state,
                             removed ? QStringLiteral( "The pull request could not be opened (%1), so "
                                                       "the branch was removed again." )
                                           .arg( outcome.error )
                                     : QStringLiteral( "The pull request could not be opened (%1); the "
                                                       "branch %2 is left in the repository." )
                                           .arg( outcome.error, state->branch ),
                             shown,
                             removed ? QVariantMap{ { "pullRequestRefused", true } }
                                     : QVariantMap{ { "pullRequestRefused", true },
                                                    { "leftBranch", state->branch } } );
            } );
        },
        state->auth );
}

void PluginManager::proposeWriteAzure( const std::shared_ptr<ProposeState>& state )
{
    QJsonArray changes;
    for ( auto file = state->changed.cbegin(); file != state->changed.cend(); ++file ) {
        changes.append( QJsonObject{
            { "changeType", "edit" },
            { "item", QJsonObject{ { "path", '/' + state->fullPath( file.key() ) } } },
            { "newContent", QJsonObject{ { "content", QString::fromLatin1( file.value().toBase64() ) },
                                         { "contentType", "base64encoded" } } } } );
    }
    // A push creates the branch from the tip commit with one commit holding the changes.
    const QJsonObject push{
        { "refUpdates", QJsonArray{ QJsonObject{ { "name", QStringLiteral( "refs/heads/" ) + state->branch },
                                                 { "oldObjectId", ZeroObjectId } } } },
        { "commits", QJsonArray{ QJsonObject{
                         { "comment", state->title + QStringLiteral( "\n\n" ) + state->description },
                         { "parents", QJsonArray{ state->tipCommit } },
                         { "changes", changes } } } } };
    noteBranchInJob( state );
    proposeBranchWrite(
        state, state->azureApi + QStringLiteral( "/pushes?api-version=7.1" ), push,
        [ this, state ]( const QJsonObject& pushed ) {
            const auto newCommit = pushed.value( "refUpdates" )
                                       .toArray()
                                       .first()
                                       .toObject()
                                       .value( "newObjectId" )
                                       .toString();
            proposePullRequest(
                state, state->azureApi + QStringLiteral( "/pullrequests?api-version=7.1" ),
                { { "sourceRefName", QStringLiteral( "refs/heads/" ) + state->branch },
                  { "targetRefName", QStringLiteral( "refs/heads/" ) + state->source.branch },
                  { "title", state->title },
                  { "description", state->description } },
                [ this, state ]( const QJsonObject& pull ) {
                    const auto id = pull.value( "pullRequestId" ).toInt();
                    auto web = pull.value( "repository" ).toObject().value( "webUrl" ).toString();
                    if ( web.isEmpty() ) {
                        web = state->azure->repositoryAddress();
                    }
                    const auto url = QStringLiteral( "%1/pullrequest/%2" ).arg( web ).arg( id );
                    LOG_INFO << "Pack proposal opened id=" << state->packId.toStdString()
                             << " number=" << id;
                    finishJob( state->jobId, {},
                               { { "plugin", state->packId },
                                 { "pullRequest", url },
                                 { "number", id },
                                 { "branch", state->branch },
                                 { "baseBranch", state->source.branch },
                                 { "files", QStringList( state->changed.keys() ) },
                                 { "items", state->items } } );
                },
                [ this, state, newCommit ]( RestHandler removed ) {
                    // Deletes the branch: its ref from the pushed commit to none.
                    const QJsonArray update{ QJsonObject{
                        { "name", QStringLiteral( "refs/heads/" ) + state->branch },
                        { "oldObjectId", newCommit },
                        { "newObjectId", ZeroObjectId } } };
                    // Azure DevOps answers 200 and says per ref whether it was updated (Codex
                    // review of #237): a refused update leaves the branch.
                    restCall( "POST", state->azureApi + QStringLiteral( "/refs?api-version=7.1" ),
                              QJsonDocument( update ).toJson( QJsonDocument::Compact ), MaxAnswerBytes,
                              state->jobId,
                              [ removed ]( const QByteArray& bytes, const RestOutcome& outcome ) {
                                  auto checked = outcome;
                                  if ( checked.error.isEmpty() ) {
                                      const auto result = QJsonDocument::fromJson( bytes )
                                                              .object()
                                                              .value( "value" )
                                                              .toArray()
                                                              .first()
                                                              .toObject();
                                      if ( !result.value( "success" ).toBool() ) {
                                          checked.error = QStringLiteral( "The branch was not removed (%1)." )
                                                              .arg( result.value( "updateStatus" ).toString() );
                                      }
                                  }
                                  removed( bytes, checked );
                              },
                              state->auth );
                } );
        } );
}

Result PluginManager::githubSignIn( const QVariantMap& options, const QString& origin )
{
    for ( auto option = options.cbegin(); option != options.cend(); ++option ) {
        if ( option.key() != QLatin1String( "method" ) && option.key() != QLatin1String( "token" ) ) {
            return { QStringLiteral( "Unknown github_sign_in option: %1." ).arg( option.key().left( 64 ) ),
                     {} };
        }
    }
    const auto method = options.value( "method", CredentialSourceGitCredentialManager ).toString();
    if ( method != CredentialSourceGitCredentialManager && method != CredentialSourcePersonalAccessToken ) {
        return { "method is git-credential-manager or personal-access-token.", {} };
    }
    auto token = options.value( "token" ).toString().toUtf8();
    if ( !token.isEmpty() && method != CredentialSourcePersonalAccessToken ) {
        return { "A token is given with method personal-access-token.", {} };
    }
    // A token only from the GUI or the CLI, never from MCP or Python (the E15 rule).
    if ( !token.isEmpty() && origin != RequestOriginGui && origin != RequestOriginCli ) {
        return { "A personal access token is accepted only from the GUI or the CLI.", {} };
    }
    const auto jobId = addJob( {}, QStringLiteral( "github_sign_in" ), { { "method", method } } );
    if ( jobId.isEmpty() ) {
        return { "Too many jobs.", {} };
    }
    const bool interactive = origin == RequestOriginGui;
    const auto test = [ this, jobId, method, interactive ]( CredentialPtr credential,
                                                            const QByteArray& keep ) {
        if ( !credential ) {
            finishJob( jobId, QStringLiteral( "No GitHub credential." ) );
            return;
        }
        restCall( "GET", QStringLiteral( "https://%1/user" ).arg( GitHubApiHost ), {}, MaxAnswerBytes,
                  jobId,
                  [ this, jobId, method, credential, keep, interactive ]( const QByteArray& bytes,
                                                                          const RestOutcome& outcome ) {
                      if ( !outcome.error.isEmpty() ) {
                          const auto failed = [ this, jobId, outcome ] {
                              finishJob( jobId, QStringLiteral( "The GitHub sign-in does not work: %1" )
                                                    .arg( outcome.error ),
                                         { { "signInNeeded", outcome.signInNeeded } } );
                          };
                          // A credential the Git Credential Manager kept that GitHub refuses goes,
                          // so the next sign-in asks again; only for a sign-in started in the GUI
                          // (Codex review of #237, the rule of the repository sign-in).
                          if ( outcome.signInNeeded && interactive
                               && credential->source() == Credential::Source::GitCredentialManager ) {
                              GitCredentialHelper::reject( gitExecutable(), *credential, this,
                                                           [ failed ]( GitCredentialHelper::Outcome ) {
                                                               failed();
                                                           } );
                              return;
                          }
                          failed();
                          return;
                      }
                      const auto login = QJsonDocument::fromJson( bytes ).object().value( "login" ).toString();
                      if ( method == CredentialSourceGitCredentialManager ) {
                          settings_.setValue( GitHubCredentialKey, method );
                          GitCredentialHelper::approve( gitExecutable(), *credential, this );
                          finishJob( jobId, {}, { { "login", login }, { "method", method } } );
                          return;
                      }
                      if ( keep.isEmpty() ) {
                          settings_.setValue( GitHubCredentialKey, method );
                          finishJob( jobId, {}, { { "login", login }, { "method", method } } );
                          return;
                      }
                      // The token is stored only once it works, and the method switches only once
                      // it is stored (independent review of #237): a failed store keeps the sign-in
                      // that worked before.
                      patStore_->write( gitHubTokenKey(), keep,
                                        [ this, jobId, login, method ]( PatStore::Status status ) {
                                            if ( status.error.isEmpty() ) {
                                                settings_.setValue( GitHubCredentialKey, method );
                                            }
                                            finishJob( jobId, status.error,
                                                       { { "login", login },
                                                         { "method", method },
                                                         { "sessionOnly", status.sessionOnly } } );
                                        } );
                  },
                  DownloadAuth{ credential, CredentialScope::forHost( GitHubApiHost ), false } );
    };
    if ( method == CredentialSourcePersonalAccessToken ) {
        if ( token.isEmpty() ) {
            QPointer<PluginManager> self( this );
            patStore_->read( gitHubTokenKey(), [ self, test ]( std::optional<QByteArray> stored,
                                                               PatStore::Status ) {
                if ( !self ) {
                    return;
                }
                if ( !stored || stored->isEmpty() ) {
                    test( nullptr, {} );
                    return;
                }
                auto credential = std::make_shared<const Credential>(
                    Credential::Source::PersonalAccessToken, authorizationForGitHubToken( *stored ) );
                wipeSecret( *stored );
                test( credential, {} );
            } );
        }
        else {
            const auto credential = std::make_shared<const Credential>(
                Credential::Source::PersonalAccessToken, authorizationForGitHubToken( token ) );
            test( credential, token );
            wipeSecret( token );
        }
        return job( jobId );
    }
    GitCredentialHelper::fill( gitExecutable(), GitHubHost, origin == RequestOriginGui, this,
                               [ this, jobId, test ]( CredentialPtr credential,
                                                      GitCredentialHelper::Outcome outcome ) {
                                   if ( !credential ) {
                                       finishJob( jobId, GitCredentialHelper::outcomeText( outcome ),
                                                  { { "signInNeeded", true } } );
                                       return;
                                   }
                                   test( credential, {} );
                               } );
    return job( jobId );
}

Result PluginManager::githubSignOut( const QVariantMap& options )
{
    if ( !options.isEmpty() ) {
        return { "github_sign_out takes no options.", {} };
    }
    settings_.remove( GitHubCredentialKey );
    const auto jobId = addJob( {}, QStringLiteral( "github_sign_out" ) );
    if ( jobId.isEmpty() ) {
        return { "Too many jobs.", {} };
    }
    // It does not touch the Git credential manager, which Git also uses (as repository_sign_out).
    patStore_->remove( gitHubTokenKey(), [ this, jobId ]( PatStore::Status status ) {
        finishJob( jobId, status.error );
    } );
    return job( jobId );
}
} // namespace cilogg::plugins
