#include "versionchecker.h"

#include "githubaccount.h"
#include "klogg_version.h"
#include "log.h"
#include "updatearguments.h"
#include "updatefiles.h"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <system_error>
#include <thread>
#include <utility>

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QStandardPaths>
#include <QSysInfo>
#include <QTimer>
#include <QUuid>
#include <QVersionNumber>

#include <karchive.h>
#include <karchiveentry.h>
#include <kzip.h>

namespace {
constexpr auto ReleasesUrl = "https://api.github.com/repos/dm17ryk/klogg/releases?per_page=30";
constexpr auto ManifestName = "cilogg-update-manifest.json";
// #339: how long a release check waits for the stored GitHub sign-in to be read.
constexpr int AccountLoadWaitMs = 15 * 1000;
// The scheduled transaction, armed for the next clean exit (or ready for a manual install).
constexpr auto PendingFileName = "pending-update.json";
// The transaction handed to the helper at exit. The next start of this installation either
// finds the new version running (completed) or reports why the install did not happen.
constexpr auto LaunchedFileName = "pending-update.launched.json";
// A launch record taken over by the one process that reports it. A leftover (crash) is turned
// back into a ready update at the next activation, without a report.
constexpr auto ReconcilingFileName = "pending-update.reconciling.json";
// A ready record on its way to PendingFileName (written, then renamed without replacing).
constexpr auto RestoreFilePrefix = "pending-update.restore-";
// A claimed transaction whose helper neither holds the updater lock nor left a result is
// still given this long to start before it counts as abandoned.
constexpr qint64 AbandonedClaimAgeMs = 2 * 60 * 1000;
// How often a started new version checks again for the result of the install that started it.
constexpr int CompletedRecheckMs = 2000;
// A claim that fails for another reason than "busy" or "gone" (typically a sharing violation
// while security software reads the record) is retried briefly at exit.
constexpr int ClaimRenameAttempts = 5;
constexpr int ClaimRenameRetryDelayMs = 50;
// Held by the one process (or thread) claiming the scheduled update, so the read, rename,
// read-back and claim stamp of two claimants never interleave. Released when the claim ends
// or its process dies.
constexpr auto ClaimLockFileName = "pending-update.claim.lock";
constexpr int ClaimLockAttempts = 40;
constexpr int ClaimLockRetryDelayMs = 25;

using cilogg::update_files::RenameResult;

bool automationOrHeadless()
{
    if ( qEnvironmentVariableIntValue( "CILOGG_AUTOMATION" ) > 0
         || QCoreApplication::arguments().contains( QStringLiteral( "-platform" ) ) ) {
        return true;
    }
    // QGuiApplication removes "-platform <name>" from the arguments it recognizes, so the
    // active platform plugin is the reliable signal (it also covers QT_QPA_PLATFORM).
    const auto* application = QCoreApplication::instance();
    if ( !application || !application->inherits( "QGuiApplication" ) )
        return true;
    return VersionChecker::isHeadlessPlatform(
        application->property( "platformName" ).toString() );
}

#ifdef Q_OS_WIN
constexpr auto PathCaseSensitivity = Qt::CaseInsensitive;
#else
constexpr auto PathCaseSensitivity = Qt::CaseSensitive;
#endif

QString normalizedPath( const QString& path )
{
    return QDir::cleanPath( QFileInfo( QDir::fromNativeSeparators( path ) ).absoluteFilePath() );
}

bool samePath( const QString& left, const QString& right )
{
    if ( left.isEmpty() || right.isEmpty() )
        return false;
    return normalizedPath( left ).compare( normalizedPath( right ), PathCaseSensitivity ) == 0;
}

// Lexical containment, for paths that may no longer exist.
bool pathIsInside( const QString& path, const QString& directory )
{
    if ( path.isEmpty() || directory.isEmpty() )
        return false;
    return normalizedPath( path ).startsWith( normalizedPath( directory ) + QLatin1Char( '/' ),
                                              PathCaseSensitivity );
}

std::filesystem::path nativePath( const QString& path )
{
#ifdef Q_OS_WIN
    return std::filesystem::path( QDir::toNativeSeparators( path ).toStdWString() );
#else
    return std::filesystem::path( QFile::encodeName( path ).toStdString() );
#endif
}

// One native rename that never replaces `to`. Unlike QFile::rename it never falls back to
// copy-and-delete, so it is a usable claim: of two processes renaming the same source, or onto
// the same destination, at most one succeeds.
RenameResult renameWithoutReplacing( const QString& from, const QString& to,
                                     QString* errorMessage )
{
    std::string error;
    const auto result
        = cilogg::update_files::renameNoReplace( nativePath( from ), nativePath( to ), &error );
    if ( result != RenameResult::Renamed && errorMessage )
        *errorMessage = QString::fromStdString( error );
    return result;
}

// Reads a persisted transaction and closes the file before returning, so no other process is
// blocked from replacing or deleting it.
std::optional<PendingUpdate> readPendingFile( const QString& path, QString* errorMessage )
{
    QByteArray bytes;
    {
        QFile file( path );
        if ( !file.exists() ) {
            if ( errorMessage )
                *errorMessage = QStringLiteral( "No persisted update transaction" );
            return std::nullopt;
        }
        if ( !file.open( QIODevice::ReadOnly ) ) {
            if ( errorMessage )
                *errorMessage = QStringLiteral( "Cannot read %1: %2" )
                                    .arg( QDir::toNativeSeparators( path ), file.errorString() );
            return std::nullopt;
        }
        bytes = file.readAll();
    }
    QString error;
    auto pending = PendingUpdate::fromJson( QJsonDocument::fromJson( bytes ).object(), &error );
    if ( !pending.isValid() ) {
        if ( errorMessage )
            *errorMessage = error.isEmpty() ? QStringLiteral( "Invalid update transaction" ) : error;
        return std::nullopt;
    }
    return pending;
}

struct InstallResult {
    int code = 0;
    QString phase;
    // Set after a failed Windows installer.
    QString installerLog;
    QList<InstallBlocker> blockers;
};

// Parses the helper's install-result.txt; true only for a result of transaction `token`.
bool readInstallResult( const QString& directory, const QString& token, InstallResult* result )
{
    namespace protocol = cilogg::update_protocol;
    QFile file( QDir( directory ).filePath( QString::fromLatin1( protocol::InstallResultFileName ) ) );
    if ( !file.open( QIODevice::ReadOnly | QIODevice::Text ) )
        return false;
    const auto installerLogPrefix = QString::fromLatin1( protocol::InstallerLogKey ) + '=';
    const auto blockerPrefix = QString::fromLatin1( protocol::BlockerKey ) + '=';
    QString resultToken;
    bool haveCode = false;
    while ( !file.atEnd() ) {
        // Only the line break: blocker fields are separated by tabs.
        auto line = QString::fromUtf8( file.readLine() );
        while ( line.endsWith( '\n' ) || line.endsWith( '\r' ) )
            line.chop( 1 );
        if ( line.startsWith( QLatin1String( "token=" ) ) )
            resultToken = line.mid( 6 ).trimmed();
        else if ( line.startsWith( QLatin1String( "phase=" ) ) )
            result->phase = line.mid( 6 ).trimmed();
        else if ( line.startsWith( QLatin1String( "code=" ) ) )
            result->code = static_cast<int>( line.mid( 5 ).trimmed().toLongLong( &haveCode ) );
        else if ( line.startsWith( installerLogPrefix ) )
            result->installerLog = line.mid( installerLogPrefix.size() ).trimmed();
        else if ( line.startsWith( blockerPrefix ) ) {
            if ( const auto blocker
                 = VersionChecker::parseInstallBlocker( line.mid( blockerPrefix.size() ) ) )
                result->blockers.append( *blocker );
        }
    }
    return haveCode && resultToken == token;
}

// Replaces `path` with `record` in one step (only for records this process owns).
bool writeRecordFile( const QString& path, const PendingUpdate& record, QString* errorMessage )
{
    QSaveFile file( path );
    if ( !file.open( QIODevice::WriteOnly )
         || file.write( QJsonDocument( record.toJson() ).toJson( QJsonDocument::Indented ) ) < 0
         || !file.commit() ) {
        if ( errorMessage )
            *errorMessage = file.errorString();
        return false;
    }
    return true;
}

// Makes `record` the pending update unless one already exists: an existing record is newer or
// belongs to another installation, and it is never replaced.
RenameResult promoteToPending( const QString& updateRoot, const PendingUpdate& record,
                               QString* errorMessage )
{
    const QDir root( updateRoot );
    const auto staging = root.filePath( QString::fromLatin1( RestoreFilePrefix )
                                        + QUuid::createUuid().toString( QUuid::WithoutBraces )
                                        + QStringLiteral( ".json" ) );
    if ( !writeRecordFile( staging, record, errorMessage ) ) {
        QFile::remove( staging );
        return RenameResult::Failed;
    }
    const auto result = renameWithoutReplacing(
        staging, root.filePath( QString::fromLatin1( PendingFileName ) ), errorMessage );
    if ( result != RenameResult::Renamed )
        QFile::remove( staging );
    return result;
}

// Milliseconds since the transaction at `recordPath` was claimed. Records claimed by an older
// build carry no claim time; their file time stands in.
qint64 claimAgeMs( const PendingUpdate& launched, const QString& recordPath )
{
    const auto claimedAt = launched.launchedAt > 0
                               ? launched.launchedAt
                               : QFileInfo( recordPath ).lastModified().toMSecsSinceEpoch();
    return QDateTime::currentMSecsSinceEpoch() - claimedAt;
}

std::time_t checkIntervalForFrequency( UpdateFrequency frequency )
{
    switch ( frequency ) {
    case UpdateFrequency::OnStart:
        return 0;
    case UpdateFrequency::Daily:
        return 3600 * 24;
    case UpdateFrequency::Weekly:
        return 3600 * 24 * 7;
    case UpdateFrequency::Monthly:
        return 3600 * 24 * 30;
    }
    LOG_WARNING << "Unknown update frequency; falling back to weekly";
    return 3600 * 24 * 7;
}

QByteArray digestBytes( const QString& digest )
{
    const auto parts = digest.split( QLatin1Char( ':' ) );
    if ( parts.size() != 2
         || parts.at( 0 ).compare( QLatin1String( "sha256" ), Qt::CaseInsensitive ) != 0 ) {
        return {};
    }
    const auto bytes = QByteArray::fromHex( parts.at( 1 ).toLatin1() );
    return bytes.size() == 32 ? bytes : QByteArray{};
}

bool trustedUpdateHost( const QString& host )
{
    const auto normalized = host.toLower();
    return normalized == QLatin1String( "api.github.com" )
           || normalized == QLatin1String( "github.com" )
           || normalized == QLatin1String( "objects.githubusercontent.com" )
           || normalized.endsWith( QLatin1String( ".githubusercontent.com" ) );
}

QString normalizedVersion( QString tag )
{
    if ( tag.startsWith( QLatin1String( "continuous-" ) ) )
        tag.remove( 0, 11 );
    if ( tag.startsWith( QLatin1Char( 'v' ), Qt::CaseInsensitive ) )
        tag.remove( 0, 1 );
    return tag;
}

QString currentPlatform()
{
#ifdef Q_OS_WIN
    return QStringLiteral( "windows" );
#elif defined( Q_OS_MACOS )
    return QStringLiteral( "macos" );
#else
    return QStringLiteral( "linux" );
#endif
}

QString currentArchitecture()
{
    const auto arch = QSysInfo::currentCpuArchitecture().toLower();
    if ( arch.contains( QLatin1String( "arm64" ) )
         || arch.contains( QLatin1String( "aarch64" ) ) ) {
        return QStringLiteral( "arm64" );
    }
    if ( arch == QLatin1String( "i386" ) || arch == QLatin1String( "i686" )
         || arch == QLatin1String( "x86" ) ) {
        return QStringLiteral( "x86" );
    }
    return QStringLiteral( "x64" );
}

QMap<QString, QString> osRelease()
{
    QMap<QString, QString> result;
#ifdef Q_OS_LINUX
    QFile file( QStringLiteral( "/etc/os-release" ) );
    if ( !file.open( QIODevice::ReadOnly | QIODevice::Text ) ) {
        LOG_WARNING << "Package selection cannot read /etc/os-release: " << file.errorString();
        return result;
    }
    while ( !file.atEnd() ) {
        const auto line = QString::fromUtf8( file.readLine() ).trimmed();
        const auto separator = line.indexOf( QLatin1Char( '=' ) );
        if ( separator <= 0 )
            continue;
        auto value = line.mid( separator + 1 );
        if ( value.size() >= 2 && value.front() == QLatin1Char( '"' )
             && value.back() == QLatin1Char( '"' ) ) {
            value = value.mid( 1, value.size() - 2 );
        }
        result.insert( line.left( separator ), value );
    }
#endif
    return result;
}

bool safeArchiveTree( const KArchiveDirectory* directory, const QString& prefix,
                      QString* errorMessage )
{
    for ( const auto& name : directory->entries() ) {
        const auto relative = prefix.isEmpty() ? name : prefix + QLatin1Char( '/' ) + name;
        const auto clean = QDir::cleanPath( relative );
        const auto* entry = directory->entry( name );
        if ( !VersionChecker::isSafeArchivePath( relative,
                                                 entry ? entry->symLinkTarget() : QString{} ) ) {
            if ( errorMessage )
                *errorMessage = QStringLiteral( "Unsafe archive entry: %1" ).arg( relative );
            return false;
        }
        if ( entry && entry->isDirectory()
             && !safeArchiveTree( static_cast<const KArchiveDirectory*>( entry ), clean,
                                  errorMessage ) ) {
            return false;
        }
    }
    return true;
}

bool extractPortableArchive( const QString& archivePath, const QString& destination,
                             QString* errorMessage )
{
    KZip archive( archivePath );
    if ( !archive.open( QIODevice::ReadOnly ) ) {
        if ( errorMessage )
            *errorMessage = QStringLiteral( "Cannot open portable update archive" );
        return false;
    }
    const auto* root = archive.directory();
    if ( !root || !safeArchiveTree( root, {}, errorMessage ) ) {
        archive.close();
        return false;
    }
    QDir( destination ).removeRecursively();
    if ( !QDir().mkpath( destination ) ) {
        if ( errorMessage )
            *errorMessage = QStringLiteral( "Cannot create portable staging directory" );
        archive.close();
        return false;
    }
    const bool copied = root->copyTo( destination, true );
    archive.close();
    if ( !copied && errorMessage )
        *errorMessage = QStringLiteral( "Portable archive extraction failed" );
    return copied;
}

ReleaseAsset githubAssetFromJson( const QJsonObject& json )
{
    ReleaseAsset asset;
    asset.fileName = json.value( QStringLiteral( "name" ) ).toString();
    asset.size = json.value( QStringLiteral( "size" ) ).toVariant().toLongLong();
    asset.downloadUrl = QUrl( json.value( QStringLiteral( "browser_download_url" ) ).toString() );
    asset.githubDigest = digestBytes( json.value( QStringLiteral( "digest" ) ).toString() );
    return asset;
}

bool fileMatchesVerifiedAsset( const QString& path, const ReleaseAsset& asset )
{
    QFile file( path );
    if ( !file.open( QIODevice::ReadOnly ) || file.size() != asset.size )
        return false;
    QCryptographicHash hash( QCryptographicHash::Sha256 );
    while ( !file.atEnd() ) {
        const auto block = file.read( 1024 * 1024 );
        if ( block.isEmpty() && file.error() != QFileDevice::NoError )
            return false;
        hash.addData( block );
    }
    const auto digest = hash.result();
    return digest == asset.sha256 && digest == asset.githubDigest;
}
} // namespace

