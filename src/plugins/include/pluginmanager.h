#pragma once
#include "packcanonical.h"
#include "plugincatalog.h"
#include "pluginprocess.h"
#include "pluginqueries.h"
#include "pluginrepositories.h"
#include "pluginrepository.h"
#include "pluginstorage.h"
#include "repositorycredentials.h"
#include <QElapsedTimer>
#include <QFile>
#include <QNetworkAccessManager>
#include <QPointer>
#include <QSet>
#include <QSettings>
#include <QVariantMap>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <vector>

namespace cilogg::github {
class GitHubAccount;
}

namespace cilogg::plugins {
class PackStore;

struct Result {
    QString error;
    QVariantMap payload;
    bool ok() const
    {
        return error.isEmpty();
    }
};

// Who started a request (docs/plugin-repositories.md 3.6). Set by the transport, never by a
// payload. Only `gui` may show a sign-in window; only `gui` and `cli` may submit a personal access
// token. An empty origin is treated like an automation origin.
inline const QString RequestOriginGui = QStringLiteral( "gui" );
inline const QString RequestOriginCli = QStringLiteral( "cli" );

class PluginManager final : public QObject {
    Q_OBJECT
public:
    explicit PluginManager( const QString& dataRoot = {}, const QString& shippedRoot = {},
                            QObject* parent = nullptr, QNetworkAccessManager* network = nullptr );
    ~PluginManager() override;
    void discover();
    QVariantList plugins() const;
    QVariantList jobs() const;
    Result manage( const QString& operation, const QString& pluginId, const QVariantMap& options,
                   const QString& origin = {} );
    // Where personal access tokens are kept (default: the operating system credential store).
    void setPatStore( std::unique_ptr<PatStore> store );
    // Sign in with GitHub (#339): GitHub repositories read with the repository's own token first,
    // then this account's sign-in, then without a token. None by default.
    void setGitHubAccount( cilogg::github::GitHubAccount* account );
    // The key the personal access token of an Azure DevOps repository is kept under: the CILogg
    // profile (the plugin data folder), the repository ID and its address, so neither another
    // CILogg copy nor a later repository with another address can read it. Empty when there is
    // no such repository.
    QString tokenKey( const QString& repositoryId ) const;
    Result invoke( const QString& pluginId, const QString& action, const QVariantMap& arguments,
                   const QVariantMap& context );
    Result job( const QString& id ) const;
    Result cancel( const QString& id );
    void closeFile( const QString& path, const QString& windowId = {} );
    void closeWindow( const QString& windowId );
    void shutdown();
    // The pre-E15 single catalog address; kept readable for older copies that share the folder.
    QString catalogUrl() const;
    // Plugin repositories in order (docs/plugin-repositories.md 3.1, 3.8).
    QVariantList repositories() const;
    // The entries of each repository's last successful fetch, in repository order, with the
    // installed version of each plugin.
    QVariantList catalogEntries() const;
    // Installed plugins that the repository they were installed from offers in a newer version
    // (docs/plugin-repositories.md 3.7), from the last catalog of each enabled repository: `id`,
    // `name`, `installed`, `available`, `repository`, `repositoryName`, `entry_id`, `skipped`
    // (Skip this version) and `majorChange` (a new major version, never installed automatically).
    QVariantList availableUpdates() const;
    // The silent update check (design 3.7): fetches, without a sign-in window, every enabled
    // repository not checked in the last 24 hours or without a saved catalog, then announces new
    // versions and starts automatic updates. The payload has the `jobId` of the fetch, empty when
    // no repository was due (the saved catalogs are still compared with the installed versions).
    Result runScheduledUpdateCheck();
    // The CILogg version that catalog `min_host_version` keys are compared with.
    void setHostVersion( const QString& version );
    QString hostVersion() const
    {
        return hostVersion_;
    }
    QVariantMap storageStatus() const;
    QString dataRoot() const
    {
        return dataRoot_;
    }

