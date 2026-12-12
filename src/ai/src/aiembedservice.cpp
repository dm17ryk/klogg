#include "aiembedservice.h"

#include "aisearch.h"
#include "aiservice.h"
#include "aisettings.h"
#include "log.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QPointer>
#include <QStandardPaths>
#include <QThreadPool>
#include <QUuid>

#include <algorithm>

namespace cilogg::ai {
namespace {
constexpr int MaxLoadedIndexes = 4;

const AskSettings& askSettings()
{
    return ( AiConfiguration::isInitialized() ? AiConfiguration::get()
                                              : AiConfiguration::getSynced() )
        .askSettings();
}

// Reading a large file takes minutes: its own threads, so searches and analysis jobs on the
// global pool are not starved.
QThreadPool& workers()
{
    static QThreadPool* pool = [] {
        auto* created = new QThreadPool; // lives as long as the application
        created->setMaxThreadCount( 2 );
        return created;
    }();
    return *pool;
}

// Why nothing may be sent for `path` now, or empty: every batch and query goes only to the
// destination approved when it started (address and model), and never for a "never send" tab.
QString sendRefusal( const QString& path, const QString& approved )
{
    auto& ai = AiService::instance();
    if ( approved.isEmpty() || ai.embeddingDestination() != approved ) {
        return QStringLiteral( "The embedding settings changed; nothing more was sent." );
    }
    if ( ai.history().isNeverSend( path ) ) {
        return QStringLiteral( "The tab was marked \"never send\"; nothing more was sent." );
    }
    return {};
}

// Runs `work` on the GUI thread of the service, which lives as long as the application.
template <typename Work>
void onServiceThread( Work work )
{
    QMetaObject::invokeMethod( &AiEmbeddings::instance(), std::move( work ), Qt::QueuedConnection );
}

QString buildingError( const QString& phase )
{
    return QStringLiteral( "index_building:%1" ).arg( phase );
}
} // namespace

AiEmbeddings& AiEmbeddings::instance()
{
    static AiEmbeddings* service = new AiEmbeddings; // lives as long as the application
    return *service;
}

QString AiEmbeddings::indexDirectory() const
{
    if ( !directory_.isEmpty() ) {
        return directory_;
    }
    return QStandardPaths::writableLocation( QStandardPaths::AppLocalDataLocation )
           + QStringLiteral( "/vector-index" );
}

void AiEmbeddings::setIndexDirectory( const QString& directory )
{
    directory_ = directory;
    loaded_.clear();
    headers_.clear();
}

QString AiEmbeddings::indexPath( const QString& path ) const
{
    return indexDirectory() + QLatin1Char( '/' ) + vectorIndexFileName( path );
}

QString AiEmbeddings::stagingPath( const QString& path ) const
{
    return indexPath( path ) + QStringLiteral( ".new" );
}

std::shared_ptr<const VectorIndex> AiEmbeddings::indexHeader( const QString& path )
{
    if ( const auto found = loaded_.value( path ) ) {
        return found;
    }
    const QFileInfo info( indexPath( path ) );
    const auto modified = info.exists() ? info.lastModified() : QDateTime{};
    const auto size = info.exists() ? info.size() : -1;
    const auto cached = headers_.constFind( path );
    if ( cached != headers_.constEnd() && cached->modified == modified && cached->size == size ) {
        return cached->index;
    }
    Header header{ modified, size, nullptr };
    if ( info.exists() ) {
        QString error;
        auto read = readVectorIndex( info.filePath(), &error, true );
        // Two paths never share a file name, but a damaged or foreign file must not answer for
        // this one.
        if ( read && read->sourcePath == path ) {
            header.index = std::make_shared<const VectorIndex>( std::move( *read ) );
        }
        else {
            LOG_INFO << "AI embeddings: no usable index path=" << path << " reason=" << error;
        }
    }
    headers_.insert( path, header );
    return header.index;
}

void AiEmbeddings::forgetIndex( const QString& path )
{
    loaded_.remove( path );
    headers_.remove( path );
}

void AiEmbeddings::keepLoaded( const QString& path, std::shared_ptr<const VectorIndex> index )
{
    // A few indexes stay in memory (a large one holds tens of megabytes); others are read again.
    while ( loaded_.size() >= MaxLoadedIndexes && !loaded_.contains( path ) ) {
        loaded_.erase( loaded_.begin() );
    }
    loaded_.insert( path, std::move( index ) );
}

QVariantMap AiEmbeddings::status( const QString& path, const QString& fileKey )
{
    auto& service = AiService::instance();
    QVariantMap map{ { "enabled", service.embeddingsEnabled() },
                     { "model", service.embeddingModel() },
                     { "path", path } };
    if ( builds_.contains( path ) ) {
        const auto& build = builds_[ path ];
        const auto elapsed = build.timer.elapsed();
        map.insert( "state", QStringLiteral( "building" ) );
        map.insert( "phase", build.phase );
        map.insert( "totalLines", QVariant::fromValue( build.totalLines ) );
        map.insert( "scannedLines", QVariant::fromValue( build.scannedLines ) );
        map.insert( "texts", static_cast<int>( build.groups.size() ) );
        map.insert( "embeddedTexts", static_cast<int>( build.vectors.size() ) );
        map.insert( "elapsedMs", elapsed );
        if ( build.phase == QLatin1String( "embedding" ) && elapsed > 0 ) {
            map.insert( "textsPerSecond",
                        static_cast<double>( build.vectors.size() ) * 1000.0
                            / static_cast<double>( elapsed ) );
        }
        return map;
    }
    const auto index = indexHeader( path );
    if ( index ) {
        QString staleReason;
        if ( index->fileKey != fileKey ) {
            staleReason = QStringLiteral( "The file changed since the index was built." );
        }
        else if ( index->model != service.embeddingModel() ) {
            staleReason = QStringLiteral( "The index was built with %1; the embedding model is "
                                          "now %2." )
                              .arg( index->model, service.embeddingModel() );
        }
        else if ( index->destination != service.embeddingDestination() ) {
            staleReason = QStringLiteral( "The index was built with another embedding server." );
        }
        map.insert( "state", staleReason.isEmpty() ? QStringLiteral( "ready" )
                                                   : QStringLiteral( "stale" ) );
        if ( !staleReason.isEmpty() ) {
            map.insert( "staleReason", staleReason );
        }
        map.insert( "indexModel", index->model );
        map.insert( "dimension", index->dimension );
        map.insert( "texts", static_cast<int>( index->entryCount ) );
        map.insert( "totalLines", QVariant::fromValue( index->totalLines ) );
        map.insert( "groupedLines", QVariant::fromValue( index->groupedLines ) );
        map.insert( "partial", index->partial );
        map.insert( "partialNote", index->partialNote );
        map.insert( "builtUtc", index->builtUtc.toString( Qt::ISODateWithMs ) );
        map.insert( "buildMs", index->buildMs );
        if ( index->buildMs > 0 ) {
            map.insert( "linesPerSecond",
                        static_cast<double>( index->totalLines ) * 1000.0
                            / static_cast<double>( index->buildMs ) );
        }
        // A rebuild that failed or was stopped leaves the stored index in place: say so.
        if ( outcomes_.contains( path ) ) {
            map.insert( "lastBuild", outcomes_[ path ].state );
            map.insert( "lastBuildError", outcomes_[ path ].error );
        }
        return map;
    }
    if ( outcomes_.contains( path ) ) {
        const auto& outcome = outcomes_[ path ];
        map.insert( "state", outcome.state );
        map.insert( "error", outcome.error );
        return map;
    }
    map.insert( "state", QStringLiteral( "none" ) );
    return map;
}

bool AiEmbeddings::startBuild( Source source, QString* error )
{
    const auto fail = [ error ]( const QString& reason ) {
        if ( error ) {
            *error = reason;
        }
        return false;
    };
    auto& service = AiService::instance();
    if ( !service.embeddingsEnabled() || service.embeddingDestination().isEmpty() ) {
        return fail( QStringLiteral( "embeddings_disabled" ) );
    }
    if ( source.path.isEmpty() || source.lineCount == 0 || !source.read ) {
        return fail( QStringLiteral( "empty_source" ) );
    }
    if ( service.history().isNeverSend( source.path ) ) {
        return fail( QStringLiteral( "never_send" ) );
    }
    if ( builds_.contains( source.path ) ) {
        return fail( buildingError( builds_[ source.path ].phase ) );
    }

    Build build;
    build.id = nextBuildId_++;
    build.phase = QStringLiteral( "reading" );
    build.fileKey = source.fileKey;
    build.model = service.embeddingModel();
    build.destination = service.embeddingDestination();
    build.prefixes = embeddingPrefixes( build.model );
    build.totalLines = source.lineCount;
    build.timer.start();
    const auto id = build.id;
    const auto cancelled = build.cancelled;
    builds_.insert( source.path, std::move( build ) );
    outcomes_.remove( source.path );
    LOG_INFO << "AI embeddings: index build started path=" << source.path
             << " lines=" << source.lineCount;
    Q_EMIT indexChanged( source.path );
    // A closed tab stops its build: nothing more is read or sent for it.
    // The flag stops the reader at once; the rest runs after the tab is gone, so nothing that
    // reacts to indexChanged sees a tab in the middle of its destruction.
    if ( source.owner ) {
        connect( source.owner, &QObject::destroyed, this, [ cancelled ] { *cancelled = true; } );
        connect(
            source.owner, &QObject::destroyed, this,
            [ this, path = source.path, id ] {
                if ( builds_.contains( path ) && builds_[ path ].id == id ) {
                    cancelBuild( path );
                }
            },
            Qt::QueuedConnection );
    }

    // Read, redact and group off the GUI thread; the groups are what gets embedded. The reader
    // (it holds the log's data) goes back to the GUI thread to be released there.
    const auto rules = askSettings().redactionRules;
    const auto maxGroups = maxGroups_;
    auto reader = std::make_shared<LineSource>( std::move( source.read ) );
    workers().start( [ path = source.path, lineCount = source.lineCount, reader, id, cancelled,
                       rules, maxGroups ]() mutable {
        const Redactor redactor( rules );
        LineGrouper grouper( maxGroups );
        quint64 scanned = 0;
        quint64 oversized = 0;
        while ( scanned < lineCount && !*cancelled ) {
            const auto count = std::min( ReadChunkLines, lineCount - scanned );
            const auto lines = ( *reader )( scanned, count );
            if ( lines.empty() ) {
                break;
            }
            const auto taken = std::min<quint64>( lines.size(), lineCount - scanned );
            for ( quint64 i = 0; i < taken; ++i ) {
                if ( lines[ i ].isNull() ) {
                    ++oversized; // too large to read: left out
                    continue;
                }
                grouper.add( scanned + i + 1, redactor.apply( lines[ i ], nullptr ) );
            }
            scanned += taken;
            onServiceThread( [ path, id, scanned ] {
                AiEmbeddings::instance().progress( path, id, scanned );
            } );
        }
        const auto grouped = grouper.groupedLines();
        const auto skipped = grouper.skippedLines();
        auto groups = std::make_shared<std::vector<LineGroup>>( grouper.take() );
        onServiceThread( [ path, id, groups, grouped, skipped, oversized, scanned,
                           released = std::move( reader ) ] {
            static_cast<void>( released ); // dropped here, on the GUI thread
            AiEmbeddings::instance().finishReading( path, id, std::move( *groups ), grouped,
                                                    skipped, oversized, scanned );
        } );
    } );
    return true;
}

void AiEmbeddings::progress( const QString& path, quint64 id, quint64 scannedLines )
{
    if ( !builds_.contains( path ) || builds_[ path ].id != id ) {
        return;
    }
    builds_[ path ].scannedLines = scannedLines;
    Q_EMIT indexChanged( path );
}

void AiEmbeddings::finishReading( const QString& path, quint64 id, std::vector<LineGroup> groups,
                                  quint64 groupedLines, quint64 skippedLines,
                                  quint64 oversizedLines, quint64 scannedLines )
{
    if ( !builds_.contains( path ) || builds_[ path ].id != id ) {
        return;
    }
    auto& build = builds_[ path ];
    if ( *build.cancelled ) {
        failBuild( path, QStringLiteral( "cancelled" ), QStringLiteral( "Cancelled." ) );
        return;
    }
    // Fewer lines than the file had when the build started: it was truncated or reloaded, and
    // an index would claim lines it never read.
    if ( scannedLines < build.totalLines ) {
        failBuild( path, QStringLiteral( "failed" ),
                   QStringLiteral( "The file changed while it was read (%1 of %2 lines); build the "
                                   "index again." )
                       .arg( scannedLines )
                       .arg( build.totalLines ) );
        return;
    }
    if ( groups.empty() ) {
        failBuild( path, QStringLiteral( "failed" ),
                   QStringLiteral( "The file has no text lines to index." ) );
        return;
    }
    build.groups = std::move( groups );
    build.groupedLines = groupedLines;
    build.skippedLines = skippedLines;
    build.oversizedLines = oversizedLines;
    build.phase = QStringLiteral( "embedding" );
    build.vectors.reserve( build.groups.size() );
    Q_EMIT indexChanged( path );
    embedNext( path, id );
}

void AiEmbeddings::embedNext( const QString& path, quint64 id )
{
    if ( !builds_.contains( path ) || builds_[ path ].id != id ) {
        return;
    }
    auto& build = builds_[ path ];
    if ( *build.cancelled ) {
        failBuild( path, QStringLiteral( "cancelled" ), QStringLiteral( "Cancelled." ) );
        return;
    }
    auto& service = AiService::instance();
    // Every batch is sent under the settings the build started with, and never once the file is
    // marked "never send".
    if ( const auto refused = sendRefusal( path, build.destination ); !refused.isEmpty() ) {
        failBuild( path, QStringLiteral( "failed" ), refused );
        return;
    }
    const auto done = build.vectors.size();
    if ( done == build.groups.size() ) {
        build.phase = QStringLiteral( "writing" );
        auto index = std::make_shared<VectorIndex>();
        index->model = build.model;
        index->destination = build.destination;
        index->dimension = build.dimension;
        index->sourcePath = path;
        index->fileKey = build.fileKey;
        index->totalLines = build.totalLines;
        index->groupedLines = build.groupedLines;
        index->partial = build.skippedLines > 0 || build.oversizedLines > 0;
        QStringList notes;
        if ( build.skippedLines > 0 ) {
            notes << QStringLiteral( "%1 lines of new shapes were left out after %2 distinct "
                                     "texts." )
                         .arg( build.skippedLines )
                         .arg( build.groups.size() );
        }
        if ( build.oversizedLines > 0 ) {
            notes << QStringLiteral( "%1 lines larger than %2 MiB were left out." )
                         .arg( build.oversizedLines )
                         .arg( ReadChunkBytes / ( 1024 * 1024 ) );
        }
        index->partialNote = notes.join( QLatin1Char( ' ' ) );
        index->builtUtc = QDateTime::currentDateTimeUtc();
        index->buildMs = build.timer.elapsed();
        index->entryCount = static_cast<quint32>( build.groups.size() );
        index->entries.reserve( build.groups.size() );
        for ( size_t i = 0; i < build.groups.size(); ++i ) {
            index->entries.push_back( { std::move( build.groups[ i ].text ),
                                        std::move( build.vectors[ i ] ),
                                        std::move( build.groups[ i ].lines ),
                                        build.groups[ i ].lineCount } );
        }
        build.groups.clear();
        build.vectors.clear();
        const auto file = stagingPath( path );
        workers().start( [ path, id, index, file ] {
            QString error;
            QDir().mkpath( QFileInfo( file ).absolutePath() );
            writeVectorIndex( file, *index, &error );
            onServiceThread( [ path, id, index, error ] {
                AiEmbeddings::instance().finishBuild( path, id, index, error );
            } );
        } );
        // Last: a slot may cancel the build, and `build` is not used after this.
        Q_EMIT indexChanged( path );
        return;
    }
    const auto end = std::min( build.groups.size(), done + static_cast<size_t>( BatchSize ) );
    EmbedRequest request;
    for ( auto i = done; i < end; ++i ) {
        request.inputs.append( build.prefixes.document + build.groups[ i ].text );
    }
    QPointer<AiEmbeddings> self( this );
    service.withEmbeddingProvider( [ self, path, id, request ]( std::shared_ptr<AiProvider> provider,
                                                                QString reason ) {
        if ( !self || !self->builds_.contains( path ) || self->builds_[ path ].id != id ) {
            return;
        }
        if ( !provider ) {
            self->failBuild( path, QStringLiteral( "failed" ), reason );
            return;
        }
        // The provider may come late (a key being stored, settings reloaded): the settings and
        // the tab's "never send" are checked again right before the batch goes out.
        if ( const auto refused = sendRefusal( path, self->builds_[ path ].destination );
             !refused.isEmpty() ) {
            self->failBuild( path, QStringLiteral( "failed" ), refused );
            return;
        }
        // The provider is kept alive by the callback until it answers.
        auto cancel = provider->embed( request, [ self, path, id, provider,
                                                  count = request.inputs.size() ](
                                                    const EmbedResult& result ) {
            if ( !self || !self->builds_.contains( path ) || self->builds_[ path ].id != id ) {
                return;
            }
            auto& current = self->builds_[ path ];
            current.cancelCall = {};
            if ( !result.ok ) {
                const bool cancelled = result.error == QLatin1String( "Cancelled." );
                self->failBuild( path,
                                 cancelled ? QStringLiteral( "cancelled" )
                                           : QStringLiteral( "failed" ),
                                 result.error );
                return;
            }
            if ( static_cast<qsizetype>( result.vectors.size() ) != count ) {
                self->failBuild( path, QStringLiteral( "failed" ),
                                 QStringLiteral( "The endpoint returned a wrong number of "
                                                 "embeddings." ) );
                return;
            }
            for ( const auto& vector : result.vectors ) {
                const auto dimension = static_cast<int>( vector.size() );
                if ( current.dimension == 0 ) {
                    current.dimension = dimension;
                }
                auto quantized = quantize( vector );
                if ( dimension != current.dimension || quantized.values.empty() ) {
                    self->failBuild( path, QStringLiteral( "failed" ),
                                     QStringLiteral( "The endpoint returned an empty embedding "
                                                     "or embeddings of different lengths." ) );
                    return;
                }
                current.vectors.push_back( std::move( quantized ) );
            }
            Q_EMIT self->indexChanged( path );
            self->embedNext( path, id );
        } );
        if ( self->builds_.contains( path ) && self->builds_[ path ].id == id ) {
            self->builds_[ path ].cancelCall = cancel;
        }
    } );
}

void AiEmbeddings::finishBuild( const QString& path, quint64 id, std::shared_ptr<VectorIndex> index,
                                const QString& error )
{
    if ( !builds_.contains( path ) || builds_[ path ].id != id ) {
        return;
    }
    const auto staged = stagingPath( path );
    if ( !error.isEmpty() ) {
        QFile::remove( staged );
        failBuild( path, QStringLiteral( "failed" ), error );
        return;
    }
    // Stopped while the file was written: the new index is dropped, the stored one stays.
    if ( *builds_[ path ].cancelled ) {
        QFile::remove( staged );
        failBuild( path, QStringLiteral( "cancelled" ), QStringLiteral( "Cancelled." ) );
        return;
    }
    // The stored index is set aside, not removed, until the new one is in place.
    const auto file = indexPath( path );
    const auto previous = file + QStringLiteral( ".old" );
    QFile::remove( previous );
    const bool hadPrevious = QFile::exists( file ) && QFile::rename( file, previous );
    forgetIndex( path );
    if ( !QFile::rename( staged, file ) ) {
        QFile::remove( staged );
        if ( hadPrevious ) {
            QFile::rename( previous, file );
        }
        failBuild( path, QStringLiteral( "failed" ),
                   QStringLiteral( "The index could not be stored at %1." ).arg( file ) );
        return;
    }
    QFile::remove( previous );
    builds_.remove( path );
    keepLoaded( path, index );
    LOG_INFO << "AI embeddings: index built path=" << path << " texts=" << index->entries.size()
             << " lines=" << index->totalLines << " partial=" << index->partial
             << " buildMs=" << index->buildMs;
    Q_EMIT indexChanged( path );
}

void AiEmbeddings::failBuild( const QString& path, const QString& state, const QString& error )
{
    const auto fileKey = builds_.contains( path ) ? builds_[ path ].fileKey : QString{};
    builds_.remove( path );
    outcomes_.insert( path, { state, error, fileKey } );
    LOG_INFO << "AI embeddings: index build " << state << " path=" << path << " reason=" << error;
    Q_EMIT indexChanged( path );
}

bool AiEmbeddings::cancelBuild( const QString& path )
{
    if ( !builds_.contains( path ) ) {
        return false;
    }
    auto& build = builds_[ path ];
    *build.cancelled = true;
    if ( build.cancelCall ) {
        auto cancel = build.cancelCall;
        cancel(); // answers "Cancelled." through the embed callback
    }
    // Reading stops at its next chunk; a build waiting for its provider stops at the next batch.
    if ( builds_.contains( path ) && builds_[ path ].phase != QLatin1String( "writing" ) ) {
        failBuild( path, QStringLiteral( "cancelled" ), QStringLiteral( "Cancelled." ) );
    }
    return true;
}

bool AiEmbeddings::deleteIndex( const QString& path, QString* error )
{
    if ( builds_.contains( path ) ) {
        if ( error ) {
            *error = buildingError( builds_[ path ].phase );
        }
        return false;
    }
    forgetIndex( path );
    outcomes_.remove( path );
    QFile file( indexPath( path ) );
    const bool removed = !file.exists() || file.remove();
    if ( !removed && error ) {
        *error = file.errorString();
    }
    Q_EMIT indexChanged( path );
    return removed;
}

int AiEmbeddings::deleteAll()
{
    // A running build would write its index again after this: every build stops first (one in
    // its writing phase drops its staged file when the write ends).
    for ( const auto& path : builds_.keys() ) {
        cancelBuild( path );
    }
    int deleted = 0;
    QDir directory( indexDirectory() );
    // Also what an interrupted write left (.vidx.new, .vidx.old, QSaveFile's temporary files).
    const auto files = directory.entryList( { QStringLiteral( "*.vidx*" ) }, QDir::Files );
    for ( const auto& name : files ) {
        if ( directory.remove( name ) && name.endsWith( QLatin1String( ".vidx" ) ) ) {
            ++deleted;
        }
    }
    loaded_.clear();
    headers_.clear();
    outcomes_.clear();
    return deleted;
}

QString AiEmbeddings::startSimilar( const Query& query, QString* error )
{
    const auto fail = [ error ]( const QString& reason ) {
        if ( error ) {
            *error = reason;
        }
        return QString{};
    };
    auto& service = AiService::instance();
    if ( !service.embeddingsEnabled() || service.embeddingDestination().isEmpty() ) {
        return fail( QStringLiteral( "embeddings_disabled" ) );
    }
    // Redaction runs on the GUI thread, so the text is bounded; it is refused rather than cut, as a
    // cut could split a quoted secret and leave its rest unmasked.
    if ( query.text.size() > MaxQueryChars ) {
        return fail( QStringLiteral( "query_too_long" ) );
    }
    const auto text = query.text.trimmed();
    if ( text.isEmpty() ) {
        return fail( QStringLiteral( "text_required" ) );
    }
    if ( service.history().isNeverSend( query.path ) ) {
        return fail( QStringLiteral( "never_send" ) );
    }
    if ( builds_.contains( query.path ) ) {
        return fail( buildingError( builds_[ query.path ].phase ) );
    }
    const auto state = status( query.path, query.fileKey ).value( "state" ).toString();
    if ( state == QLatin1String( "stale" ) ) {
        return fail( QStringLiteral( "index_stale" ) );
    }
    // The header is enough here; the whole index is read, if it is not in memory, on a worker
    // before ranking.
    const auto index = indexHeader( query.path );
    if ( state != QLatin1String( "ready" ) || !index ) {
        return fail( QStringLiteral( "index_missing" ) );
    }

    // The query is sent like the indexed lines: redacted, cut to the same length.
    const Redactor redactor( askSettings().redactionRules );
    QMap<QString, int> redactions;
    const auto sent = redactor.apply( text, &redactions ).left( LineGrouper::MaxTextChars );
    const auto limit = std::clamp( query.limit, 1, MaxLimit );

    HistoryEntry entry;
    entry.kind = kind::Similar;
    entry.id = QUuid::createUuid().toString( QUuid::WithoutBraces );
    entry.createdUtc = QDateTime::currentDateTimeUtc();
    entry.state = QStringLiteral( "running" );
    entry.question = sent;
    entry.scopeKind = scope::Tab;
    entry.tabId = query.tabId;
    entry.tabName = query.tabName;
    entry.sourceId = query.sourceId;
    entry.sourceGeneration = query.sourceGeneration;
    entry.totalLines = index->totalLines;
    entry.bytes = sent.toUtf8().size();
    entry.partial = index->partial;
    entry.partialNote = index->partialNote;
    entry.redactionRules = {};
    for ( const auto& rule : askSettings().redactionRules ) {
        if ( rule.enabled ) {
            entry.redactionRules.append( rule.name );
        }
    }
    entry.redactions = redactions;
    entry.provider = service.embeddingDestination();
    entry.model = index->model;
    const QVariantMap similar{ { "origin", query.origin },
                               { "limit", limit },
                               { "indexTexts", static_cast<int>( index->entryCount ) },
                               { "indexedLines", QVariant::fromValue( index->groupedLines ) },
                               { "partial", index->partial },
                               { "partialNote", index->partialNote },
                               { "hits", QVariantList{} } };
    entry.similar = similar;
    const auto id = entry.id;
    service.history().put( entry );
    service.history().save();
    Q_EMIT service.historyChanged( id );

    Running running;
    running.cancel = [] {};
    running.similar = similar;
    queries_.insert( id, running );
    const auto prefix = embeddingPrefixes( index->model ).query;
    const auto approved = service.embeddingDestination();
    const auto path = query.path;
    QPointer<AiEmbeddings> self( this );
    service.withEmbeddingProvider( [ self, id, prefix, sent, approved, path, index,
                                     limit ]( std::shared_ptr<AiProvider> provider, QString reason ) {
        if ( !self || !self->queries_.contains( id ) ) {
            return;
        }
        auto& ai = AiService::instance();
        if ( provider ) {
            if ( const auto refused = sendRefusal( path, approved ); !refused.isEmpty() ) {
                provider.reset();
                reason = refused;
            }
        }
        if ( !provider ) {
            self->storeQuery( id, QStringLiteral( "failed" ), reason, {}, -1 );
            return;
        }
        if ( const auto* stored = ai.history().find( id ) ) {
            auto updated = *stored;
            updated.local = provider->isLocal();
            ai.history().put( updated );
        }
        self->queries_[ id ].sent.start();
        auto cancel = provider->embed(
            EmbedRequest{ { prefix + sent } },
            [ self, id, provider, path, index, limit ]( const EmbedResult& result ) {
                if ( self ) {
                    self->finishQuery( id, result, path, index, limit );
                }
            } );
        if ( self->queries_.contains( id ) ) {
            self->queries_[ id ].cancel = cancel;
        }
    } );
    return id;
}

void AiEmbeddings::finishQuery( const QString& id, const EmbedResult& result, const QString& path,
                                std::shared_ptr<const VectorIndex> header, int limit )
{
    if ( !queries_.contains( id ) ) {
        return;
    }
    if ( !result.ok || result.vectors.size() != 1 ) {
        const bool cancelled = result.error == QLatin1String( "Cancelled." );
        storeQuery( id, cancelled ? QStringLiteral( "cancelled" ) : QStringLiteral( "failed" ),
                    result.ok ? QStringLiteral( "The endpoint returned no query embedding." )
                              : result.error,
                    {}, result.inputTokens );
        return;
    }
    const auto query = result.vectors.front();
    if ( static_cast<int>( query.size() ) != header->dimension ) {
        storeQuery( id, QStringLiteral( "failed" ),
                    QStringLiteral( "The query embedding has %1 dimensions, the index %2: rebuild "
                                    "the index." )
                        .arg( query.size() )
                        .arg( header->dimension ),
                    {}, result.inputTokens );
        return;
    }
    const auto inputTokens = result.inputTokens;
    // Reading the index (when it is not in memory) and ranking every vector: off the GUI thread.
    queries_[ id ].cancel = [] {};
    const auto file = indexPath( path );
    workers().start( [ id, query, header, path, file, limit, inputTokens ] {
        auto index = header;
        QString error;
        if ( index->entries.size() != index->entryCount ) {
            auto read = readVectorIndex( file, &error );
            // The file must still be the one the query was checked against.
            if ( read && read->sourcePath == path && read->fileKey == header->fileKey
                 && read->builtUtc == header->builtUtc ) {
                index = std::make_shared<const VectorIndex>( std::move( *read ) );
            }
            else {
                index = nullptr;
                if ( error.isEmpty() ) {
                    error = QStringLiteral( "The index changed while it was read: search again." );
                }
            }
        }
        QVariantList hits;
        if ( index ) {
            for ( const auto& hit : rankSimilar( *index, query, limit ) ) {
                hits.append( hitToVariantMap( *index, hit, MaxHitLines ) );
            }
        }
        onServiceThread( [ id, path, index, hits, inputTokens, error ] {
            auto& self = AiEmbeddings::instance();
            if ( index && !self.loaded_.contains( path ) && !self.builds_.contains( path )
                 && self.headers_.value( path ).index
                 && self.headers_.value( path ).index->builtUtc == index->builtUtc ) {
                self.keepLoaded( path, index );
            }
            if ( !self.queries_.contains( id ) ) {
                return;
            }
            if ( !index ) {
                self.storeQuery( id, QStringLiteral( "failed" ), error, {}, inputTokens );
                return;
            }
            auto similar = self.queries_[ id ].similar;
            similar.insert( "hits", hits );
            self.storeQuery( id, QStringLiteral( "completed" ), {}, similar, inputTokens );
        } );
    } );
}

void AiEmbeddings::storeQuery( const QString& id, const QString& state, const QString& error,
                               const QVariantMap& similar, int inputTokens )
{
    const auto running = queries_.take( id );
    auto& service = AiService::instance();
    const auto* stored = service.history().find( id );
    if ( !stored ) {
        return;
    }
    auto entry = *stored;
    entry.state = state;
    entry.error = error;
    if ( !similar.isEmpty() ) {
        entry.similar = similar;
    }
    if ( running.sent.isValid() ) {
        entry.elapsedMs = running.sent.elapsed();
    }
    entry.inputTokens = inputTokens;
    LOG_INFO << "AI similar lines id=" << id << " state=" << state
             << " hits=" << entry.similar.value( "hits" ).toList().size()
             << " elapsedMs=" << entry.elapsedMs;
    service.history().put( entry );
    service.history().save();
    Q_EMIT service.historyChanged( id );
}

bool AiEmbeddings::cancelSimilar( const QString& id )
{
    if ( !queries_.contains( id ) ) {
        return false;
    }
    auto cancel = queries_[ id ].cancel;
    cancel(); // answers "Cancelled." through finishQuery when the call was started
    if ( queries_.contains( id ) ) {
        storeQuery( id, QStringLiteral( "cancelled" ), QStringLiteral( "Cancelled." ), {}, -1 );
    }
    return true;
}

} // namespace cilogg::ai