bool VersionChecker::isSafeArchivePath( const QString& relativePath, const QString& symlinkTarget )
{
    const auto clean = QDir::cleanPath( relativePath );
    if ( relativePath.isEmpty() || QDir::isAbsolutePath( relativePath )
         || clean == QLatin1String( ".." ) || clean.startsWith( QLatin1String( "../" ) )
         || relativePath.contains( QLatin1String( "/../" ) )
         || relativePath.contains( QLatin1Char( '\\' ) ) ) {
        return false;
    }
    if ( !symlinkTarget.isEmpty() ) {
        const auto target = QDir::cleanPath( symlinkTarget );
        if ( QDir::isAbsolutePath( target ) || target == QLatin1String( ".." )
             || target.startsWith( QLatin1String( "../" ) ) )
            return false;
    }
    return true;
}

void VersionCheckerConfig::retrieveFromStorage( QSettings& settings )
{
    LOG_DEBUG << "VersionCheckerConfig::retrieveFromStorage";
    nextDeadline_
        = settings.value( QStringLiteral( "VersionChecker/nextDeadline" ), 0 ).toLongLong();
    etag_ = settings.value( QStringLiteral( "VersionChecker/etag" ) ).toByteArray();
    cachedReleases_
        = settings.value( QStringLiteral( "VersionChecker/cachedReleases" ) ).toByteArray();
    LOG_DEBUG << "Loaded updater cache: deadline=" << nextDeadline_
              << ", etag-present=" << !etag_.isEmpty()
              << ", cached-bytes=" << cachedReleases_.size();
}

void VersionCheckerConfig::saveToStorage( QSettings& settings ) const
{
    LOG_DEBUG << "VersionCheckerConfig::saveToStorage";
    settings.setValue( QStringLiteral( "VersionChecker/nextDeadline" ),
                       static_cast<qlonglong>( nextDeadline_ ) );
    settings.setValue( QStringLiteral( "VersionChecker/etag" ), etag_ );
    settings.setValue( QStringLiteral( "VersionChecker/cachedReleases" ), cachedReleases_ );
}

VersionChecker::VersionChecker( QObject* parent )
    : QObject( parent )
    , manager_( new QNetworkAccessManager( this ) )
    , releasesUrl_( QString::fromLatin1( ReleasesUrl ) )
{
    initialize();
}

VersionChecker::VersionChecker( const QUrl& testReleasesUrl, QObject* parent )
    : QObject( parent )
    , manager_( new QNetworkAccessManager( this ) )
    , releasesUrl_( testReleasesUrl )
    , testTransport_( true )
{
    initialize();
}

void VersionChecker::initialize()
{
    qRegisterMetaType<ReleaseInfo>( "ReleaseInfo" );
    qRegisterMetaType<PendingUpdate>( "PendingUpdate" );
    qRegisterMetaType<UpdateState>( "UpdateState" );
    manager_->setRedirectPolicy( QNetworkRequest::NoLessSafeRedirectPolicy );
    backgroundRetryTimer_ = new QTimer( this );
    backgroundRetryTimer_->setSingleShot( true );
    connect( backgroundRetryTimer_, &QTimer::timeout, this, &VersionChecker::retryBackgroundCheck );
    LOG_DEBUG << "Updater controller constructed (passive) with strict TLS and safe redirects";
}

void VersionChecker::activate()
{
    if ( active_ ) {
        LOG_DEBUG << "Updater activation ignored: already active";
        return;
    }
    if ( !testTransport_ && automationOrHeadless() ) {
        LOG_INFO << "Updater activation skipped in automation/headless mode; the persisted "
                    "update transaction is left untouched and no exit-time install is armed";
        return;
    }
    active_ = true;
    recoverInterruptedReconciliation();
    reconcileLaunchedUpdate();
    reconcileScheduledUpdate();
    removeExpiredDownloads();
    connect( QCoreApplication::instance(), &QCoreApplication::aboutToQuit, this,
             &VersionChecker::launchPendingUpdate, Qt::UniqueConnection );
    LOG_INFO << "Updater activated for installation "
             << installationPath( InstallKind::WindowsSetup ) << "; state="
             << updateStateName( state_ );
}

void VersionChecker::setUpdateRootForTesting( const QString& updateRoot )
{
    if ( !testTransport_ ) {
        LOG_WARNING << "Ignoring a test update root on a production updater";
        return;
    }
    testUpdateRoot_ = updateRoot;
}

void VersionChecker::setBackgroundRetryDelaysForTesting( const QList<int>& delaysMs )
{
    if ( !testTransport_ ) {
        LOG_WARNING << "Ignoring test retry delays on a production updater";
        return;
    }
    backgroundRetryDelaysMs_ = delaysMs;
}

void VersionChecker::setCurrentVersionForTesting( const QString& version )
{
    if ( !testTransport_ ) {
        LOG_WARNING << "Ignoring a test version on a production updater";
        return;
    }
    testCurrentVersion_ = version;
}

QString VersionChecker::currentVersion() const
{
    return testCurrentVersion_.isEmpty() ? QString( kloggVersion() ) : testCurrentVersion_;
}

void VersionChecker::removeExpiredDownloads()
{
    // Every persisted record keeps its files, whichever installation owns it and whether or
    // not its install may still be running: only unreferenced directories expire.
    QStringList referenced;
    const auto keepFilesOf = [ &referenced ]( const PendingUpdate& record ) {
        referenced << record.packagePath << record.stagedPath;
    };
    if ( pendingUpdate_.isValid() )
        keepFilesOf( pendingUpdate_ );
    const QStringList recordPaths{ pendingFilePath(), launchedFilePath(), reconcilingFilePath() };
    for ( const auto& recordPath : recordPaths ) {
        if ( const auto record = readPendingFile( recordPath, nullptr ) )
            keepFilesOf( *record );
    }
    const QDir cacheRoot( updateRoot() );
    for ( const auto& entry : cacheRoot.entryInfoList( QDir::Dirs | QDir::NoDotAndDotDot ) ) {
        const auto directory = entry.absoluteFilePath();
        const bool inUse
            = std::any_of( referenced.cbegin(), referenced.cend(),
                           [ &directory ]( const QString& file ) {
                               return pathIsInside( file, directory );
                           } );
        const bool expired = entry.lastModified().daysTo( QDateTime::currentDateTimeUtc() ) > 30;
        if ( expired && !inUse ) {
            const bool removed = QDir( directory ).removeRecursively();
            LOG_INFO << "Updater cache cleanup decision: directory=" << entry.fileName()
                     << ", expired=true, referenced=false, removed=" << removed;
        }
        else {
            LOG_DEBUG << "Updater cache cleanup decision: directory=" << entry.fileName()
                      << ", expired=" << expired << ", referenced=" << inUse
                      << ", removed=false";
        }
    }
}

VersionChecker::~VersionChecker()
{
    if ( activeReply_ ) {
        LOG_INFO << "Updater controller is shutting down; aborting active network request";
        disconnect( activeReply_, nullptr, this, nullptr );
        activeReply_->abort();
    }
}

void VersionChecker::setState( UpdateState state, const QString& decision )
{
    if ( state_ == state ) {
        LOG_DEBUG << "Updater remains in state " << updateStateName( state ) << ": " << decision;
        return;
    }
    LOG_INFO << "Updater state transition " << updateStateName( state_ ) << " -> "
             << updateStateName( state ) << ": " << decision;
    state_ = state;
    Q_EMIT stateChanged( state_ );
}

void VersionChecker::startCheck()
{
    const auto& config = Configuration::get();
    if ( !config.versionCheckingEnabled() ) {
        LOG_INFO << "Scheduled update check skipped because version checking is disabled";
        return;
    }
    if ( automationOrHeadless() ) {
        LOG_INFO << "Scheduled update check skipped in automation/headless mode";
        return;
    }
    const auto& deadline = VersionCheckerConfig::getSynced();
    const bool onStart = config.updateFrequency() == UpdateFrequency::OnStart;
    if ( !onStart && deadline.nextDeadline() >= std::time( nullptr ) ) {
        LOG_DEBUG << "Scheduled update check skipped; deadline is still "
                  << std::difftime( deadline.nextDeadline(), std::time( nullptr ) )
                  << " seconds away";
        return;
    }
    startBackgroundCheck( config.updateChannel() );
}