    // Plugin views and message boxes (docs/plugin-views.md). The UI owns the widgets; the
    // manager owns the protocol, the open-view registry and the open-message limit.
    QJsonArray viewDefinitions( const QString& pluginId ) const;
    Result openView( const QString& pluginId, const QString& viewId, const QVariantMap& context );
    void closeView( const QString& pluginId, const QString& viewId, const QString& windowId );
    // E17f: `extra` keys join `view/closed` (a dialog with `buttons`: `result` and `inputs`). The
    // inputs are dropped when the message would pass the event limit.
    void closeView( const QString& pluginId, const QString& viewId, const QString& windowId,
                    const QJsonObject& extra );
    bool sendViewEvent( const QString& pluginId, const QString& viewId, const QString& windowId,
                        const QJsonObject& event );
    // E17g2: `extra` carries `checked` and `value`; each joins the result only when the box had a
    // check box or an input.
    void finishMessage( const QString& pluginId, const QString& messageId, const QString& button,
                        bool timedOut, const QJsonObject& extra = {} );
    // E17g2 (docs/plugin-sdk-advanced.md sections 13.3 and 13.9): the window's answer to a
    // notification (an action id, "closed" or "timed_out") and to a file dialog. Each request is
    // answered once; later answers and unknown ids are ignored.
    void finishNotification( const QString& pluginId, const QString& notificationId,
                             const QString& action );
    void finishFileDialog( const QString& pluginId, const QString& requestId,
                           const QStringList& paths, bool cancelled );
    // At most `count` new notifications per plugin within `windowMs` (default 5 per 10 s).
    void setNotificationRateLimit( int count, int windowMs );
    void noteActiveWindow( const QString& windowId );
    QVariantMap viewState( const QString& pluginId, const QString& viewId ) const;
    void setViewState( const QString& pluginId, const QString& viewId, const QVariantMap& state );
    QString instanceId() const
    {
        return instanceId_;
    }
    void setInstanceId( const QString& id );
    // Grace period between cancel_plugin_job and the forced `cancelled` state (default 10 s).
    void setCancelGraceMs( int milliseconds );
    // At most `count` new message boxes per plugin within `windowMs` (default 10 per 5 s).
    void setMessageRateLimit( int count, int windowMs );
    // Process state of a plugin ("stopped" when it has no process); empty when unknown.
    QString pluginState( const QString& pluginId ) const;
    // Configuration packs (design 4.2-4.3): the application's check of a pack against the
    // user's items and the other enabled packs (name collisions, merged limits). It gets the
    // pack's ID, folder and manifest and returns the refusal, or an empty string. It runs when a
    // pack is enabled and before an update of an enabled pack is installed.
    using PackCheck = std::function<QString( const QString& id, const QString& directory,
                                             const QJsonObject& manifest )>;
    void setPackCheck( PackCheck check );
    // Called with the ID of each removed package, configuration packs included (also one whose
    // manifest no longer reads): E16c3, the application forgets the user's state of a pack's
    // items, so a later install starts them as new.
    using PackRemoved = std::function<void( const QString& id )>;
    void setPackRemoved( PackRemoved removed );
    // The plugin.json of an installed plugin as read, without the `get_plugins` fields; empty
    // when unknown.
    QJsonObject manifest( const QString& pluginId ) const;
    // The folder of an installed plugin; empty when unknown.
    QString pluginDirectory( const QString& pluginId ) const;
    // Where CILogg reads a configuration pack's effective content: its local store's content
    // folder (the installed version with the user's edits, design 4.6), or the installed folder
    // while the pack has no store.
    QString packContentDirectory( const QString& pluginId ) const;
    // The store commit the content folder was last written for ("" without one): a revision for
    // caches, which changes whenever that folder is written.
    QString packRevision( const QString& pluginId ) const;
    // The valid configuration packs the user enabled, in ID order. Cheaper than plugins().
    QStringList enabledPacks() const;

    // Host queries (docs/plugin-sdk-advanced.md section 5). Sent only while the plugin is ready
    // and reading its input, when it lists `method` both in plugin.json `handles` and in the
    // `features` of its initialize result, and while the circuit breaker allows the method.
    // `timeoutMs` is bounded by the method's maximum (0 means its default). `scope` groups the
    // queries of one view (viewScope()), which end when the view closes. Returns the query id, or
    // an empty string and *reason when nothing was sent (the callback then never runs).
    QString query( const QString& pluginId, const QString& method, const QJsonObject& params,
                   int timeoutMs, const QString& exclusiveKey, const QString& scope,
                   PluginQueries::Callback callback, QString* reason = nullptr );
    // The host stopped waiting: forgets the query and sends `query/cancel`.
    void cancelQuery( const QString& id );
    static QString viewScope( const QString& windowId, const QString& viewId );
    // Whether plugin.json lists `method` in `handles` (known before the plugin starts).
    bool declaresHandler( const QString& pluginId, const QString& method ) const;
    // Whether plugin.json declares `handles` at all: E17 keys on existing events go only to
    // such plugins (docs/plugin-sdk-advanced.md principle 11).
    bool declaresHandles( const QString& pluginId ) const;
    // Whether the running plugin handles `method`: `handles` and its initialize `features`.
    bool handles( const QString& pluginId, const QString& method ) const;
    PluginQueries& queries()
    {
        return *queries_;
    }