void VersionChecker::startBackgroundCheck( UpdateChannel channel )
{
    backgroundRetries_ = 0;
    requestReleases( channel, false );
}

void VersionChecker::retryBackgroundCheck()
{
    if ( !backgroundCheck_ || activeReply_ ) {
        LOG_DEBUG << "Background update retry dropped: a user operation took over";
        return;
    }
    LOG_INFO << "Retrying background update check; retry=" << backgroundRetries_;
    requestReleases( requestedChannel_, false );
}

void VersionChecker::forceCheck()
{
    forceCheck( Configuration::get().updateChannel() );
}

void VersionChecker::forceCheck( UpdateChannel channel )
{
    LOG_INFO << "Manual update check requested for channel "
             << ( channel == UpdateChannel::Ci ? "CI" : "Stable" );
    requestReleases( channel, true );
}

void VersionChecker::setGitHubAccount( cilogg::github::GitHubAccount* account )
{
    account_ = account;
}

bool VersionChecker::isLocalTestHost( const QUrl& url ) const
{
    return testTransport_
           && ( url.host() == QLatin1String( "127.0.0.1" )
                || url.host() == QLatin1String( "localhost" ) );
}

void VersionChecker::requestReleases( UpdateChannel channel, bool forced )
{
    if ( activeReply_ || waitingForAccount_ ) {
        LOG_WARNING << "Update check ignored because another updater request is active";
        if ( forced )
            Q_EMIT checkFinished( false, tr( "An update check is already running." ) );
        return;
    }
    if ( forced )
        backgroundRetryTimer_->stop();
    requestedChannel_ = channel;
    forced_ = forced;
    backgroundCheck_ = !forced;
    setState( UpdateState::Checking, forced ? QStringLiteral( "manual check" )
                                            : QStringLiteral( "scheduled deadline reached" ) );
    lastFailureRateLimited_ = false;
    if ( account_ && !account_->isLoaded() ) {
        // The stored sign-in is still being read (startup): the check waits for it, so it is not
        // sent anonymously and counted against the shared 60 per hour.
        // A credential store that never answers must not block every later check: after
        // AccountLoadWaitMs the check goes on with whatever the account has (nothing yet).
        waitingForAccount_ = true;
        auto started = std::make_shared<bool>( false );
        const auto go = [ this, started ] {
            if ( std::exchange( *started, true ) || !waitingForAccount_ ) {
                return;
            }
            waitingForAccount_ = false;
            startReleasesRequest( true );
        };
        account_->whenLoaded( this, go );
        QTimer::singleShot( AccountLoadWaitMs, this, go );
        return;
    }
    startReleasesRequest( true );
}

void VersionChecker::startReleasesRequest( bool withSignIn )
{
    const auto authorization
        = withSignIn && account_ ? account_->authorization() : QByteArray{};
    startRequest( releasesUrl_, RequestPurpose::Releases, VersionCheckerConfig::getSynced().etag(),
                  authorization );
}

void VersionChecker::startRequest( const QUrl& url, RequestPurpose purpose, const QByteArray& etag,
                                   const QByteArray& authorization )
{
    const bool trusted
        = url.scheme() == QLatin1String( "https" ) && trustedUpdateHost( url.host() );
    const bool localTest = isLocalTestHost( url );
    if ( !trusted && !localTest ) {
        fail( tr( "The updater refused an untrusted update URL." ) );
        return;
    }
    QNetworkRequest request( url );
    request.setRawHeader( "Accept", "application/vnd.github+json" );
    request.setRawHeader( "X-GitHub-Api-Version", "2022-11-28" );
    request.setRawHeader( "User-Agent", QByteArray( "CILogg/" ) + kloggVersion().toUtf8() );
    request.setAttribute( QNetworkRequest::RedirectPolicyAttribute,
                          QNetworkRequest::NoLessSafeRedirectPolicy );
#if QT_VERSION >= QT_VERSION_CHECK( 6, 0, 0 )
    request.setTransferTimeout( 60000 );
#endif
    if ( !etag.isEmpty() )
        request.setRawHeader( "If-None-Match", etag );
    // The GitHub sign-in goes only to api.github.com (or the local test server), and never across
    // a redirect that leaves it: Qt would copy the header to the next address.
    const bool apiHost = url.host().compare( QLatin1String( "api.github.com" ), Qt::CaseInsensitive ) == 0
                         && url.scheme() == QLatin1String( "https" );
    requestAuthorization_.clear();
    if ( !authorization.isEmpty() && purpose == RequestPurpose::Releases
         && ( apiHost || localTest ) ) {
        requestAuthorization_ = authorization;
        request.setRawHeader( "Authorization", authorization );
        request.setAttribute( QNetworkRequest::RedirectPolicyAttribute,
                              QNetworkRequest::UserVerifiedRedirectPolicy );
    }
    requestPurpose_ = purpose;
    activeReply_ = manager_->get( request );
    connect( activeReply_, &QNetworkReply::finished, this, &VersionChecker::handleReplyFinished );
    if ( !requestAuthorization_.isEmpty() ) {
        auto* reply = activeReply_;
        connect( reply, &QNetworkReply::redirected, this, [ this, reply, origin = url ]( const QUrl& next ) {
            const auto target = origin.resolved( next );
            if ( target.scheme() == origin.scheme()
                 && target.host().compare( origin.host(), Qt::CaseInsensitive ) == 0
                 && target.port() == origin.port() ) {
                Q_EMIT reply->redirectAllowed();
                return;
            }
            LOG_WARNING << "Updater refused a signed-in redirect to another host: " << target.host();
            reply->abort();
        } );
    }
    if ( purpose == RequestPurpose::Package ) {
        connect( activeReply_, &QNetworkReply::downloadProgress, this,
                 &VersionChecker::downloadProgress );
        connect( activeReply_, &QIODevice::readyRead, this, [ this ] {
            if ( !activeReply_ || !downloadFile_ )
                return;
            const auto data = activeReply_->readAll();
            packageHash_.addData( data );
            if ( downloadFile_->write( data ) != data.size() ) {
                LOG_ERROR << "Package write failed; aborting download";
                activeReply_->abort();
            }
        } );
    }
    LOG_INFO << "Updater HTTP request started; purpose=" << static_cast<int>( purpose )
             << ", host=" << url.host() << ", path=" << url.path()
             << ", etag-present=" << !etag.isEmpty()
             << ", github-sign-in=" << !requestAuthorization_.isEmpty();
}

void VersionChecker::handleReplyFinished()
{
    auto* reply = qobject_cast<QNetworkReply*>( sender() );
    if ( !reply || reply != activeReply_ ) {
        LOG_WARNING << "Ignoring stale updater network completion";
        return;
    }
    const auto purpose = requestPurpose_;
    activeReply_ = nullptr;
    const auto status = reply->attribute( QNetworkRequest::HttpStatusCodeAttribute ).toInt();
    const auto finalUrl = reply->url();
    LOG_INFO << "Updater HTTP completed; purpose=" << static_cast<int>( purpose )
             << ", status=" << status << ", error=" << reply->error()
             << ", redirect-target-host=" << finalUrl.host();
    const bool trustedFinal
        = finalUrl.scheme() == QLatin1String( "https" ) && trustedUpdateHost( finalUrl.host() );
    const bool localTestFinal = isLocalTestHost( finalUrl );
    if ( !trustedFinal && !localTestFinal ) {
        reply->deleteLater();
        fail( tr( "The updater refused an unsafe redirect." ) );
        return;
    }
    const auto authorizationUsed = std::exchange( requestAuthorization_, {} );
    if ( purpose == RequestPurpose::Releases && account_ ) {
        account_->noteRateLimit( *reply, !authorizationUsed.isEmpty() );
    }
    if ( purpose == RequestPurpose::Releases && status == 401 && !authorizationUsed.isEmpty() ) {
        // "GitHub sign-in expired": the account says so; the check goes on without it.
        LOG_WARNING << "GitHub refused the sign-in for the release list; retrying without it";
        if ( account_ ) {
            account_->reportUnauthorized( authorizationUsed );
        }
        reply->deleteLater();
        startReleasesRequest( false );
        return;
    }
    if ( purpose == RequestPurpose::Package ) {
        handlePackageReply( *reply );
        reply->deleteLater();
        return;
    }
    QByteArray data;
    if ( status == 304 && purpose == RequestPurpose::Releases ) {
        data = VersionCheckerConfig::getSynced().cachedReleases();
        LOG_INFO << "GitHub returned 304; using cached release-list bytes=" << data.size();
    }
    else if ( reply->error() == QNetworkReply::NoError && status >= 200 && status < 300 ) {
        data = reply->readAll();
    }
    else {
        const bool rateLimited = status == 403 || status == 429;
        lastFailureRateLimited_ = rateLimited;
        // No HTTP status means the server was not reached (DNS, proxy, VPN, TLS, timeout).
        const bool transient = !rateLimited && ( status == 0 || status == 408 || status >= 500 );
        const auto message
            = rateLimited
                  ? tr( "GitHub rate-limited the update check. Please try again later." )
                  : tr( "Update request failed (%1): %2" )
                        .arg( status )
                        .arg( reply->errorString() );
        reply->deleteLater();
        fail( message, transient );
        return;
    }
    if ( purpose == RequestPurpose::Releases )
        handleReleasesReply( *reply, data );
    else
        handleManifestReply( *reply, data );
    reply->deleteLater();
}

bool VersionChecker::isVersionNewer( const QString& currentVersion,
                                     const QString& candidateVersion )
{
    const auto current = QVersionNumber::fromString( normalizedVersion( currentVersion ) );
    const auto candidate = QVersionNumber::fromString( normalizedVersion( candidateVersion ) );
    return !current.isNull() && !candidate.isNull()
           && QVersionNumber::compare( candidate, current ) > 0;
}

std::optional<ReleaseInfo> VersionChecker::selectRelease( const QByteArray& releasesJson,
                                                          UpdateChannel channel,
                                                          QString* errorMessage )
{
    QJsonParseError parseError;
    const auto document = QJsonDocument::fromJson( releasesJson, &parseError );
    if ( parseError.error != QJsonParseError::NoError || !document.isArray() ) {
        if ( errorMessage )
            *errorMessage = QStringLiteral( "Malformed GitHub releases JSON: %1" )
                                .arg( parseError.errorString() );
        return std::nullopt;
    }
    std::optional<ReleaseInfo> selected;
    QDateTime selectedPublished;
    for ( const auto& value : document.array() ) {
        const auto object = value.toObject();
        const auto tag = object.value( QStringLiteral( "tag_name" ) ).toString();
        const bool draft = object.value( QStringLiteral( "draft" ) ).toBool();
        const bool prerelease = object.value( QStringLiteral( "prerelease" ) ).toBool();
        const bool continuous = tag.startsWith( QLatin1String( "continuous-" ) );
        const bool accepted
            = !draft
              && ( channel == UpdateChannel::Ci ? continuous : ( !continuous && !prerelease ) );
        LOG_DEBUG << "Release filter decision: tag=" << tag << ", draft=" << draft
                  << ", prerelease=" << prerelease << ", continuous=" << continuous
                  << ", accepted=" << accepted;
        if ( !accepted )
            continue;
        const auto published = QDateTime::fromString(
            object.value( QStringLiteral( "published_at" ) ).toString(), Qt::ISODate );
        if ( selected && published <= selectedPublished )
            continue;
        ReleaseInfo info;
        info.tag = tag;
        info.version = normalizedVersion( tag );
        info.name = object.value( QStringLiteral( "name" ) ).toString();
        info.body = object.value( QStringLiteral( "body" ) ).toString();
        info.pageUrl = QUrl( object.value( QStringLiteral( "html_url" ) ).toString() );
        info.prerelease = prerelease;
        selected = info;
        selectedPublished = published;
    }
    if ( !selected && errorMessage )
        *errorMessage = QStringLiteral( "No release matches the selected channel" );
    return selected;
}

void VersionChecker::handleReleasesReply( QNetworkReply& reply, const QByteArray& data )
{
    if ( data.isEmpty() ) {
        fail( tr( "GitHub returned no release data." ) );
        return;
    }
    if ( reply.attribute( QNetworkRequest::HttpStatusCodeAttribute ).toInt() != 304 ) {
        auto& config = VersionCheckerConfig::get();
        config.setCachedReleases( data );
        config.setEtag( reply.rawHeader( "ETag" ) );
        config.save();
        LOG_INFO << "Stored release-list cache; bytes=" << data.size()
                 << ", etag-present=" << !config.etag().isEmpty();
    }
    QString error;
    const auto release = selectRelease( data, requestedChannel_, &error );
    if ( !release ) {
        fail( error );
        return;
    }
    if ( !isVersionNewer( kloggVersion(), release->version ) ) {
        LOG_INFO << "Update decision: current=" << kloggVersion()
                 << ", candidate=" << release->version << ", result=up-to-date";
        setState( UpdateState::Idle, QStringLiteral( "no newer release" ) );
        if ( forced_ )
            Q_EMIT checkFinished( false, tr( "CILogg is up to date." ) );
        finishScheduledCheck();
        return;
    }
    const auto document = QJsonDocument::fromJson( data );
    githubAssets_.clear();
    ReleaseAsset manifestAsset;
    for ( const auto& value : document.array() ) {
        const auto object = value.toObject();
        if ( object.value( QStringLiteral( "tag_name" ) ).toString() != release->tag )
            continue;
        for ( const auto& assetValue : object.value( QStringLiteral( "assets" ) ).toArray() ) {
            const auto asset = githubAssetFromJson( assetValue.toObject() );
            githubAssets_.append( asset );
            if ( asset.fileName == QLatin1String( ManifestName ) )
                manifestAsset = asset;
        }
        break;
    }
    resolvingRelease_ = *release;
    if ( manifestAsset.fileName.isEmpty() ) {
        resolvingRelease_.automaticUpdateBlockReason
            = tr( "This release has no CILogg update manifest; automatic download is disabled." );
        LOG_WARNING << "Package selection blocked: manifest asset is missing";
        setState( UpdateState::Available, QStringLiteral( "notification-only release" ) );
        Q_EMIT releaseFound( resolvingRelease_ );
        Q_EMIT newVersionFound(
            resolvingRelease_.version, resolvingRelease_.pageUrl.toString(), {},
            resolvingRelease_.body.split( QLatin1Char( '\n' ), Qt::SkipEmptyParts ) );
        if ( forced_ )
            Q_EMIT checkFinished( true, tr( "A new version is available." ) );
        finishScheduledCheck();
        return;
    }
    if ( manifestAsset.githubDigest.size() != 32 ) {
        resolvingRelease_.automaticUpdateBlockReason
            = tr( "GitHub did not provide a SHA-256 digest for the update manifest." );
        LOG_WARNING << "Package selection blocked: manifest GitHub digest is missing";
        setState( UpdateState::Available, QStringLiteral( "unverified manifest" ) );
        Q_EMIT releaseFound( resolvingRelease_ );
        if ( forced_ )
            Q_EMIT checkFinished(
                true, tr( "A new version is available, but cannot be installed automatically." ) );
        finishScheduledCheck();
        return;
    }
    setState( UpdateState::ResolvingPackage, QStringLiteral( "downloading verified manifest" ) );
    requestManifest( resolvingRelease_, manifestAsset );
}

void VersionChecker::requestManifest( const ReleaseInfo& release,
                                      const ReleaseAsset& manifestAsset )
{
    Q_UNUSED( release );
    resolvingRelease_.asset = manifestAsset;
    startRequest( manifestAsset.downloadUrl, RequestPurpose::Manifest );
}

QList<ReleaseAsset> VersionChecker::parseManifest( const QByteArray& manifestJson,
                                                   QString* errorMessage )
{
    QJsonParseError parseError;
    const auto document = QJsonDocument::fromJson( manifestJson, &parseError );
    if ( parseError.error != QJsonParseError::NoError || !document.isObject()
         || document.object().value( QStringLiteral( "schema" ) ).toInt() != 1 ) {
        if ( errorMessage )
            *errorMessage
                = QStringLiteral( "Invalid updater manifest: %1" ).arg( parseError.errorString() );
        return {};
    }
    QList<ReleaseAsset> assets;
    for ( const auto& value : document.object().value( QStringLiteral( "assets" ) ).toArray() ) {
        const auto object = value.toObject();
        ReleaseAsset asset;
        asset.platform = object.value( QStringLiteral( "platform" ) ).toString();
        asset.architecture = object.value( QStringLiteral( "architecture" ) ).toString();
        asset.installKind
            = installKindFromName( object.value( QStringLiteral( "kind" ) ).toString() );
        asset.variant = object.value( QStringLiteral( "variant" ) ).toString();
        asset.fileName = object.value( QStringLiteral( "filename" ) ).toString();
        asset.size = object.value( QStringLiteral( "size" ) ).toVariant().toLongLong();
        auto hashText = object.value( QStringLiteral( "sha256" ) ).toString();
        if ( hashText.startsWith( QLatin1String( "sha256:" ) ) )
            hashText.remove( 0, 7 );
        asset.sha256 = QByteArray::fromHex( hashText.toLatin1() );
        if ( asset.fileName.isEmpty() || asset.size < 0 || asset.sha256.size() != 32
             || asset.installKind == InstallKind::None ) {
            LOG_WARNING << "Manifest entry rejected as incomplete: filename=" << asset.fileName;
            continue;
        }
        assets.append( asset );
    }
    if ( assets.isEmpty() && errorMessage )
        *errorMessage = QStringLiteral( "Manifest has no valid installable assets" );
    return assets;
}

InstallKind VersionChecker::classifyLinuxInstallKind( const QString& distroId,
                                                      const QString& distroLike, bool appImage )
{
    if ( appImage ) {
        LOG_DEBUG << "Linux install model decision: APPIMAGE environment is present";
        return InstallKind::AppImage;
    }

    const auto normalizedId = distroId.trimmed().toLower();
    const auto likeTokens
        = distroLike.simplified().toLower().split( QLatin1Char( ' ' ), Qt::SkipEmptyParts );
    const auto matchesFamily = [ &normalizedId, &likeTokens ]( const QStringList& family ) {
        if ( family.contains( normalizedId ) )
            return true;
        return std::any_of(
            likeTokens.cbegin(), likeTokens.cend(),
            [ &family ]( const QString& token ) { return family.contains( token ); } );
    };

    const QStringList debianFamily{ QStringLiteral( "debian" ), QStringLiteral( "ubuntu" ) };
    if ( matchesFamily( debianFamily ) ) {
        LOG_DEBUG << "Linux install model decision: Debian family matched; id=" << normalizedId
                  << ", id-like=" << distroLike;
        return InstallKind::Deb;
    }

    // These distributions use dnf for RPM installation. Other RPM distributions such as
    // openSUSE are intentionally unsupported until their native package manager is implemented.
    const QStringList dnfFamily{ QStringLiteral( "fedora" ),    QStringLiteral( "rhel" ),
                                 QStringLiteral( "centos" ),    QStringLiteral( "rocky" ),
                                 QStringLiteral( "almalinux" ), QStringLiteral( "ol" ) };
    if ( matchesFamily( dnfFamily ) ) {
        LOG_DEBUG << "Linux install model decision: dnf/RPM family matched; id=" << normalizedId
                  << ", id-like=" << distroLike;
        return InstallKind::Rpm;
    }

    LOG_WARNING << "Linux install model decision: unsupported distribution; id=" << normalizedId
                << ", id-like=" << distroLike;
    return InstallKind::None;
}

std::optional<ReleaseAsset> VersionChecker::selectAsset( const QList<ReleaseAsset>& manifestAssets,
                                                         const QList<ReleaseAsset>& githubAssets,
                                                         QString* errorMessage )
{
    const auto platform = currentPlatform();
    const auto architecture = currentArchitecture();
    const auto releaseData = osRelease();
    const auto distroId = releaseData.value( QStringLiteral( "ID" ) ).toLower();
    const auto distroLike = releaseData.value( QStringLiteral( "ID_LIKE" ) ).toLower();
    const auto distroVariant = releaseData.value( QStringLiteral( "VERSION_CODENAME" ) ).toLower();
    const auto distroVersion = releaseData.value( QStringLiteral( "VERSION_ID" ) ).toLower();
    const auto distroVersionVariant = distroId + distroVersion;
    const bool appImage = !qEnvironmentVariable( "APPIMAGE" ).isEmpty();
#if defined( Q_OS_WIN ) || defined( Q_OS_MACOS )
    Q_UNUSED( distroId );
    Q_UNUSED( distroLike );
    Q_UNUSED( distroVariant );
    Q_UNUSED( distroVersion );
    Q_UNUSED( distroVersionVariant );
    Q_UNUSED( appImage );
#endif
    InstallKind requiredKind = InstallKind::None;
#ifdef Q_OS_WIN
    const bool portable = QFileInfo( QCoreApplication::applicationFilePath() )
                              .completeBaseName()
                              .contains( QLatin1String( "portable" ), Qt::CaseInsensitive );
    requiredKind = portable ? InstallKind::WindowsPortable : InstallKind::WindowsSetup;
#elif defined( Q_OS_MACOS )
    requiredKind = InstallKind::MacBundle;
#else
    requiredKind = classifyLinuxInstallKind( distroId, distroLike, appImage );
    if ( requiredKind == InstallKind::None ) {
        const auto visibleDistro = distroId.isEmpty() ? QStringLiteral( "unknown" ) : distroId;
        const auto reason
            = tr( "Automatic package installation is unsupported on Linux distribution '%1'." )
                  .arg( visibleDistro );
        LOG_WARNING << "Package selection stopped: unsupported Linux distribution; id=" << distroId
                    << ", id-like=" << distroLike << ", appimage=" << appImage;
        if ( errorMessage )
            *errorMessage = reason;
        return std::nullopt;
    }
#endif
    LOG_INFO << "Package selection install model=" << installKindName( requiredKind )
             << ", platform=" << platform << ", architecture=" << architecture;
    for ( auto manifestAsset : manifestAssets ) {
        const bool kindAccepted = manifestAsset.installKind == requiredKind;
        const bool variantAccepted
            = manifestAsset.variant.isEmpty() || manifestAsset.installKind == InstallKind::AppImage
              || manifestAsset.installKind == InstallKind::WindowsSetup
              || manifestAsset.installKind == InstallKind::WindowsPortable
              || manifestAsset.installKind == InstallKind::MacBundle
              || manifestAsset.variant.compare( distroVariant, Qt::CaseInsensitive ) == 0
              || manifestAsset.variant.compare( distroId, Qt::CaseInsensitive ) == 0
              || manifestAsset.variant.compare( distroVersionVariant, Qt::CaseInsensitive ) == 0;
        const bool candidate = manifestAsset.platform == platform
                               && manifestAsset.architecture == architecture && kindAccepted
                               && variantAccepted;
        LOG_DEBUG << "Package selection decision: file=" << manifestAsset.fileName
                  << ", platform-match=" << ( manifestAsset.platform == platform )
                  << ", arch-match=" << ( manifestAsset.architecture == architecture )
                  << ", kind-match=" << kindAccepted << ", variant-match=" << variantAccepted;
        if ( !candidate )
            continue;
        const auto github = std::find_if( githubAssets.cbegin(), githubAssets.cend(),
                                          [ &manifestAsset ]( const auto& asset ) {
                                              return asset.fileName == manifestAsset.fileName;
                                          } );
        if ( github == githubAssets.cend() )
            continue;
        manifestAsset.downloadUrl = github->downloadUrl;
        manifestAsset.githubDigest = github->githubDigest;
        if ( github->size != manifestAsset.size || github->githubDigest != manifestAsset.sha256 ) {
            LOG_WARNING
                << "Package candidate rejected: GitHub size/digest disagrees with manifest for "
                << manifestAsset.fileName;
            continue;
        }
        return manifestAsset;
    }
    if ( errorMessage )
        *errorMessage = QStringLiteral( "No verified package matches this installation" );
    return std::nullopt;
}