    // An enabled plugin with a valid manifest, for menus and shortcuts.
    struct MenuSource {
        QString id;
        QString name;
        QString directory;
        QJsonObject manifest;
        QStringList hidden; // menu locations the user hides
    };
    // Every enabled, valid plugin, in name order (the order of menu sections and shortcuts).
    std::vector<MenuSource> menuSources() const;
    // Plugin menus (docs/plugin-sdk-advanced.md section 7). Starts a stopped plugin, as clicking
    // one of its actions does (a dynamic submenu opening).
    Result startPlugin( const QString& pluginId );
    // Sends `ui/command`, starting the plugin when needed; at most MaxQueuedCommands wait for a
    // plugin that is starting. Refused when plugin.json `handles` lacks `ui/command`.
    Result sendCommand( const QString& pluginId, const QJsonObject& params );
    // The menu locations whose entries of this plugin the user hides (plugin_manage `menus`).
    QStringList hiddenMenuLocations( const QString& pluginId ) const;
    // E17d: what the host keeps per plugin view across sessions (kept table columns; E17g adds
    // more), at most MaxViewStateBytes of compact JSON (docs/plugin-sdk-advanced.md 10.5, 13.6).
    // (viewState() is the placement the host keeps since E13.)
    static constexpr int MaxViewStateBytes = 64 * 1024;
    QJsonObject keptViewState( const QString& pluginId, const QString& viewId ) const;
    // False when the state is over the limit (nothing is stored then).
    bool setKeptViewState( const QString& pluginId, const QString& viewId,
                           const QJsonObject& state );
    // The shortcuts the windows assigned to each plugin, for get_plugins and the Plugins and
    // Packs window: `key`, `title`, `declared`, `keys`, `state`, `reason`, `userSet`.
    void setShortcutReport( const std::map<QString, QVariantList>& report );
    // Whether `path` is a capture a plugin stream wrote (tab kind `plugin_stream`).
    bool isPluginCapture( const QString& path ) const;

Q_SIGNALS:
    void changed();
    void fileReady( const QString& path, bool follow, const QVariantMap& context );
    void panelUpdated( const QString& pluginId, const QJsonObject& panel,
                       const QVariantMap& context );
    void pluginStopped( const QString& pluginId );
    // view/update, view/show, view/hide, ui/message and ui/close_message from a plugin.
    // view/show and ui/message always carry the resolved target `window_id`.
    void viewRequest( const QString& pluginId, const QString& method, const QJsonObject& params );
    // The plugin (re)initialized and was sent view/opened for its open views.
    void pluginReady( const QString& pluginId );
    // Every frame sent to (`outgoing`) or read from a plugin process (PluginProcess).
    void protocolFrame( const QString& pluginId, bool outgoing, const QJsonObject& frame );
    // The plugin was disabled or removed: close its views without a result.
    void viewsRevoked( const QString& pluginId );
    // menu/update from a plugin, checked against its declared menu: `changes` are
    // `[{id, set: {title, icon, tooltip, enabled, visible, checked}}]`.
    void menuUpdated( const QString& pluginId, const QString& menuId, const QJsonArray& changes );
    // New versions that an update check found, each announced once and never when skipped
    // (availableUpdates() fields).
    void updatesFound( const QVariantList& updates );
    // An automatic update was installed: `id`, `name`, `from`, `to`, `repository`,
    // `repositoryName`.
    void autoUpdated( const QVariantMap& update );
    // An automatic update failed; reported once per version and tried again at the next check.
    // The fields of autoUpdated() with `to` the version that failed, and `error`.
    void autoUpdateFailed( const QVariantMap& update );

private:
    struct Entry {
        Manifest manifest;
        std::unique_ptr<PluginProcess> process;
        QString diagnostics;
        // `get_plugins` pack fields, read once at discovery (configpack.h packSummary).
        QVariantMap pack;
    };
    struct Job {
        QString id;
        QString pluginId;
        QString action;
        QString state = QStringLiteral( "pending" );
        QString error;
        QJsonObject params;
        QVariantMap context;
        QVariantMap result;
        QString outputPath;
        double progress = 0;
        bool cancelRequested = false;
        bool invocation = false;
        bool restartStarted = false;
        bool outputSupervised = false;
        qint64 outputReservation = 0;
        qint64 observedOutputBytes = 0;
    };
    struct Stream {
        QString pluginId;
        QString jobId;
        QString path;
        QVariantMap context;
        std::unique_ptr<QFile> file;
        quint64 nextSequence = 0;
    };
    struct OpenView {
        QString pluginId;
        QString viewId;
        QString windowId;
        QVariantMap context;
    };
    struct OpenMessage {
        QString pluginId;
        QString messageId;
        QString windowId;
        bool checkbox = false; // E17g2: the result carries `checked`
        bool input = false;    // E17g2: the result carries `value`
    };
    // E17g2: a shown notification or an open file dialog, answered once.
    struct OpenNotice {
        bool dialog = false; // a file dialog; otherwise a notification
        QString pluginId;
        QString id;
        QString windowId;
    };
    // One `catalog` or update-check job: every repository it fetches, at most
    // MaxParallelCatalogs at a time.
    struct CatalogRun {
        QString jobId;
        QStringList pending;
        QStringList requested; // every repository the job fetches
        int active = 0;
        bool finished = false;
        bool interactive = false; // started in the GUI: the credential manager may prompt
        bool updateCheck = false; // check_updates or the silent check (design 3.7)
        QString scope;            // check_updates: only the updates of this repository
        QStringList notDue;       // the silent check: repositories checked in the last 24 hours
        std::map<QString, CatalogRead> results;
        QStringList signInNeeded; // repositories that answered 401, 203 or a web page
    };
    // A staged automatic update waiting for its running plugin to stop (design 3.7).
    struct WaitingCommit {
        StagedPlugin staged;
        QString jobId;
        InstallSource source;
    };
    // The credential a download may attach, and only inside `scope` (design 3.6).
    struct DownloadAuth {
        CredentialPtr credential;
        std::optional<CredentialScope> scope;
        bool azureDevOps = false; // X-TFS-FedAuthRedirect: Suppress; 203 or HTML is a sign-in page
        // A GitHub repository (issue #242): its contents API answers with the raw file; 401 is a
        // refused credential, and 403 or 404 (GitHub's answer without access) need a sign-in.
        bool gitHub = false;
    };
    struct DownloadOutcome {
        QString error;
        bool signInNeeded = false;
        bool credentialRefused = false; // 401 to a request that carried the credential
    };
    using DownloadHandler
        = std::function<void( const QByteArray& bytes, const DownloadOutcome& outcome )>;
    struct DownloadState;
    // E16e: the answer of a REST call (Propose Changes): the HTTP status and the body are given
    // also for an error status, so a caller tells "not found" or "already exists" from a failure.
    struct RestOutcome {
        int status = 0;     // 0 when no HTTP answer came
        QString error;      // empty for a 2xx answer
        bool forbidden = false;    // 403: signed in, without write access
        bool signInNeeded = false; // 401, or a sign-in page instead of JSON
    };
    using RestHandler = std::function<void( const QByteArray& body, const RestOutcome& outcome )>;
    // A JSON REST call: GET, or POST, PUT or PATCH with `body`. HTTPS only, the credential only
    // inside `auth`'s scope, no redirect followed (a write is never sent on to another address),
    // at most `limit` bytes and 30 seconds. The handler runs unless the job is gone or cancelled.
    void restCall( const QByteArray& method, const QString& url, const QByteArray& body,
                   qint64 limit, const QString& jobId, RestHandler handler, DownloadAuth auth );
    // Propose Changes (pluginmanagerpropose.cpp, E16e1, design 4.8): pack_propose, and the GitHub
    // sign-in it uses (github_sign_in, github_sign_out).
    struct ProposeState;
    using ProposeStep = std::function<void()>;
    static bool proposeOperation( const QString& operation );
    Result manageProposal( const QString& operation, const QString& id,
                           const QVariantMap& options, const QString& origin );
    Result githubSignIn( const QVariantMap& options, const QString& origin );
    Result githubSignOut( const QVariantMap& options );
    // The installed pack's catalog entry's source_repository, when it was installed from a
    // repository whose catalog has it.
    std::optional<SourceRepository> packSourceRepository( const QString& id ) const;
    // The store key of the GitHub token of this CILogg profile.
    QString gitHubTokenKey() const;
    // Rejects a refused Git Credential Manager credential of a proposal started in the GUI.
    void rejectRefusedCredential( const std::shared_ptr<ProposeState>& state,
                                  const RestOutcome& outcome );
    // Approves a Git Credential Manager credential the host accepted.
    void approveWorkingCredential( const std::shared_ptr<ProposeState>& state );
    // The credential for the pack's source repository (GitHub or Azure DevOps).
    void proposeCredential( const std::shared_ptr<ProposeState>& state, ProposeStep next );
    void proposeLogin( const std::shared_ptr<ProposeState>& state, ProposeStep next );
    void proposeReadTip( const std::shared_ptr<ProposeState>& state, ProposeStep next );
    void proposeFetchFiles( const std::shared_ptr<ProposeState>& state, ProposeStep next );
    void proposePlan( const std::shared_ptr<ProposeState>& state, ProposeStep next );
    void proposeFreeBranch( const std::shared_ptr<ProposeState>& state, ProposeStep next );
    void noteBranchInJob( const std::shared_ptr<ProposeState>& state );
    void proposeWriteGitHub( const std::shared_ptr<ProposeState>& state );
    void proposeWriteAzure( const std::shared_ptr<ProposeState>& state );
    // No default for `outcome`: a nested struct with member initializers cannot be a default
    // argument inside its own class on GCC and Clang (independent review of #237).
    void proposeFail( const std::shared_ptr<ProposeState>& state, const QString& error );
    void proposeFail( const std::shared_ptr<ProposeState>& state, const QString& error,
                      const RestOutcome& outcome, const QVariantMap& extra = {} );
    // A REST call of the proposal: its error ends the job; otherwise `next` gets the JSON object.
    void proposeCall( const std::shared_ptr<ProposeState>& state, const QByteArray& method,
                      const QString& url, const QJsonObject& body, qint64 limit,
                      std::function<void( const QJsonObject& answer, int status )> next,
                      const QList<int>& acceptedErrors = {} );
    // The call that creates the branch (GitHub ref, Azure DevOps push): without a definitive answer
    // the branch may exist, so the outcome is reported as unknown with the branch's name.
    void proposeBranchWrite( const std::shared_ptr<ProposeState>& state, const QString& url,
                             const QJsonObject& body,
                             std::function<void( const QJsonObject& answer )> written );
    // After the branch is written: the pull request, or, when the host refuses it, the branch
    // removed again (`removeBranch` gets a callback with its outcome) before the job fails.
    void proposePullRequest( const std::shared_ptr<ProposeState>& state, const QString& url,
                             const QJsonObject& body,
                             std::function<void( const QJsonObject& pull )> opened,
                             std::function<void( RestHandler )> removeBranch );
    // How a repository's catalog is fetched: whether the credential manager may prompt, and the
    // method and token of a sign-in test.
    struct SignInRequest {
        bool interactive = false;
        QString method; // empty: the repository's credential source
        QByteArray token;
    };
    using CredentialDone = std::function<void( CredentialPtr credential, const QString& error )>;
    void handleUiMessage( const QString& pluginId, const QString& method,
                          const QJsonObject& params );
    // menu/update, and E17g toolbar/update and status/update (emitted as their window menus).
    void handleMenuUpdate( const QString& pluginId, const QString& method,
                           const QJsonObject& params );
    // Why a plugin cannot take a menu command now (missing, invalid, disabled, failed).
    Result usablePlugin( const QString& pluginId ) const;
    bool deliverCommand( const QString& pluginId, const QJsonObject& params );
    Result cancelJob( const QString& id, bool grace );
    void rejectMessage( const QString& pluginId, const QString& messageId, const QString& error );
    // E17g2: ui/notify, ui/close_notification, ui/clipboard and ui/file_dialog.
    void handleNotice( const QString& pluginId, const QString& method, const QJsonObject& params );
    void showNotification( const QString& pluginId, const QJsonObject& params );
    void openFileDialog( const QString& pluginId, const QJsonObject& params );
    void rejectNotice( const QString& pluginId, bool dialog, const QString& id,
                       const QString& error );
    std::vector<OpenNotice>::iterator findNotice( const QString& pluginId, bool dialog,
                                                  const QString& id );
    void sendViewOpened( PluginProcess* process, const OpenView& view );
    void revokeViews( const QString& pluginId );
    QString resolveWindow( const QString& requested ) const;
    bool declaresView( const QString& pluginId, const QString& viewId ) const;
    QString addJob( const QString& pluginId, const QString& action, const QVariantMap& context = {},
                    bool management = false );
    QVariantMap jobPayload( const Job& job ) const;
    void finishJob( const QString& id, const QString& error, const QVariantMap& result = {} );
    PluginProcess* ensureProcess( Entry& entry );
    void dispatchJob( const QString& id );
    void completeManagement( const QString& operation, const QString& pluginId,
                             const QString& jobId );
    void handleMessage( const QString& pluginId, const QJsonObject& frame );
    bool sendQueryFrame( const QString& pluginId, const QString& id, const QString& method,
                         const QJsonObject& params );
    void processStopped( const QString& pluginId );
    void stopStream( const QString& id, bool notify );
    void install( const QString& source, const QString& jobId, const QString& expectedId = {},
                  const QString& expectedVersion = {} );
    void commitWhenStopped( const StagedPlugin& stage, const QString& jobId,
                            const InstallSource& source );
    // HTTPS GET within `limit` bytes and 30 s. The handler runs later on this thread, and not
    // at all once the job is cancelled or CILogg shuts down. With a credential, redirects are
    // followed here (at most 5, HTTPS, each checked against the scope; the credential is dropped
    // once a hop leaves it), each hop with a fresh 30 s timer and the same limit. `auth` has no
    // default argument: GCC and Clang refuse one whose type is a nested struct with member
    // initializers, which is not complete inside its enclosing class.
    void download( const QString& url, qint64 limit, const QString& jobId, DownloadHandler handler,
                   DownloadAuth auth );
    void downloadHop( const QUrl& target, const std::shared_ptr<DownloadState>& state );
    QString gitExecutable() const;
    void acquireCredential( const RepositoryRecord& record, const AzureDevOpsLocation& location,
                            const SignInRequest& request, CredentialDone done );
    // A GitHub repository's credential (issue #242, #339), in this order: the repository's own
    // token (a PAT given now or stored) as a Bearer token; the GitHub sign-in; then, for the
    // credential manager source, the Git credential manager's for github.com, and for the PAT
    // source no credential at all (a null credential with an empty error: read without one).
    void acquireGitHubCredential( const RepositoryRecord& record, const SignInRequest& request,
                                  CredentialDone done );
    // A download with a repository's credential: after success a credential manager credential is
    // approved; after a refused one (401 with it attached) in an interactive operation, it is
    // rejected and `retry` runs once. `credentialFor` acquires the credential.
    void fetchWithCredential( const QString& url, qint64 limit, const QString& jobId,
                              const DownloadAuth& base, bool interactive, bool retried,
                              const std::function<void( CredentialDone )>& credentialFor,
                              const std::function<void( bool countsAsRetry )>& retry,
                              DownloadHandler done );
    // The catalog of one repository, signed in when it needs it. A credential manager
    // credential refused with 401 is rejected and asked for once more only when interactive.
    void fetchRepositoryCatalog( const RepositoryRecord& record, const QString& jobId,
                                 const SignInRequest& request, DownloadHandler done,
                                 bool retried = false );
    // A package, with the repository's credential inside its scope. As with a catalog, a credential
    // manager credential refused with 401 is rejected and asked for once more only when
    // interactive.
    void fetchPackage( const QJsonObject& entry, const QString& jobId, bool interactive,
                       bool retried = false );
    void downloadPackage( const QJsonObject& entry, const QString& jobId, const QString& url,
                          DownloadAuth auth );
    void stagePackage( const QJsonObject& entry, const QString& jobId, const QByteArray& bytes );
    QString tokenKeyFor( const RepositoryRecord& record ) const;
    // Tokens of removed repositories: listTokenDeletion() lists a key in the settings (the caller
    // persists them), deletePendingTokens() asks the store to delete every listed key that is not
    // already being deleted and deleteToken() asks for one key. A key stays listed until its
    // deletion works and is tried again at the next repository change and the next start.
    void listTokenDeletion( const QString& key );
    void deletePendingTokens();
    void deleteToken( const QString& key );
    Result manageRepositories( const QString& operation, const QVariantMap& options,
                               const QString& origin );
    Result signIn( const QVariantMap& options, const QString& origin );
    Result signOut( const QVariantMap& options );
    Result startCatalog( const QVariantMap& options, const QString& origin );
    void fetchNextCatalogs( const std::shared_ptr<CatalogRun>& run );
    void finishCatalog( const std::shared_ptr<CatalogRun>& run );
    // Update checks, Skip this version and automatic updates (pluginmanagerupdates.cpp).
    Result checkUpdates( const QVariantMap& options, const QString& origin );
    Result startUpdateCheck( const QStringList& ids, const QStringList& notDue,
                             const QString& scope, bool interactive );
    void finishUpdateCheck( const std::shared_ptr<CatalogRun>& run, const QVariantList& summaries,
                            const QString& error );
    Result skipUpdate( const QString& id, const QVariantMap& options );
    QVariantMap updateInfo( const QString& id, const Entry& entry ) const;
    // Entries of the plugin's source repository that are newer than the installed version, of
    // the same kind; `source` receives that repository.
    QList<QJsonObject> newerFromSource( const QString& id, const Entry& entry,
                                        std::optional<RepositoryRecord>* source ) const;
    // The newest of them within the installed major version: what auto-update installs.
    QJsonObject sameMajorUpdate( const QString& id ) const;
    bool updateCheckDue( const RepositoryRecord& record, const QDateTime& now ) const;
    bool updateCheckRunning() const;
    // Announces new versions and starts the automatic updates the saved catalogs allow;
    // `fetched` are the repositories this check fetched, whose failed updates are tried again.
    // Returns the plugins whose automatic update started.
    QStringList processUpdates( const QStringList& fetched );
    QString startAutoUpdate( const QVariantMap& update );
    void autoUpdateFinished( const Job& finished );
    void reportAutoUpdateFailure( QVariantMap update, const QString& error );
    // An install, update, remove or restart of `id` is running.
    bool managementRunning( const QString& id ) const;
    // Cancels the automatic update of `id` (every one when `id` is empty) that is downloading or
    // waiting for the plugin to stop, so an operation the user starts takes its place.
    void cancelAutoUpdate( const QString& id );
    void discardWaitingCommit( const QString& id );
    void updateCheckCancelled( const QString& jobId );
    // A removed plugin keeps no skipped, announced or failed version; an install or update the
    // user made clears a reported automatic-update failure.
    void forgetUpdates( const QString& id );
    // Configuration pack stores (pluginmanagerpacks.cpp, design 4.6).
    QString packStoreRoot() const;
    // Rebuilds a damaged store from the installed pack, keeping the local edits; with `create`,
    // also gives a pack installed before its store existed one. Empty when the store is usable.
    QString ensurePackStore( const QString& id, const Manifest& installed, bool create ) const;
    // Whether the pack's content folder may hold what an unfinished install or update wrote: its
    // journal is there and was not settled (finished or put back) in this session.
    bool packContentPending( const QString& id ) const;
    // Packs whose update journal was settled (the update finished or was put back) but could not
    // be removed: their content folder is current, so the pack still loads it.
    mutable QSet<QString> settledJournals_;
    // Before a pack is installed over an installed one: the merge with the local edits. Fails,
    // with the conflicts in `result`, when the strategy leaves conflicts unresolved.
    QString preparePackInstall( const StagedPlugin& staged, const QVariantMap& context,
                                PackFiles* shipped, std::optional<PackFiles>* merged,
                                QVariantMap* result ) const;
    // The local edits of the pack in `store` merged onto `incoming` (a new version, or the tip of
    // the pack's source for Propose Changes, E16e2) with the context's strategy, resolutions and
    // revision. Fails, with the conflicts, items and revision for the merge window in `result`
    // (needsMerge), while conflicts stay open; `proposal` words the messages for pack_propose.
    QString mergePackEdits( const PackStore& store, const PackFiles& incoming,
                            const QJsonObject& incomingManifest, const QVariantMap& context,
                            bool proposal, PackFiles* merged, QVariantMap* result ) const;
    // The store's part of an install or update, made before the package folder is replaced
    // (and put back with PackStore::rollback when that fails).
    QString finishPackInstall( const StagedPlugin& staged, const PackFiles& shipped,
                               const std::optional<PackFiles>& merged, const InstallSource& source );
    // The pack check on content an enabled pack would load (an update's merge, an edit, a
    // reset), written in the pack's layout into its store's check folder: the refusal, or "".
    QString checkPackFiles( const QString& id, const PackFiles& files,
                            const QJsonObject& manifest ) const;
    void removePackStore( const QString& pluginId );
    int packLocalEdits( const QString& pluginId ) const;
    static bool packOperation( const QString& operation );
    Result managePack( const QString& operation, const QString& id, const QVariantMap& options );
    void clearAutoUpdateFailure( const QString& id );
    // The last catalog of each repository is kept in the plugin data folder, so an update check
    // after a restart still knows the versions of a repository it skips (checked < 24 h ago).
    QString catalogCachePath( const RepositoryRecord& record ) const;
    void storeCatalog( const QString& repositoryId, const QByteArray& bytes );
    void loadCatalogCache();
    void removeCatalogCache( const RepositoryRecord& record );
    Result selectPackage( const QString& operation, const QString& id, const QVariantMap& options,
                          QJsonObject* selected ) const;
    QString installedSource( const QString& id ) const;
    QVariantMap sourceInfo( const QString& id, const Entry& entry ) const;
    QVariantList annotated( const QJsonArray& entries ) const;
    QString persistSettings();
    QString configurationKey( const QString& id ) const;
    void rememberSecretFields( const QString& id, const QJsonArray& fields );
    qint64 reservedCaptureBytes() const;
    void refreshCaptureUsage();
    void recordCaptureBytes( qint64 delta );
    void monitorStorage();
    void failStorageJob( QString pluginId, QString jobId, QString error );
    Result configureStorage( const QVariantMap& limits );
    QString dataRoot_;
    QString shippedRoot_;
    QSettings settings_;
    PluginRepositories repositories_;
    CaptureStorage storage_;
    QNetworkAccessManager network_;
    QNetworkAccessManager* networkAccess_;
    std::map<QString, std::unique_ptr<Entry>> entries_;
    PackCheck packCheck_;
    PackRemoved packRemoved_;
    std::map<QString, Job> jobs_;
    std::map<QString, Stream> streams_;
    std::vector<OpenView> openViews_;
    std::vector<OpenMessage> messages_;
    QStringList activeWindows_; // most recently active first
    QString instanceId_;
    int cancelGraceMs_ = 10000;
    std::map<QString, std::deque<qint64>> messageTimes_;
    QElapsedTimer clock_;
    int messageRateCount_ = 10;
    int messageRateWindowMs_ = 5000;
    std::vector<OpenNotice> notices_;
    std::map<QString, std::deque<qint64>> notificationTimes_;
    int notificationRateCount_ = 5;
    int notificationRateWindowMs_ = 10000;
    // Usable entries of each repository's last successful fetch, by repository ID.
    std::map<QString, QJsonArray> catalogs_;
    QString catalogJobId_;
    std::shared_ptr<CatalogRun> catalogRun_;
    std::shared_ptr<CatalogRun> updateRun_; // the running update check, separate from catalogs
    // When the silent check last tried each repository in this session, so a repository that
    // fails is tried again after a day and not at every scheduled tick.
    std::map<QString, QDateTime> lastScheduledAttempt_;
    // Plugin ID -> version of the automatic update tried in this session; tried again only after
    // its repository is fetched again.
    std::map<QString, QString> autoUpdateTried_;
    std::map<QString, WaitingCommit> waitingCommits_;
    QString hostVersion_;
    std::unique_ptr<PatStore> patStore_ = createSystemPatStore();
    QPointer<cilogg::github::GitHubAccount> gitHubAccount_;
    QStringList deletingTokens_; // token deletions the store is working on
    bool storageScanActive_ = false;
    int storageTicks_ = 0;
    quint64 storageScanGeneration_ = 0;
    bool shuttingDown_ = false;
    std::unique_ptr<PluginQueries> queries_;
    mutable QSet<QString> featureWarnings_; // plugin|method listed in handles or features only
    std::map<QString, std::vector<QJsonObject>> pendingCommands_; // ui/command until ready
    std::map<QString, QVariantList> shortcutReport_;
};
} // namespace cilogg::plugins