void VersionChecker::handleManifestReply( QNetworkReply& reply, const QByteArray& data )
{
    const auto actual = QCryptographicHash::hash( data, QCryptographicHash::Sha256 );
    if ( actual != resolvingRelease_.asset.githubDigest ) {
        resolvingRelease_.automaticUpdateBlockReason
            = tr( "The update manifest digest did not match GitHub." );
        LOG_ERROR << "Manifest verification failed: GitHub digest mismatch";
        setState( UpdateState::Available, QStringLiteral( "manifest digest mismatch" ) );
        Q_EMIT releaseFound( resolvingRelease_ );
        if ( forced_ )
            Q_EMIT checkFinished( true, resolvingRelease_.automaticUpdateBlockReason );
        finishScheduledCheck();
        return;
    }
    LOG_INFO << "Manifest verification succeeded; bytes=" << data.size();
    QString error;
    const auto assets = parseManifest( data, &error );
    const auto selected = selectAsset( assets, githubAssets_, &error );
    if ( selected ) {
        resolvingRelease_.asset = *selected;
        LOG_INFO << "Selected verified update package " << selected->fileName
                 << ", kind=" << installKindName( selected->installKind )
                 << ", bytes=" << selected->size;
    }
    else {
        resolvingRelease_.asset = {};
        resolvingRelease_.automaticUpdateBlockReason = error;
        LOG_WARNING << "Automatic update unavailable: " << error;
    }
    Q_UNUSED( reply );
    setState( UpdateState::Available, QStringLiteral( "release metadata resolved" ) );
    Q_EMIT releaseFound( resolvingRelease_ );
    Q_EMIT newVersionFound(
        resolvingRelease_.version, resolvingRelease_.pageUrl.toString(),
        resolvingRelease_.asset.downloadUrl.toString(),
        resolvingRelease_.body.split( QLatin1Char( '\n' ), Qt::SkipEmptyParts ) );
    if ( forced_ )
        Q_EMIT checkFinished( true, tr( "A new version is available." ) );
    finishScheduledCheck();
}

QString VersionChecker::updateRoot() const
{
    if ( !testUpdateRoot_.isEmpty() )
        return testUpdateRoot_;
    return QDir( QStandardPaths::writableLocation( QStandardPaths::AppLocalDataLocation ) )
        .filePath( QStringLiteral( "updates" ) );
}

QString VersionChecker::pendingFilePath() const
{
    return QDir( updateRoot() ).filePath( QString::fromLatin1( PendingFileName ) );
}

QString VersionChecker::launchedFilePath() const
{
    return QDir( updateRoot() ).filePath( QString::fromLatin1( LaunchedFileName ) );
}

QString VersionChecker::reconcilingFilePath() const
{
    return QDir( updateRoot() ).filePath( QString::fromLatin1( ReconcilingFileName ) );
}

QString VersionChecker::updaterLockPath() const
{
    return QDir( updateRoot() )
        .filePath( QString::fromLatin1( cilogg::update_protocol::UpdaterLockFileName ) );
}

bool VersionChecker::isUpdaterRunning() const
{
    return cilogg::update_files::isLockHeld( nativePath( updaterLockPath() ) );
}

bool VersionChecker::isHeadlessPlatform( const QString& platformName )
{
    return platformName.compare( QLatin1String( "offscreen" ), Qt::CaseInsensitive ) == 0
           || platformName.compare( QLatin1String( "minimal" ), Qt::CaseInsensitive ) == 0
           || platformName.compare( QLatin1String( "minimalegl" ), Qt::CaseInsensitive ) == 0;
}

bool VersionChecker::mayReplacePendingUpdate( const PendingUpdate& existing,
                                              const QString& installationPath )
{
    if ( !existing.isValid() || samePath( existing.currentPath, installationPath ) )
        return true;
    // A record of an installation that no longer exists (a removed development build, say)
    // would otherwise block every other installation forever.
    return !QFileInfo::exists( existing.currentPath );
}

bool VersionChecker::validateLaunchPaths( const PendingUpdate& pending, const QString& updateRoot,
                                          QString* errorMessage )
{
    namespace files = cilogg::update_files;
    const auto root = nativePath( updateRoot );
    const auto refuse = [ errorMessage ]( const QString& reason ) {
        if ( errorMessage )
            *errorMessage = reason;
        return false;
    };
    if ( !files::isInsideDirectory( nativePath( pending.packagePath ), root ) )
        return refuse( QStringLiteral( "the update package %1 is missing or outside the update "
                                       "directory" )
                           .arg( QDir::toNativeSeparators( pending.packagePath ) ) );
    if ( !files::isInsideDirectory( nativePath( pending.stagedPath ), root ) )
        return refuse( QStringLiteral( "the staged update %1 is missing or outside the update "
                                       "directory" )
                           .arg( QDir::toNativeSeparators( pending.stagedPath ) ) );
    const auto kind = pending.release.asset.installKind;
    const bool systemInstall
        = kind == InstallKind::WindowsSetup || kind == InstallKind::Deb || kind == InstallKind::Rpm;
    std::error_code error;
    if ( systemInstall
         && !std::filesystem::equivalent( nativePath( pending.stagedPath ),
                                          nativePath( pending.packagePath ), error ) ) {
        return refuse( QStringLiteral( "a system installer must run the verified package %1, "
                                       "not %2" )
                           .arg( QDir::toNativeSeparators( pending.packagePath ),
                                 QDir::toNativeSeparators( pending.stagedPath ) ) );
    }
    return true;
}

QString VersionChecker::installationPath( InstallKind kind )
{
    switch ( kind ) {
    case InstallKind::WindowsPortable:
        return QCoreApplication::applicationDirPath();
    case InstallKind::MacBundle: {
        // <bundle>.app/Contents/MacOS/<executable>
        auto path = QDir( QCoreApplication::applicationDirPath() ).absolutePath();
        for ( auto i = 0; i < 2; ++i )
            path = QFileInfo( path ).absolutePath();
        return path;
    }
    case InstallKind::AppImage:
        return qEnvironmentVariable( "APPIMAGE", QCoreApplication::applicationFilePath() );
    case InstallKind::WindowsSetup:
    case InstallKind::Deb:
    case InstallKind::Rpm:
    case InstallKind::None:
        break;
    }
    return QCoreApplication::applicationFilePath();
}

VersionChecker::PendingDisposition
VersionChecker::classifyPendingUpdate( const PendingUpdate& pending, const QString& currentVersion,
                                       const QString& installationPath )
{
    if ( !pending.isValid() )
        return PendingDisposition::Invalid;
    // Checked before the version: a development build or a second installation that shares
    // the update directory must never consume or delete another installation's transaction.
    if ( !samePath( pending.currentPath, installationPath ) )
        return PendingDisposition::ForeignInstallation;
    if ( !isVersionNewer( currentVersion, pending.release.version ) )
        return PendingDisposition::Completed;
    return PendingDisposition::Applicable;
}

bool VersionChecker::claimScheduledUpdate( const QString& updateRoot, const QString& token,
                                           QString* errorMessage )
{
    const QDir root( updateRoot );
    const auto pendingPath = root.filePath( QString::fromLatin1( PendingFileName ) );
    const auto launchedPath = root.filePath( QString::fromLatin1( LaunchedFileName ) );
    // One claimant at a time. Concurrent claimants otherwise interleave their reads of the
    // record with the winner's rename and read-back (sharing violations on Windows), and a
    // claim handed back by one of them can be claimed again.
    cilogg::update_files::ExclusiveFileLock claimLock;
    const auto claimLockPath
        = nativePath( root.filePath( QString::fromLatin1( ClaimLockFileName ) ) );
    std::string lockError;
    for ( int attempt = 1; attempt <= ClaimLockAttempts; ++attempt ) {
        if ( claimLock.acquire( claimLockPath, QCoreApplication::applicationPid(), &lockError ) )
            break;
        std::this_thread::sleep_for( std::chrono::milliseconds( ClaimLockRetryDelayMs ) );
    }
    if ( !claimLock.isAcquired() ) {
        if ( errorMessage )
            *errorMessage = QStringLiteral( "Another CILogg process is claiming the scheduled "
                                            "update: %1" )
                                .arg( QString::fromStdString( lockError ) );
        return false;
    }
    QString error;
    const auto scheduled = readPendingFile( pendingPath, &error );
    if ( !scheduled || scheduled->transactionToken != token ) {
        if ( errorMessage )
            *errorMessage = scheduled ? QStringLiteral( "The scheduled update was replaced" )
                                      : QStringLiteral( "The scheduled update is gone: %1" )
                                            .arg( error );
        return false;
    }
    // The rename is the claim: it fails for every process but one. It never replaces a launch
    // record, which belongs to an install that may still be running or is not reconciled yet.
    // Nothing touches the record before the rename: a handle another claimant still holds on
    // it would make the winner's read-back below fail (sharing violation) and hand the record
    // back. The claim time is stamped right after the read-back; a reconciliation only runs
    // when a new primary instance starts, which cannot happen while the claiming one exits.
    auto renamed = RenameResult::Failed;
    for ( int attempt = 1; attempt <= ClaimRenameAttempts; ++attempt ) {
        renamed = renameWithoutReplacing( pendingPath, launchedPath, &error );
        if ( renamed != RenameResult::Failed )
            break;
        std::this_thread::sleep_for( std::chrono::milliseconds( ClaimRenameRetryDelayMs ) );
    }
    if ( renamed == RenameResult::DestinationExists ) {
        if ( errorMessage )
            *errorMessage = QStringLiteral( "busy: an earlier exit-time install is still running "
                                            "or has not been reconciled yet" );
        return false;
    }
    if ( renamed != RenameResult::Renamed ) {
        if ( errorMessage )
            *errorMessage
                = QStringLiteral( "Another CILogg process claimed the scheduled update: %1" )
                      .arg( error );
        return false;
    }
    // The pending record may have been replaced between the check above and the rename: the
    // claimed record must be the validated transaction.
    auto claimed = readPendingFile( launchedPath, &error );
    if ( !claimed || claimed->transactionToken != token ) {
        QString restoreError;
        if ( renameWithoutReplacing( launchedPath, pendingPath, &restoreError )
             != RenameResult::Renamed ) {
            LOG_WARNING << "Cannot return a replaced scheduled update to the schedule: "
                        << restoreError;
        }
        if ( errorMessage )
            *errorMessage = QStringLiteral( "The scheduled update was replaced while it was "
                                            "being claimed" );
        return false;
    }
    claimed->launchedAt = QDateTime::currentMSecsSinceEpoch();
    if ( !writeRecordFile( launchedPath, *claimed, &error ) ) {
        LOG_WARNING << "Cannot record the claim time of the exit-time install: " << error;
    }
    return true;
}

QString VersionChecker::describeInstallResult( int code, const QString& phase )
{
    namespace protocol = cilogg::update_protocol;
    if ( phase == QLatin1String( protocol::InstallerPhase ) ) {
        switch ( code ) {
        case 0:
            return tr( "The installer completed, but the new version did not start." );
        case 1:
            return tr( "The installer was cancelled." );
        case protocol::InstallerFilesInUseExitCode:
            return tr( "The installer stopped before replacing any files, for example because "
                       "files in the CILogg folder were in use and could not be replaced." );
        case protocol::InstallerCopyFailedExitCode:
            return tr( "The installer could not write the new files, so it restored the "
                       "previous version." );
        case protocol::InstallerRestoreIncompleteExitCode:
            return tr( "The installer could not write the new files, and it could not restore "
                       "every file of the previous version. Run the installer again." );
        case protocol::InstallerPrepareFailedExitCode:
            return tr( "The installer could not prepare the CILogg folder and stopped before "
                       "replacing any files." );
        case protocol::InstallerFinishIncompleteExitCode:
            return tr( "The update was installed, but some files of the previous version that "
                       "it does not replace could not be put back. Run the installer again." );
        default:
            return tr( "The installer failed with exit code %1." ).arg( code );
        }
    }
    if ( phase == QLatin1String( protocol::RelaunchPhase ) ) {
        if ( code == 0 )
            return tr( "The installer reported success, but this installation still runs the "
                       "previous version." );
        return tr( "The update was installed, but the new version could not be started "
                   "(code %1). Start CILogg again." )
            .arg( code );
    }
    if ( phase == QLatin1String( protocol::LaunchPhase ) || phase.isEmpty() ) {
        switch ( code ) {
        case static_cast<int>( protocol::FileNotFoundError ):
        case static_cast<int>( protocol::PathNotFoundError ):
        case static_cast<int>( protocol::AccessDeniedError ):
        case static_cast<int>( protocol::SharingViolationError ):
        case static_cast<int>( protocol::LockViolationError ):
            return tr( "Windows could not start the installer (system error %1). Security "
                       "software may have been inspecting the newly downloaded file." )
                .arg( code );
        case protocol::StagedPackageMissingExitCode:
            return tr( "The downloaded update package was missing when CILogg exited." );
        case protocol::PackageVerificationFailedExitCode:
            return tr( "The downloaded update package failed verification just before the "
                       "installation, so it was not run." );
        case static_cast<int>( protocol::CancelledError ):
            return tr( "The administrator (UAC) prompt was declined." );
        default:
            break;
        }
    }
    return tr( "The update helper finished with code %1." ).arg( code );
}

std::optional<InstallBlocker> VersionChecker::parseInstallBlocker( const QString& value )
{
    const auto fields = value.split( '\t' );
    if ( fields.size() != 5 )
        return std::nullopt;
    bool pidValid = false;
    bool parentValid = false;
    InstallBlocker blocker;
    blocker.pid = fields.at( 0 ).toLongLong( &pidValid );
    blocker.name = fields.at( 1 ).trimmed();
    blocker.imagePath = fields.at( 2 ).trimmed();
    blocker.parentPid = fields.at( 3 ).toLongLong( &parentValid );
    blocker.parentName = fields.at( 4 ).trimmed();
    if ( !pidValid || !parentValid || blocker.pid <= 0 )
        return std::nullopt;
    if ( blocker.name.isEmpty() ) {
        // A Windows path, also when this check runs elsewhere.
        const auto separator = std::max( blocker.imagePath.lastIndexOf( '/' ),
                                         blocker.imagePath.lastIndexOf( '\\' ) );
        blocker.name = blocker.imagePath.isEmpty() ? tr( "Unknown program" )
                                                   : blocker.imagePath.mid( separator + 1 );
    }
    return blocker;
}

QString VersionChecker::describeInstallBlockers( const QList<InstallBlocker>& blockers )
{
    QStringList lines;
    for ( const auto& blocker : blockers ) {
        auto line = blocker.imagePath.isEmpty()
                        ? tr( "%1 (PID %2)" ).arg( blocker.name ).arg( blocker.pid )
                        : tr( "%1 (PID %2, %3)" )
                              .arg( blocker.name )
                              .arg( blocker.pid )
                              .arg( QDir::toNativeSeparators( blocker.imagePath ) );
        if ( !blocker.parentName.isEmpty() )
            line = tr( "%1, started by %2 (PID %3)" )
                       .arg( line, blocker.parentName )
                       .arg( blocker.parentPid );
        lines.append( QStringLiteral( "- " ) + line );
    }
    return lines.join( '\n' );
}

void VersionChecker::downloadUpdate( const ReleaseInfo& release, bool installOnExit )
{
    if ( activeReply_ ) {
        // Leave the running operation and its state alone; only the user's request fails.
        LOG_WARNING << "Download request rejected: another updater operation is active";
        Q_EMIT errorOccurred( tr( "Another updater operation is already active." ) );
        return;
    }
    // From here on every failure answers the user's request.
    backgroundCheck_ = false;
    backgroundRetryTimer_->stop();
    if ( !release.canAutomaticallyUpdate() ) {
        fail( release.automaticUpdateBlockReason.isEmpty()
                  ? tr( "This release has no verified package for this installation." )
                  : release.automaticUpdateBlockReason );
        return;
    }
    const auto directory = QDir( updateRoot() ).filePath( release.tag );
    if ( !QDir().mkpath( directory ) ) {
        fail( tr( "Cannot create the update download directory." ) );
        return;
    }
    const auto packagePath = QDir( directory ).filePath( release.asset.fileName );
    downloadFile_ = std::make_unique<QSaveFile>( packagePath );
    if ( !downloadFile_->open( QIODevice::WriteOnly ) ) {
        fail( tr( "Cannot open the update package for writing: %1" )
                  .arg( downloadFile_->errorString() ) );
        downloadFile_.reset();
        return;
    }
    packageHash_.reset();
    resolvingRelease_ = release;
    installOnExit_ = installOnExit;
    setState( UpdateState::Downloading, QStringLiteral( "user confirmed download" ) );
    startRequest( release.asset.downloadUrl, RequestPurpose::Package );
}

void VersionChecker::cancelDownload()
{
    if ( requestPurpose_ != RequestPurpose::Package || !activeReply_ ) {
        LOG_DEBUG << "Cancel request ignored because no package download is active";
        return;
    }
    LOG_INFO << "User cancelled package download";
    activeReply_->abort();
}

void VersionChecker::handlePackageReply( QNetworkReply& reply )
{
    if ( downloadFile_ ) {
        const auto trailing = reply.readAll();
        if ( !trailing.isEmpty() ) {
            packageHash_.addData( trailing );
            downloadFile_->write( trailing );
        }
    }
    if ( reply.error() != QNetworkReply::NoError ) {
        if ( downloadFile_ )
            downloadFile_->cancelWriting();
        downloadFile_.reset();
        fail( reply.error() == QNetworkReply::OperationCanceledError
                  ? tr( "Update download was cancelled." )
                  : tr( "Update download failed: %1" ).arg( reply.errorString() ) );
        return;
    }
    setState( UpdateState::Verifying, QStringLiteral( "download completed" ) );
    const auto received = downloadFile_ ? downloadFile_->size() : -1;
    const auto digest = packageHash_.result();
    if ( received != resolvingRelease_.asset.size || digest != resolvingRelease_.asset.sha256
         || digest != resolvingRelease_.asset.githubDigest ) {
        LOG_ERROR << "Package verification failed: received=" << received
                  << ", expected=" << resolvingRelease_.asset.size
                  << ", manifest-match=" << ( digest == resolvingRelease_.asset.sha256 )
                  << ", github-match=" << ( digest == resolvingRelease_.asset.githubDigest );
        if ( downloadFile_ )
            downloadFile_->cancelWriting();
        downloadFile_.reset();
        fail( tr( "The downloaded package failed size or SHA-256 verification." ) );
        return;
    }
    if ( !downloadFile_->commit() ) {
        const auto error = downloadFile_->errorString();
        downloadFile_.reset();
        fail( tr( "Could not commit the verified package: %1" ).arg( error ) );
        return;
    }
    const auto packagePath = downloadFile_->fileName();
    downloadFile_.reset();
    pendingUpdate_ = {};
    pendingUpdate_.transactionToken = QUuid::createUuid().toString( QUuid::WithoutBraces );
    pendingUpdate_.release = resolvingRelease_;
    pendingUpdate_.packagePath = packagePath;
    pendingUpdate_.installOnExit = installOnExit_;
    QString error;
    if ( !preparePendingUpdate( &error ) || !persistPendingUpdate( &error ) ) {
        fail( error );
        return;
    }
    setState( installOnExit_ ? UpdateState::Scheduled : UpdateState::Ready,
              installOnExit_ ? QStringLiteral( "verified update scheduled for clean exit" )
                             : QStringLiteral( "verified package ready" ) );
    Q_EMIT updateReady( pendingUpdate_ );
}

bool VersionChecker::preparePendingUpdate( QString* errorMessage )
{
    const auto root = QFileInfo( pendingUpdate_.packagePath ).absolutePath();
    pendingUpdate_.acknowledgementPath = QDir( root ).filePath( QStringLiteral( "startup.ack" ) );
    pendingUpdate_.helperLogPath = QDir( root ).filePath( QStringLiteral( "cilogg-updater.log" ) );
    pendingUpdate_.backupPath = QDir( root ).filePath( QStringLiteral( "backup" ) );
    pendingUpdate_.currentPath = installationPath( pendingUpdate_.release.asset.installKind );
    switch ( pendingUpdate_.release.asset.installKind ) {
    case InstallKind::WindowsPortable: {
        setState( UpdateState::Staging, QStringLiteral( "extracting portable archive" ) );
        pendingUpdate_.stagedPath = QDir( root ).filePath( QStringLiteral( "staged" ) );
        if ( !extractPortableArchive( pendingUpdate_.packagePath, pendingUpdate_.stagedPath,
                                      errorMessage ) )
            return false;
        const auto executableName = QFileInfo( QCoreApplication::applicationFilePath() ).fileName();
        QDirIterator executables( pendingUpdate_.stagedPath, { executableName }, QDir::Files,
                                  QDirIterator::Subdirectories );
        if ( !executables.hasNext() ) {
            if ( errorMessage )
                *errorMessage = tr( "Portable archive does not contain %1." ).arg( executableName );
            return false;
        }
        executables.next();
        pendingUpdate_.stagedPath = executables.fileInfo().absolutePath();
        LOG_INFO << "Portable staging root selected from executable location: "
                 << pendingUpdate_.stagedPath;
        break;
    }
    case InstallKind::MacBundle: {
        setState( UpdateState::Staging,
                  QStringLiteral( "extracting macOS app bundle with ditto" ) );
        pendingUpdate_.stagedPath = QDir( root ).filePath( QStringLiteral( "staged" ) );
        QDir( pendingUpdate_.stagedPath ).removeRecursively();
        QDir().mkpath( pendingUpdate_.stagedPath );
        const auto exitCode
            = QProcess::execute( QStringLiteral( "/usr/bin/ditto" ),
                                 { QStringLiteral( "-x" ), QStringLiteral( "-k" ),
                                   pendingUpdate_.packagePath, pendingUpdate_.stagedPath } );
        if ( exitCode != 0 ) {
            if ( errorMessage )
                *errorMessage
                    = tr( "ditto failed to stage the macOS update (%1)." ).arg( exitCode );
            return false;
        }
        QDirIterator bundles( pendingUpdate_.stagedPath, { QStringLiteral( "*.app" ) },
                              QDir::Dirs | QDir::NoDotAndDotDot, QDirIterator::Subdirectories );
        if ( !bundles.hasNext() ) {
            if ( errorMessage )
                *errorMessage = tr( "The macOS update archive contains no app bundle." );
            return false;
        }
        bundles.next();
        pendingUpdate_.stagedPath = bundles.fileInfo().absoluteFilePath();
        break;
    }
    case InstallKind::AppImage:
        pendingUpdate_.stagedPath = pendingUpdate_.packagePath;
        break;
    case InstallKind::WindowsSetup:
    case InstallKind::Deb:
    case InstallKind::Rpm:
        pendingUpdate_.stagedPath = pendingUpdate_.packagePath;
        break;
    case InstallKind::None:
        if ( errorMessage )
            *errorMessage = tr( "The update installation kind is invalid." );
        return false;
    }
    if ( pendingUpdate_.release.asset.installKind == InstallKind::WindowsPortable
         || pendingUpdate_.release.asset.installKind == InstallKind::MacBundle
         || pendingUpdate_.release.asset.installKind == InstallKind::AppImage ) {
        pendingUpdate_.backupPath = pendingUpdate_.currentPath + QStringLiteral( ".cilogg-backup-" )
                                    + pendingUpdate_.transactionToken;
    }
    LOG_INFO << "Update staging decision complete; kind="
             << installKindName( pendingUpdate_.release.asset.installKind )
             << ", install-on-exit=" << pendingUpdate_.installOnExit;
    return true;
}

bool VersionChecker::persistPendingUpdate( QString* errorMessage ) const
{
    return writePendingUpdate( pendingUpdate_, errorMessage );
}

bool VersionChecker::writePendingUpdate( const PendingUpdate& pending, QString* errorMessage ) const
{
    QDir().mkpath( updateRoot() );
    // The update directory is shared by every CILogg installation of this user.
    QString readError;
    const auto existing = readPendingFile( pendingFilePath(), &readError );
    if ( existing && !mayReplacePendingUpdate( *existing, pending.currentPath ) ) {
        LOG_WARNING << "Pending update not persisted: the shared pending record belongs to "
                    << existing->currentPath << " and is left untouched";
        if ( errorMessage )
            *errorMessage = tr( "Another CILogg installation (%1) has an update waiting in the "
                                "shared update folder. Start that installation to install or "
                                "discard it, then try again." )
                                .arg( QDir::toNativeSeparators( existing->currentPath ) );
        return false;
    }
    QString writeError;
    if ( !writeRecordFile( pendingFilePath(), pending, &writeError ) ) {
        if ( errorMessage )
            *errorMessage = tr( "Cannot persist pending update state: %1" ).arg( writeError );
        return false;
    }
    LOG_INFO << "Pending update state persisted; install-on-exit=" << pending.installOnExit;
    return true;
}

void VersionChecker::recoverInterruptedReconciliation()
{
    const QDir root( updateRoot() );
    const auto staleBefore = QDateTime::currentDateTimeUtc().addMSecs( -AbandonedClaimAgeMs );
    const auto restoreFiles = root.entryInfoList(
        QStringList{ QString::fromLatin1( RestoreFilePrefix ) + QStringLiteral( "*" ) },
        QDir::Files );
    for ( const auto& staleFile : restoreFiles ) {
        if ( staleFile.lastModified() < staleBefore ) {
            LOG_INFO << "Removing an interrupted ready-record write: " << staleFile.fileName();
            QFile::remove( staleFile.absoluteFilePath() );
        }
    }

    const auto path = reconcilingFilePath();
    if ( !QFileInfo::exists( path ) )
        return;
    QString error;
    auto leftover = readPendingFile( path, &error );
    if ( !leftover ) {
        LOG_WARNING << "Discarding an unreadable interrupted reconciliation record: " << error;
        QFile::remove( path );
        return;
    }
    // A reconciliation stopped (crash) after taking the launch record. Its report is lost; the
    // package becomes ready again, never re-armed.
    leftover->installOnExit = false;
    leftover->launchedAt = 0;
    switch ( promoteToPending( updateRoot(), *leftover, &error ) ) {
    case RenameResult::Renamed:
        LOG_INFO << "Interrupted reconciliation of " << leftover->release.version
                 << " recovered; the update is ready again";
        break;
    case RenameResult::DestinationExists:
        LOG_INFO << "Interrupted reconciliation record of " << leftover->release.version
                 << " dropped: a pending update already exists";
        break;
    case RenameResult::SourceMissing:
    case RenameResult::Failed:
        LOG_WARNING << "Cannot recover the interrupted reconciliation record: " << error;
        return;
    }
    QFile::remove( path );
}

void VersionChecker::reconcileLaunchedUpdate()
{
    const auto path = launchedFilePath();
    if ( !QFileInfo::exists( path ) ) {
        LOG_DEBUG << "No exit-time install awaits reconciliation";
        return;
    }
    QString error;
    const auto launched = readPendingFile( path, &error );
    const auto disposition
        = launched ? classifyPendingUpdate( *launched, currentVersion(),
                                            installationPath( launched->release.asset.installKind ) )
                   : PendingDisposition::Invalid;
    switch ( disposition ) {
    case PendingDisposition::Invalid:
        LOG_WARNING << "Discarding unreadable exit-time install record: " << error;
        QFile::remove( path );
        return;
    case PendingDisposition::ForeignInstallation:
        LOG_INFO << "Exit-time install record belongs to " << launched->currentPath
                 << "; left untouched";
        return;
    case PendingDisposition::Completed: {
        // The new executable is in place, but the helper may still be finishing (deleting old
        // copies) and may yet roll back or report a warning: the record waits for its result.
        // Checked again soon: a record left behind would stop the next exit-time install.
        if ( isUpdaterRunning() ) {
            LOG_INFO << "Exit-time install of " << launched->release.version
                     << " is still finishing (the updater lock is held); its record is kept";
            QTimer::singleShot( CompletedRecheckMs, this,
                                &VersionChecker::reconcileLaunchedUpdate );
            return;
        }
        // Installed, yet the installer may have reported that files of the previous version it
        // does not replace could not be put back. Only the process that removes the record
        // reports it.
        InstallResult result;
        const bool haveResult = readInstallResult(
            QFileInfo( launched->helperLogPath ).absolutePath(), launched->transactionToken,
            &result );
        if ( !haveResult && qAbs( claimAgeMs( *launched, path ) ) < AbandonedClaimAgeMs ) {
            LOG_INFO << "Exit-time install of " << launched->release.version
                     << " has no result yet; its record is kept";
            QTimer::singleShot( CompletedRecheckMs, this,
                                &VersionChecker::reconcileLaunchedUpdate );
            return;
        }
        LOG_INFO << "Exit-time install of " << launched->release.version
                 << " completed; clearing its record";
        // Also when the installer could not fully restore the previous version and left the new
        // executable in place: the folder may then hold files of both versions.
        const bool installerPhase
            = haveResult && result.phase == QLatin1String( cilogg::update_protocol::InstallerPhase );
        const bool finishIncomplete
            = installerPhase
              && result.code == cilogg::update_protocol::InstallerFinishIncompleteExitCode;
        const bool restoreIncomplete
            = installerPhase
              && result.code == cilogg::update_protocol::InstallerRestoreIncompleteExitCode;
        if ( QFile::remove( path ) && ( finishIncomplete || restoreIncomplete ) ) {
            auto details = QDir::toNativeSeparators( launched->helperLogPath );
            if ( !result.installerLog.isEmpty() )
                details += QStringLiteral( "\n" ) + QDir::toNativeSeparators( result.installerLog );
            const auto summary
                = finishIncomplete
                      ? tr( "CILogg %1 was installed when CILogg last exited." )
                      : tr( "The update to CILogg %1 did not complete when CILogg last exited." );
            const auto message
                = tr( "%1\n\n%2\n\nDetails: %3" )
                      .arg( summary.arg( launched->release.version ),
                            describeInstallResult( result.code, result.phase ), details );
            LOG_WARNING << "Exit-time install of " << launched->release.version
                        << " completed with a warning: " << message;
            QMetaObject::invokeMethod(
                this, [ this, message ] { Q_EMIT installFailed( message ); },
                Qt::QueuedConnection );
        }
        return;
    }
    case PendingDisposition::Applicable:
        break;
    }

    // The helper was started, yet this installation still runs the old version.
    if ( isUpdaterRunning() ) {
        // CILogg was restarted while the helper still waits for the UAC prompt, the installer
        // or the package manager: judge the transaction once the helper has ended.
        LOG_INFO << "Exit-time install of " << launched->release.version
                 << " is still running (the updater lock is held); its record is kept";
        return;
    }
    InstallResult result;
    const auto logDirectory = QFileInfo( launched->helperLogPath ).absolutePath();
    const bool haveResult = readInstallResult( logDirectory, launched->transactionToken, &result );
    if ( !haveResult ) {
        const auto age = claimAgeMs( *launched, path );
        if ( qAbs( age ) < AbandonedClaimAgeMs ) {
            LOG_INFO << "Exit-time install of " << launched->release.version
                     << " was claimed " << age / 1000
                     << " s ago and its helper may still be starting; its record is kept";
            return;
        }
    }

    // Take the record over before reporting it: of several starting processes exactly one
    // wins this rename and reports; the others leave it alone.
    const auto reconcilingPath = reconcilingFilePath();
    if ( renameWithoutReplacing( path, reconcilingPath, &error ) != RenameResult::Renamed ) {
        LOG_INFO << "Exit-time install record of " << launched->release.version
                 << " is reconciled by another process: " << error;
        return;
    }
    const auto consumed = readPendingFile( reconcilingPath, &error );
    if ( !consumed ) {
        LOG_INFO << "Exit-time install record of " << launched->release.version
                 << " was recovered by another process: " << error;
        return;
    }
    if ( consumed->transactionToken != launched->transactionToken ) {
        // A newer launch replaced the record after it was judged: give that one back.
        QString restoreError;
        if ( renameWithoutReplacing( reconcilingPath, path, &restoreError )
             != RenameResult::Renamed ) {
            LOG_WARNING << "Cannot return a newer exit-time install record: " << restoreError;
        }
        return;
    }

    auto reason = haveResult ? describeInstallResult( result.code, result.phase )
                             : tr( "The update installer did not start or finish." );
    if ( haveResult && !result.blockers.isEmpty() ) {
        reason += QStringLiteral( "\n\n" )
                  + tr( "These programs were using files in the CILogg folder:\n%1\n"
                        "Close them, then install the update again." )
                        .arg( describeInstallBlockers( result.blockers ) );
    }
    LOG_WARNING << "Exit-time install of " << launched->release.version
                << " did not complete: " << reason;
    restoreReadyUpdate( *consumed );
    if ( !QFile::remove( reconcilingPath ) && QFileInfo::exists( reconcilingPath ) ) {
        LOG_WARNING << "Cannot remove " << reconcilingPath
                    << "; the next start recovers it without a report";
    }
    auto details = QDir::toNativeSeparators( launched->helperLogPath );
    if ( haveResult && !result.installerLog.isEmpty() )
        details += QStringLiteral( "\n" ) + QDir::toNativeSeparators( result.installerLog );
    const auto message
        = tr( "CILogg %1 was downloaded but was not installed when CILogg last exited.\n\n%2\n\n"
              "It will not be retried automatically. Use Help > Check for Updates to install "
              "it.\n\nDetails: %3" )
              .arg( launched->release.version, reason, details );
    QMetaObject::invokeMethod(
        this, [ this, message ] { Q_EMIT installFailed( message ); }, Qt::QueuedConnection );
}

void VersionChecker::restoreReadyUpdate( const PendingUpdate& failed )
{
    // Never re-arm automatically: a declined or blocked installer would otherwise be started
    // again on every exit. The verified package stays ready for an explicit install.
    auto ready = failed;
    ready.installOnExit = false;
    ready.launchedAt = 0;
    QString error;
    switch ( promoteToPending( updateRoot(), ready, &error ) ) {
    case RenameResult::Renamed:
        LOG_INFO << "The failed update " << failed.release.version
                 << " stays ready for an explicit install";
        return;
    case RenameResult::DestinationExists: {
        QString readError;
        const auto existing = readPendingFile( pendingFilePath(), &readError );
        if ( existing && !samePath( existing->currentPath, failed.currentPath ) ) {
            LOG_WARNING << "The failed update " << failed.release.version
                        << " cannot stay ready: the shared pending record belongs to "
                        << existing->currentPath << " and is left untouched";
        }
        else {
            LOG_INFO << "A newer scheduled update supersedes the failed one";
        }
        return;
    }
    case RenameResult::SourceMissing:
    case RenameResult::Failed:
        LOG_WARNING << "Cannot keep the failed update as ready: " << error;
        return;
    }
}

void VersionChecker::reconcileScheduledUpdate()
{
    pendingUpdate_ = {};
    const auto path = pendingFilePath();
    if ( !QFileInfo::exists( path ) ) {
        LOG_DEBUG << "No persisted pending update exists";
        return;
    }
    QString error;
    const auto pending = readPendingFile( path, &error );
    const auto disposition
        = pending ? classifyPendingUpdate( *pending, currentVersion(),
                                           installationPath( pending->release.asset.installKind ) )
                  : PendingDisposition::Invalid;
    switch ( disposition ) {
    case PendingDisposition::Invalid:
        LOG_WARNING << "Persisted pending update rejected: " << error;
        QFile::remove( path );
        return;
    case PendingDisposition::ForeignInstallation:
        LOG_INFO << "Persisted pending update belongs to " << pending->currentPath
                 << "; left untouched";
        return;
    case PendingDisposition::Completed:
        LOG_INFO << "Persisted pending update " << pending->release.version
                 << " is already installed (current " << currentVersion() << "); clearing it";
        QFile::remove( path );
        return;
    case PendingDisposition::Applicable:
        break;
    }
    if ( !fileMatchesVerifiedAsset( pending->packagePath, pending->release.asset ) ) {
        LOG_ERROR << "Persisted pending update package failed restart-time verification";
        QFile::remove( path );
        return;
    }
    LOG_INFO << "Persisted pending update package passed restart-time SHA-256 verification";
    pendingUpdate_ = *pending;
    setState( pendingUpdate_.installOnExit ? UpdateState::Scheduled : UpdateState::Ready,
              QStringLiteral( "restored persisted pending update" ) );
}

void VersionChecker::launchPendingUpdate()
{
    if ( !active_ ) {
        LOG_DEBUG << "Exit-time updater launch skipped: updater is not active in this process";
        return;
    }
    // The persisted transaction is authoritative: the Preferences dialog may have replaced it
    // since startup, and another CILogg process may already have consumed it.
    QString error;
    const auto scheduled = readPendingFile( pendingFilePath(), &error );
    if ( !scheduled || !scheduled->installOnExit ) {
        LOG_DEBUG << "Exit-time updater launch skipped: no scheduled verified update";
        return;
    }
    const auto disposition = classifyPendingUpdate(
        *scheduled, currentVersion(), installationPath( scheduled->release.asset.installKind ) );
    if ( disposition != PendingDisposition::Applicable ) {
        LOG_INFO << "Exit-time updater launch skipped: the scheduled update "
                 << scheduled->release.version << " is "
                 << ( disposition == PendingDisposition::Completed ? "already installed"
                                                                   : "for another installation" );
        if ( disposition == PendingDisposition::Completed )
            QFile::remove( pendingFilePath() );
        return;
    }
    if ( !fileMatchesVerifiedAsset( scheduled->packagePath, scheduled->release.asset ) ) {
        LOG_ERROR << "Exit-time install blocked because the pending package no longer matches its "
                     "verified digest";
        setState( UpdateState::Error, QStringLiteral( "pending package was modified" ) );
        return;
    }
    LOG_INFO << "Exit-time package re-verification succeeded";
    // The record lives in the user's writable profile: never hand the helper a package or a
    // staging path outside the update directory, nor a setup that is not the verified package.
    if ( !validateLaunchPaths( *scheduled, updateRoot(), &error ) ) {
        LOG_ERROR << "Exit-time install blocked: " << error;
        setState( UpdateState::Error, QStringLiteral( "pending update paths are not trusted" ) );
        return;
    }
    if ( !claimScheduledUpdate( updateRoot(), scheduled->transactionToken, &error ) ) {
        LOG_INFO << "Exit-time updater launch skipped: " << error;
        return;
    }
    const auto releaseClaim = [ this ] {
        QString renameError;
        switch ( renameWithoutReplacing( launchedFilePath(), pendingFilePath(), &renameError ) ) {
        case RenameResult::Renamed:
            LOG_INFO << "The unlaunched update returned to the schedule";
            break;
        case RenameResult::DestinationExists:
            LOG_WARNING << "A newer scheduled update exists; the unlaunched one is dropped";
            QFile::remove( launchedFilePath() );
            break;
        case RenameResult::SourceMissing:
        case RenameResult::Failed:
            LOG_WARNING << "Could not return the unlaunched update to the schedule: "
                        << renameError;
            break;
        }
    };
    pendingUpdate_ = *scheduled;
    const auto helperName = QStringLiteral( "cilogg_updater" )
#ifdef Q_OS_WIN
                            + QStringLiteral( ".exe" )
#endif
        ;
    const auto source = QDir( QCoreApplication::applicationDirPath() ).filePath( helperName );
    const auto helper
        = QDir( QFileInfo( pendingUpdate_.packagePath ).absolutePath() ).filePath( helperName );
    QFile::remove( helper );
    QFile::remove( QDir( QFileInfo( pendingUpdate_.helperLogPath ).absolutePath() )
                       .filePath( QString::fromLatin1(
                           cilogg::update_protocol::InstallResultFileName ) ) );
    if ( !QFile::copy( source, helper ) ) {
        LOG_ERROR << "Updater helper copy failed; source=" << source << ", destination=" << helper;
        releaseClaim();
        return;
    }
    QFile::setPermissions( helper, QFile::permissions( helper ) | QFileDevice::ExeUser );
    QStringList arguments{ QString::fromLatin1( cilogg::update_protocol::WaitPidOption ),
                           QString::number( QCoreApplication::applicationPid() ),
                           QString::fromLatin1( cilogg::update_protocol::ModeOption ),
                           installKindName( pendingUpdate_.release.asset.installKind ),
                           QString::fromLatin1( cilogg::update_protocol::CurrentOption ),
                           pendingUpdate_.currentPath,
                           QString::fromLatin1( cilogg::update_protocol::StagedOption ),
                           pendingUpdate_.stagedPath,
                           QString::fromLatin1( cilogg::update_protocol::BackupOption ),
                           pendingUpdate_.backupPath,
                           QString::fromLatin1( cilogg::update_protocol::RelaunchOption ),
                           QCoreApplication::applicationFilePath(),
                           QString::fromLatin1(
                               cilogg::update_protocol::HelperAcknowledgementOption ),
                           pendingUpdate_.acknowledgementPath,
                           QString::fromLatin1( cilogg::update_protocol::HelperTokenOption ),
                           pendingUpdate_.transactionToken,
                           QString::fromLatin1( cilogg::update_protocol::LogOption ),
                           pendingUpdate_.helperLogPath,
                           QString::fromLatin1( cilogg::update_protocol::LockOption ),
                           updaterLockPath(),
                           QString::fromLatin1( cilogg::update_protocol::Sha256Option ),
                           QString::fromLatin1( pendingUpdate_.release.asset.sha256.toHex() ) };
    const bool launched
        = QProcess::startDetached( helper, arguments, QFileInfo( helper ).absolutePath() );
    LOG_INFO << "Exit-time updater helper launch result=" << launched
             << ", kind=" << installKindName( pendingUpdate_.release.asset.installKind );
    if ( launched )
        setState( UpdateState::Installing, QStringLiteral( "helper detached" ) );
    else
        releaseClaim();
}

bool VersionChecker::scheduleReadyUpdate( QString* errorMessage )
{
    const auto refuse = [ errorMessage ]( const QString& reason ) {
        LOG_WARNING << "Ready update not scheduled: " << reason;
        if ( errorMessage )
            *errorMessage = reason;
        return false;
    };
    if ( !active_ )
        return refuse( tr( "Updates are not active in this CILogg window." ) );
    QString error;
    const auto ready = readPendingFile( pendingFilePath(), &error );
    if ( !ready )
        return refuse( tr( "No downloaded update is waiting to be installed." ) );
    const auto disposition = classifyPendingUpdate(
        *ready, currentVersion(), installationPath( ready->release.asset.installKind ) );
    if ( disposition != PendingDisposition::Applicable )
        return refuse( tr( "The downloaded update is not for this installation." ) );
    if ( !fileMatchesVerifiedAsset( ready->packagePath, ready->release.asset ) )
        return refuse( tr( "The downloaded update package no longer matches its verified "
                           "digest. Use Help > Check for Updates to download it again." ) );
    // A failed portable or macOS replacement can have used up its staged copy.
    if ( !validateLaunchPaths( *ready, updateRoot(), &error ) )
        return refuse( tr( "The downloaded update can no longer be installed (%1). Use Help > "
                           "Check for Updates to download it again." )
                           .arg( error ) );
    auto scheduled = *ready;
    scheduled.installOnExit = true;
    scheduled.launchedAt = 0;
    if ( !writePendingUpdate( scheduled, &error ) )
        return refuse( error );
    pendingUpdate_ = scheduled;
    setState( UpdateState::Scheduled, QStringLiteral( "ready update scheduled for exit" ) );
    return true;
}

void VersionChecker::acknowledgeStartup()
{
    const auto arguments = QCoreApplication::arguments();
    const auto ackIndex = arguments.indexOf(
        QString::fromLatin1( cilogg::update_protocol::StartupAcknowledgementOption ) );
    const auto tokenIndex
        = arguments.indexOf( QString::fromLatin1( cilogg::update_protocol::StartupTokenOption ) );
    if ( ackIndex < 0 || tokenIndex < 0 || ackIndex + 1 >= arguments.size()
         || tokenIndex + 1 >= arguments.size() ) {
        LOG_DEBUG << "Startup acknowledgement skipped: no updater transaction arguments";
        return;
    }
    QSaveFile ack( arguments.at( ackIndex + 1 ) );
    if ( !ack.open( QIODevice::WriteOnly )
         || ack.write( arguments.at( tokenIndex + 1 ).toUtf8() ) < 0 || !ack.commit() ) {
        LOG_ERROR << "Failed to acknowledge updated startup: " << ack.errorString();
        return;
    }
    // Only the acknowledgement happens this early; the transaction records are cleared by
    // version when the primary GUI process activates the updater.
    LOG_INFO << "Updated startup acknowledged successfully";
}

void VersionChecker::finishScheduledCheck()
{
    if ( !forced_ ) {
        auto& config = VersionCheckerConfig::get();
        const auto deadline = std::time( nullptr )
                              + checkIntervalForFrequency( Configuration::get().updateFrequency() );
        config.setNextDeadline( deadline );
        config.save();
        LOG_INFO << "Scheduled update deadline advanced to " << deadline;
    }
    else {
        LOG_DEBUG << "Manual update check preserved the scheduled deadline";
    }
    forced_ = false;
    backgroundCheck_ = false;
}

void VersionChecker::fail( const QString& message, bool transient )
{
    if ( backgroundCheck_ ) {
        // Nobody asked for this check: never interrupt the user with it. Transient failures
        // (offline at startup, VPN still connecting, server errors) are retried.
        const bool willRetry = transient && backgroundRetries_ < backgroundRetryDelaysMs_.size();
        LOG_WARNING << "Background update check failed in state " << updateStateName( state_ )
                    << "; transient=" << transient << ", will-retry=" << willRetry << ": "
                    << message;
        setState( UpdateState::Error, message );
        if ( willRetry ) {
            const auto delay = backgroundRetryDelaysMs_.at( backgroundRetries_++ );
            LOG_INFO << "Background update check retry " << backgroundRetries_ << " in " << delay
                     << " ms";
            backgroundRetryTimer_->start( delay );
        }
        Q_EMIT backgroundCheckFailed( message, willRetry );
        // The scheduled deadline is kept, so the next start checks again.
        return;
    }
    LOG_ERROR << "Updater failure in state " << updateStateName( state_ ) << ": " << message;
    setState( UpdateState::Error, message );
    if ( forced_ )
        Q_EMIT checkFinished( false, message );
    Q_EMIT errorOccurred( message );
    finishScheduledCheck();
}
