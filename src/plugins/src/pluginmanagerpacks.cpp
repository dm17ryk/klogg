// Configuration packs edited in place (docs/plugin-repositories.md 4.6): the local store of each
// pack, updates that merge the edits, and the pack operations of plugin_manage.
#include "pluginmanager.h"

#include "configpack.h"
#include "log.h"
#include "packstore.h"
#include "pluginmanifest.h"
#include "semanticversion.h"
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTemporaryDir>
#include <optional>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <algorithm>
#include <initializer_list>

namespace cilogg::plugins {
namespace {
constexpr int MaxConflictsListed = 3;

std::optional<MergeStrategy> strategyOf( const QVariant& value )
{
    const auto text = value.toString();
    if ( !value.isValid() || text.isEmpty() || text == QLatin1String( "fail" ) ) {
        return MergeStrategy::Fail;
    }
    if ( text == QLatin1String( "keep_mine" ) ) {
        return MergeStrategy::KeepMine;
    }
    if ( text == QLatin1String( "take_theirs" ) ) {
        return MergeStrategy::TakeTheirs;
    }
    return std::nullopt;
}

// True for bytes that are UTF-8 text (they survive a round trip through QString).
bool utf8Text( const QByteArray& bytes )
{
    return QString::fromUtf8( bytes ).toUtf8() == bytes;
}

// The texts of one job's conflicts for the merge window. Jobs are kept (up to 256), so a pack
// with many large conflicting files must not keep hundreds of MiB in them.
constexpr qsizetype MaxConflictTextBytes = 4 * 1024 * 1024;

// The previews document as the store writes it (one member per line) must stay within the 1 MiB
// of a pack file, or the content folder would not load: a minified document just under the limit
// grows when it is written again. Its items stay within the preview limits too, which a merge can
// pass (an edited preview the new version removed, kept beside the version's own) also for a
// disabled pack, whose content is not checked by enabling it. Empty when it fits.
QString previewsTooLarge( const PackFiles& files )
{
    qsizetype previews = 0;
    qsizetype blocks = 0;
    for ( auto file = files.cbegin(); file != files.cend(); ++file ) {
        const auto kind = packcanonical::kindOf( file.key() );
        previews += kind == QLatin1String( "preview" ) ? 1 : 0;
        blocks += kind == QLatin1String( "block" ) ? 1 : 0;
    }
    if ( previews > packcanonical::MaxPackPreviewItems || blocks > packcanonical::MaxPackBlockItems ) {
        return QStringLiteral( "The pack's previews would be more than %1 previews or %2 blocks, "
                               "the most a pack can have." )
            .arg( packcanonical::MaxPackPreviewItems )
            .arg( packcanonical::MaxPackBlockItems );
    }
    return packcanonical::toPreviews( files ).size() > MaxPackFileBytes
               ? QStringLiteral( "The pack's previews are larger than 1 MiB as CILogg writes them "
                                 "(one member per line)." )
               : QString{};
}

// The filters file as the store writes it is one CILogg reads back the same: every filter with
// its id, a name, a pattern and a boolean regex, and nothing else (an edit or a resolution can
// make a filter item anything), within 4,096 filters and the 1 MiB of a pack file. Empty when the
// filters fit; a pack without filter items has nothing to check.
QString filtersInvalid( const PackFiles& files )
{
    PackFiles filters;
    qsizetype count = 0;
    for ( auto file = files.cbegin(); file != files.cend(); ++file ) {
        const auto kind = packcanonical::kindOf( file.key() );
        if ( kind == QLatin1String( "filter" ) || kind == QLatin1String( "filter-order" ) ) {
            filters.insert( file.key(), file.value() );
            count += kind == QLatin1String( "filter" ) ? 1 : 0;
        }
    }
    if ( filters.isEmpty() ) {
        return {};
    }
    if ( count > packcanonical::MaxPackFilterItems ) {
        return QStringLiteral(
                   "The pack would have more than %1 filters, the most a pack can have." )
            .arg( packcanonical::MaxPackFilterItems );
    }
    QString error;
    const auto written = packcanonical::toFilters( filters, &error );
    if ( !error.isEmpty() ) {
        return error;
    }
    if ( written.size() > MaxPackFileBytes ) {
        return QStringLiteral( "The pack's filters are larger than 1 MiB as CILogg writes them." );
    }
    auto readBack = packcanonical::fromFilters( written, &error );
    if ( !error.isEmpty() ) {
        return error;
    }
    // The order lists every filter once, in the order written: compared as the filters only.
    readBack.remove( QStringLiteral( "filters/order.txt" ) );
    filters.remove( QStringLiteral( "filters/order.txt" ) );
    for ( auto filter = filters.cbegin(); filter != filters.cend(); ++filter ) {
        if ( QJsonDocument::fromJson( readBack.value( filter.key() ) )
             != QJsonDocument::fromJson( filter.value() ) ) {
            return QStringLiteral(
                       "The pack's filter \"%1\" needs exactly an id, a name, a pattern "
                       "(filter) and regex true or false." )
                .arg( packcanonical::itemOf( filter.key() ).left( 64 ) );
        }
    }
    return {};
}

// The highlighters file as the store writes it is one CILogg reads back: every set's text parses
// with its own id, within 4,096 sets of 4,096 rules and the 1 MiB of a pack file. Empty when the
// sets fit; a pack without highlighter sets has nothing to check.
QString highlightsInvalid( const PackFiles& files )
{
    PackFiles sets;
    qsizetype count = 0;
    for ( auto file = files.cbegin(); file != files.cend(); ++file ) {
        const auto kind = packcanonical::kindOf( file.key() );
        if ( kind == QLatin1String( "highlight" ) || kind == QLatin1String( "highlight-order" ) ) {
            sets.insert( file.key(), file.value() );
            count += kind == QLatin1String( "highlight" ) ? 1 : 0;
        }
    }
    if ( sets.isEmpty() ) {
        return {};
    }
    if ( count > packcanonical::MaxPackHighlightSets ) {
        return QStringLiteral( "The pack would have more than %1 highlighter sets, the most a pack "
                               "can have." )
            .arg( packcanonical::MaxPackHighlightSets );
    }
    QString error;
    const auto written = packcanonical::toHighlights( sets, &error );
    if ( !error.isEmpty() ) {
        return error;
    }
    if ( written.size() > MaxPackFileBytes ) {
        return QStringLiteral(
            "The pack's highlighters are larger than 1 MiB as CILogg writes them." );
    }
    const auto readBack = packcanonical::fromHighlights( written, &error );
    if ( !error.isEmpty() ) {
        return error;
    }
    // Every set reads back as it is (as for filters): a value the highlighters file cannot hold
    // would change on the way to the content folder.
    for ( auto set = sets.cbegin(); set != sets.cend(); ++set ) {
        if ( packcanonical::kindOf( set.key() ) == QLatin1String( "highlight" )
             && readBack.value( set.key() )
                    != packcanonical::canonicalHighlightSet( set.value() ) ) {
            return QStringLiteral( "The pack's highlighter set \"%1\" would change when CILogg "
                                   "writes it to the highlighters file." )
                .arg( packcanonical::itemOf( set.key() ).left( 64 ) );
        }
    }
    return {};
}

// The actions file as the store writes it is one CILogg reads back the same: every action and
// response with its id (its store path's) and a name, every response running actions of the pack,
// within 4,096 of each and the 1 MiB of a pack file. Empty when they fit; a pack without actions
// and responses has nothing to check.
QString actionsInvalid( const PackFiles& files )
{
    PackFiles items;
    qsizetype actions = 0;
    qsizetype responses = 0;
    for ( auto file = files.cbegin(); file != files.cend(); ++file ) {
        const auto kind = packcanonical::kindOf( file.key() );
        if ( kind == QLatin1String( "action" ) || kind == QLatin1String( "action-order" )
             || kind == QLatin1String( "response" ) || kind == QLatin1String( "response-order" ) ) {
            items.insert( file.key(), file.value() );
            actions += kind == QLatin1String( "action" ) ? 1 : 0;
            responses += kind == QLatin1String( "response" ) ? 1 : 0;
        }
    }
    if ( items.isEmpty() ) {
        return {};
    }
    if ( actions > packcanonical::MaxPackActionItems
         || responses > packcanonical::MaxPackResponseItems ) {
        return QStringLiteral( "The pack would have more than %1 actions or %2 responses, the most "
                               "a pack can have." )
            .arg( packcanonical::MaxPackActionItems )
            .arg( packcanonical::MaxPackResponseItems );
    }
    QString error;
    const auto written = packcanonical::toActions( items, &error );
    if ( !error.isEmpty() ) {
        return error;
    }
    if ( written.size() > MaxPackFileBytes ) {
        return QStringLiteral( "The pack's actions are larger than 1 MiB as CILogg writes them." );
    }
    const auto readBack = packcanonical::fromActions( written, &error );
    if ( !error.isEmpty() ) {
        return error;
    }
    // Every item reads back as it is (as for filters): an "order" of its own, which the list order
    // replaces, would change on the way to the content folder.
    for ( auto item = items.cbegin(); item != items.cend(); ++item ) {
        const auto kind = packcanonical::kindOf( item.key() );
        if ( ( kind == QLatin1String( "action" ) || kind == QLatin1String( "response" ) )
             && QJsonDocument::fromJson( readBack.value( item.key() ) )
                    != QJsonDocument::fromJson( item.value() ) ) {
            return QStringLiteral( "The pack's %1 %2 would change when CILogg writes it to the "
                                   "actions file (the order is the order file's, not an item's)." )
                .arg( kind, packcanonical::itemOf( item.key() ).left( 64 ) );
        }
    }
    return {};
}

// What a merge result, an edit or a reset must keep for the content folder to load: the previews
// within their limits, and the filters, highlighter sets, actions and responses as CILogg reads
// them. Empty when it does.
QString contentInvalid( const PackFiles& files )
{
    for ( const auto& check :
          { previewsTooLarge, filtersInvalid, highlightsInvalid, actionsInvalid } ) {
        if ( const auto error = check( files ); !error.isEmpty() ) {
            return error;
        }
    }
    return {};
}

// A Lua or Python file the manifest lists, a highlighter set (its rules one per line), or the
// preview, filter, highlighter set, action or response order: merged as text.
bool textKind( const QString& kind )
{
    return kind == QLatin1String( "file" ) || kind == QLatin1String( "order" )
           || kind == QLatin1String( "filter-order" ) || kind == QLatin1String( "highlight" )
           || kind == QLatin1String( "highlight-order" ) || kind == QLatin1String( "action-order" )
           || kind == QLatin1String( "response-order" );
}

// An action or an automatic response: known by its id, a number.
bool actionKind( const QString& kind )
{
    return kind == QLatin1String( "action" ) || kind == QLatin1String( "response" );
}

// E16d: the pack-relative file a store path is written to: the previews, filters, highlighters or
// actions document it belongs to, or the Lua or Python file itself.
QString documentOf( const QString& storePath, const PackContent& content )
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

// The files under `folder` (relative path -> bytes).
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

// Export Changes (design 4.8, decided by Dmitry on 2026-11-29): the local changes as a unified
// diff of the pack folder that `git apply` takes in the pack's source folder. The "before" side is
// the installed package's files byte for byte, so the patch applies to the files the maintainer
// published; a document or file with local edits is written as CILogg writes the content folder,
// every other file stays as it is.
QString changesPatch( const QString& installedFolder, const QJsonObject& manifest,
                      const PackStore& store, QByteArray* patch, int* changedFiles )
{
    PackContent content;
    if ( const auto invalid = validatePackManifest( manifest, &content ); !invalid.isEmpty() ) {
        return invalid;
    }
    QSet<QString> edited;
    for ( const auto& storePath : store.localEdits() ) {
        const auto document = documentOf( storePath, content );
        if ( !document.isEmpty() ) {
            edited.insert( QDir::cleanPath( document ) );
        }
    }
    QTemporaryDir directory;
    if ( !directory.isValid() ) {
        return QStringLiteral( "Cannot create a temporary folder." );
    }
    const auto current = directory.filePath( QStringLiteral( "current" ) );
    if ( const auto error = PackStore::writeFolder( current, store.files(), manifest );
         !error.isEmpty() ) {
        return error;
    }
    const auto before = folderFiles( installedFolder );
    const auto written = folderFiles( current );
    auto paths = before.keys() + written.keys();
    paths.removeDuplicates();
    paths.sort();
    *changedFiles = 0;
    for ( const auto& path : paths ) {
        const auto old = before.contains( path ) ? std::optional<QByteArray>( before.value( path ) )
                                                 : std::nullopt;
        const auto now = !edited.contains( path ) ? old
                         : written.contains( path ) ? std::optional<QByteArray>( written.value( path ) )
                                                    : std::nullopt;
        const auto diff = PackStore::unifiedDiff( path, old, now );
        if ( !diff.isEmpty() ) {
            patch->append( diff );
            ++*changedFiles;
        }
    }
    return {};
}

// pack_changes (View Changes) and pack_export_changes (Export Changes), design 4.8. `listing` is
// the pack_files listing.
Result packChanges( const QString& operation, const QString& id, const Manifest& manifest,
                    const PackStore& store, const QVariantMap& options, const QVariantList& listing )
{
    QByteArray patch;
    int changedFiles = 0;
    if ( const auto error = changesPatch( manifest.directory, manifest.json, store, &patch,
                                          &changedFiles );
         !error.isEmpty() ) {
        return { error, {} };
    }
    if ( operation == QLatin1String( "pack_changes" ) ) {
        // Each changed item in the store's form (one member or rule per line), so the diff shows
        // the fields and lines that changed; and the patch Export Changes writes.
        const auto current = store.files();
        const auto base = store.upstreamFiles();
        QVariantList files;
        for ( const auto& entry : listing ) {
            auto file = entry.toMap();
            if ( file.value( "state" ) == QLatin1String( "pack" ) ) {
                continue;
            }
            const auto storePath = file.value( "path" ).toString();
            const auto before = base.contains( storePath )
                                    ? std::optional<QByteArray>( base.value( storePath ) )
                                    : std::nullopt;
            const auto after = current.contains( storePath )
                                   ? std::optional<QByteArray>( current.value( storePath ) )
                                   : std::nullopt;
            file.insert( "diff", QString::fromUtf8( PackStore::unifiedDiff( storePath, before, after ) ) );
            files.append( file );
        }
        return { {},
                 { { "plugin", id },
                   { "version", manifest.json.value( "version" ).toString() },
                   { "files", files },
                   { "patch", QString::fromUtf8( patch ) },
                   { "patchFiles", changedFiles } } };
    }

    const auto as = options.value( "as", QStringLiteral( "patch" ) ).toString();
    if ( as != QLatin1String( "patch" ) && as != QLatin1String( "pack" ) ) {
        return { "as is patch or pack.", {} };
    }
    if ( options.contains( "version" ) && as != QLatin1String( "pack" ) ) {
        return { "version applies to as: pack.", {} };
    }
    if ( store.localEdits().isEmpty() ) {
        return { "The pack has no local changes to export.", {} };
    }
    const auto output = options.value( "output" ).toString();
    bool isFile = false;
    if ( as == QLatin1String( "patch" ) ) {
        const auto suffix = output.endsWith( QStringLiteral( ".diff" ), Qt::CaseInsensitive )
                                ? QStringLiteral( ".diff" )
                                : QStringLiteral( ".patch" );
        if ( const auto refused = PackStore::checkOutput( output, suffix, false, &isFile );
             !refused.isEmpty() ) {
            return { refused, {} };
        }
        QDir().mkpath( QFileInfo( output ).absolutePath() );
        QSaveFile file( output );
        if ( !file.open( QIODevice::WriteOnly ) || file.write( patch ) != patch.size()
             || !file.commit() ) {
            return { QStringLiteral( "Cannot write %1: %2" )
                         .arg( QDir::toNativeSeparators( output ), file.errorString() ),
                     {} };
        }
        LOG_INFO << "Pack changes exported id=" << id.toStdString() << " files=" << changedFiles
                 << " to " << output.toStdString();
        return { {},
                 { { "plugin", id },
                   { "path", QDir::toNativeSeparators( output ) },
                   { "format", "patch" },
                   { "patchFiles", changedFiles },
                   { "localEdits", static_cast<int>( store.localEdits().size() ) } } };
    }

    // The pack itself with the local edits and a raised version.
    const auto installed = manifest.json.value( "version" ).toString();
    const auto version = options.value( "version", raisedPatchVersion( installed ) ).toString();
    const auto order = compareSemanticVersions( version, installed );
    if ( !isSemanticVersion( version ) || !order || *order <= 0 ) {
        return { QStringLiteral( "version must be a Semantic Versioning version higher than the "
                                 "installed %1." )
                     .arg( installed ),
                 {} };
    }
    if ( const auto refused = PackStore::checkOutput( output, QStringLiteral( ".zip" ), true, &isFile );
         !refused.isEmpty() ) {
        return { refused, {} };
    }
    auto raised = manifest.json;
    raised.insert( "version", version );
    const auto parent = QFileInfo( output ).absolutePath();
    QDir().mkpath( parent );
    QTemporaryDir staging( QDir( parent ).filePath( QStringLiteral( ".cilogg-export-XXXXXX" ) ) );
    if ( !staging.isValid() ) {
        return { QStringLiteral( "Cannot write in %1." ).arg( QDir::toNativeSeparators( parent ) ), {} };
    }
    const auto staged = staging.filePath( QStringLiteral( "pack" ) );
    if ( const auto error = PackStore::writeFolder( staged, store.files(), raised ); !error.isEmpty() ) {
        return { error, {} };
    }
    if ( const auto checked = Manifest::read( staged ); !checked.error.isEmpty() ) {
        return { QStringLiteral( "The written pack does not install: %1" ).arg( checked.error ), {} };
    }
    if ( const auto error = PackStore::writeOutput( staged, output, isFile ); !error.isEmpty() ) {
        return { error, {} };
    }
    LOG_INFO << "Pack exported with its changes id=" << id.toStdString() << " version="
             << version.toStdString() << " to " << output.toStdString();
    return { {},
             { { "plugin", id },
               { "path", QDir::toNativeSeparators( output ) },
               { "format", isFile ? "zip" : "folder" },
               { "version", version } } };
}

// The member that is a structured item's identity and file name: the id of a filter, an action or
// a response, else the name.
QString identityField( const QString& kind )
{
    return kind == QLatin1String( "filter" ) || actionKind( kind ) ? QStringLiteral( "id" )
                                                                   : QStringLiteral( "name" );
}

// An item's identity as its store path spells it: an action's or a response's id is a whole number
// ("7"; never "7" as text or 7.5), the others are text.
QString identityText( const QString& kind, const QJsonValue& value )
{
    return actionKind( kind ) ? packcanonical::itemIdText( value ) : value.toString();
}

// How many conflicts a job lists: a preview of 1 MiB can conflict in thousands of fields.
constexpr qsizetype MaxFieldConflictsPerItem = 32;
constexpr qsizetype MaxConflictEntries = 1024;

// A field path (packmerge::fieldPath) a field resolution may name: packmerge::withField walks it
// level by level, so a path of thousands of segments from automation would cost quadratic time and
// a deep recursion. A conflict on a field past this is listed as a whole-item conflict.
constexpr qsizetype MaxFieldPathChars = 4096;
constexpr qsizetype MaxFieldPathSegments = 128;

// Every segment names a field, too: an empty one ("/x", "options/" for a key "", "@") would
// address a member with an empty name, which a resolution cannot name unambiguously.
bool fieldPathFits( const QString& field )
{
    if ( field.size() > MaxFieldPathChars || field.count( '/' ) >= MaxFieldPathSegments ) {
        return false;
    }
    const auto parts = field.split( '/' );
    return std::none_of( parts.cbegin(), parts.cend(), []( const QString& part ) {
        return part.isEmpty() || part == QLatin1String( "@" );
    } );
}

// The conflicts and conflicting items of a merge for its job result, bounded in number and size.
// An item with more conflicting fields than MaxFieldConflictsPerItem, or once the list holds
// MaxConflictEntries, is listed as one whole-item conflict (field ""), which a whole-item
// resolution settles. Texts go there for the merge window within `budget` bytes: previews and
// blocks first (a previews document is at most 1 MiB a side), then files, each file's sides once
// (in `items`; its conflict keeps the base). An item past the budget is listed with `omitted` and
// no texts, and is resolved as a whole side (take), like a file that is not UTF-8.
void conflictPayload( const QVector<PackConflict>& found, const PackFiles& base,
                      const PackFiles& mine, const PackFiles& theirs, qsizetype budget,
                      QVariantList* conflicts, QVariantMap* items )
{
    QStringList order;
    QHash<QString, QVector<const PackConflict*>> byItem;
    for ( const auto& conflict : found ) {
        if ( !byItem.contains( conflict.path ) ) {
            order.append( conflict.path );
        }
        byItem[ conflict.path ].append( &conflict );
    }
    QSet<QString> whole;
    qsizetype entries = 0;
    for ( const auto& path : order ) {
        const auto& list = byItem.value( path );
        const auto count = list.size();
        // A conflict of the whole item (one with more conflicting fields than the merge keeps, or
        // deleted on one side) or on a field too deep to resolve: the item is listed whole.
        const bool asWhole = std::any_of( list.cbegin(), list.cend(), []( const PackConflict* conflict ) {
            return conflict->field.isEmpty() || !fieldPathFits( conflict->field );
        } );
        const bool collapse = !textKind( list.first()->kind )
                              && ( count > MaxFieldConflictsPerItem || entries + count > MaxConflictEntries
                                   || asWhole );
        if ( collapse ) {
            whole.insert( path );
        }
        entries += collapse ? 1 : count;
    }
    // The bytes an item's conflicts and its whole sides add to the job.
    const auto cost = [ & ]( const QString& path ) {
        qsizetype bytes = mine.value( path ).size() + theirs.value( path ).size();
        const auto& list = byItem.value( path );
        // A file, or an item listed whole: its sides are in `items` once, its conflict has the base.
        if ( textKind( list.first()->kind ) || whole.contains( path ) ) {
            return bytes + base.value( path ).size();
        }
        for ( const auto* conflict : list ) {
            bytes += conflict->base.size() + conflict->mine.size() + conflict->theirs.size();
        }
        return bytes;
    };
    QSet<QString> shown;
    for ( const bool text : { false, true } ) {
        for ( const auto& path : order ) {
            if ( textKind( byItem.value( path ).first()->kind ) != text ) {
                continue;
            }
            const auto yours = mine.value( path );
            const auto shipped = theirs.value( path );
            QVariantMap item{ { "inMine", mine.contains( path ) },
                              { "inTheirs", theirs.contains( path ) },
                              // Not UTF-8: shown, but resolved only with `take`.
                              { "utf8", utf8Text( yours ) && utf8Text( shipped )
                                            && utf8Text( base.value( path ) ) } };
            if ( const auto bytes = cost( path ); bytes <= budget ) {
                budget -= bytes;
                shown.insert( path );
                item.insert( "mine", QString::fromUtf8( yours ) );
                item.insert( "theirs", QString::fromUtf8( shipped ) );
            }
            else {
                item.insert( "omitted", true );
            }
            items->insert( path, item );
        }
    }
    for ( const auto& path : order ) {
        const auto& list = byItem.value( path );
        if ( whole.contains( path ) ) {
            QVariantMap info{ { "path", path },
                              { "kind", list.first()->kind },
                              { "item", list.first()->item },
                              { "field", QString{} } };
            if ( shown.contains( path ) ) {
                info.insert( "base", QString::fromUtf8( base.value( path ) ) ); // sides: `items`
            }
            conflicts->append( info );
            continue;
        }
        for ( const auto* conflict : list ) {
            QVariantMap info{ { "path", conflict->path },
                              { "kind", conflict->kind },
                              { "item", conflict->item },
                              { "field", conflict->field } };
            if ( shown.contains( path ) ) {
                info.insert( "base", QString::fromUtf8( conflict->base ) );
                if ( !textKind( conflict->kind ) ) {
                    info.insert( "mine", QString::fromUtf8( conflict->mine ) );
                    info.insert( "theirs", QString::fromUtf8( conflict->theirs ) );
                }
            }
            conflicts->append( info );
        }
    }
}

// A resolution chosen in the merge window, or given by automation: {path, take} (a whole side)
// for any item, {path, field, value} or {path, field, remove: true} for a structured item, and
// {path, text} for a file or the preview order. Only items of the pack (`known`: installed,
// edited or new version) in their canonical spelling can be resolved. Returns false when it
// cannot be applied.
bool applyResolution( PackFiles* merged, const QVariantMap& resolution, const QSet<QString>& known,
                      const PackFiles& base, const PackFiles& mine, const PackFiles& theirs )
{
    const auto path = resolution.value( "path" ).toString();
    const auto kind = packcanonical::kindOf( path );
    // The previews settings are the pack's, never edited: an update takes the new version's, so no
    // resolution names them.
    if ( kind.isEmpty() || kind == QLatin1String( "meta" ) || !known.contains( path )
         || !packcanonical::isCanonical( path ) ) {
        return false;
    }
    const bool remove = resolution.value( "remove" ).toBool();
    // A whole side, byte for byte (any encoding): a file, the preview order, or a preview or
    // block as a whole (one too large to show its fields in the merge window).
    const auto take = resolution.value( "take" ).toString();
    if ( take == QLatin1String( "mine" ) || take == QLatin1String( "theirs" ) ) {
        const auto& side = take == QLatin1String( "mine" ) ? mine : theirs;
        if ( side.contains( path ) ) {
            merged->insert( path, side.value( path ) );
        }
        else {
            merged->remove( path );
        }
        return true;
    }
    if ( textKind( kind ) ) {
        // The new version's manifest lists the files it has (followManifest puts a listed one
        // back) and an order is edited, never deleted: a removal could not be honoured.
        if ( remove || !resolution.contains( "text" ) ) {
            return false;
        }
        // Merged text is UTF-8: a file in another encoding on any side (the base too, as the job
        // says with `utf8`) is resolved by `take` only, or its bytes would change.
        if ( !utf8Text( mine.value( path ) ) || !utf8Text( theirs.value( path ) )
             || !utf8Text( base.value( path ) ) ) {
            return false;
        }
        const auto text = resolution.value( "text" ).toString().toUtf8();
        // A resolved file has no conflict markers left.
        if ( text.contains( "\n<<<<<<< " ) || text.startsWith( "<<<<<<< " ) ) {
            return false;
        }
        // A highlighter set is stored as CILogg writes it (canonical lines); one that does not read
        // is kept as given, and the merge result's check names what is wrong with it.
        const auto canonical = kind == QLatin1String( "highlight" )
                                   ? packcanonical::canonicalHighlightSet( text )
                                   : QByteArray{};
        merged->insert( path, canonical.isEmpty() ? text : canonical );
        return true;
    }
    const auto field = resolution.value( "field" ).toString();
    const auto current = QJsonDocument::fromJson( merged->value( path ) ).object();
    std::optional<QJsonValue> value;
    if ( !remove ) {
        if ( !resolution.contains( "value" ) ) {
            return false;
        }
        value = QJsonValue::fromVariant( resolution.value( "value" ) );
    }
    const auto identity = identityField( kind );
    if ( field.isEmpty() ) {
        // A whole preview or block keeps the name its path stands for, a whole filter, action or
        // response its id.
        if ( value && value->isObject()
             && identityText( kind, value->toObject().value( identity ) )
                    == packcanonical::itemOf( path ) ) {
            merged->insert( path, packcanonical::itemBytes( value->toObject() ) );
        }
        else if ( !value ) {
            merged->remove( path );
        }
        else {
            return false;
        }
        return true;
    }
    // The name (a filter's id) is the item's identity: a field resolution never changes it (nor
    // anything under it, which would make it an object), nor brings back an item the merge result
    // does not have (it would have no identity); a whole-item resolution does.
    const bool nameField = field == identity || field.startsWith( identity + '/' );
    if ( nameField || !fieldPathFits( field ) || !merged->contains( path ) ) {
        return false;
    }
    // The field's parent is in the item, and is an object for a member or an array for an element
    // (`@name`): a path through a text field, set or removed, would replace that field.
    const auto split = field.lastIndexOf( '/' );
    const auto parentPath = split < 0 ? QString{} : field.left( split );
    const auto parent = parentPath.isEmpty() ? std::optional<QJsonValue>( current )
                                             : packmerge::field( current, parentPath );
    const bool element = field.mid( split + 1 ).startsWith( '@' );
    if ( !parent || ( element ? !parent->isArray() : !parent->isObject() ) ) {
        return false;
    }
    const auto changed = packmerge::withField( current, field, value );
    // The item stays an object with its name, and the field reads back as the value chosen (or
    // is gone): a path that does not fit the item's structure (an element of an object, the item
    // itself as an array) would rewrite more than that field.
    const auto readBack = changed.isObject() ? packmerge::field( changed, field ) : std::nullopt;
    if ( !changed.isObject() || changed.toObject().value( identity ) != current.value( identity )
         || readBack.has_value() != value.has_value() || ( value && *readBack != *value ) ) {
        return false;
    }
    merged->insert( path, packcanonical::itemBytes( changed.toObject() ) );
    return true;
}

// Whether a manifest has a previews document: without one a pack's previews and blocks never
// reach its content folder.
bool hasPreviewsDocument( const QJsonObject& manifest )
{
    PackContent content;
    return validatePackManifest( manifest, &content ).isEmpty() && !content.previews.isEmpty();
}

// A store item of the previews document: a preview, a block, the preview order or its settings.
bool previewsKind( const QString& kind )
{
    return kind == QLatin1String( "preview" ) || kind == QLatin1String( "block" )
           || kind == QLatin1String( "order" ) || kind == QLatin1String( "meta" );
}

// Whether a manifest has a filters file: without one a pack's filters never reach its content
// folder.
bool hasFiltersDocument( const QJsonObject& manifest )
{
    PackContent content;
    return validatePackManifest( manifest, &content ).isEmpty() && !content.filters.isEmpty();
}

// A store item of the filters file: a filter or the filter order.
bool filtersKind( const QString& kind )
{
    return kind == QLatin1String( "filter" ) || kind == QLatin1String( "filter-order" );
}

// A store item of the highlighters file: a highlighter set or the set order.
bool highlightsKind( const QString& kind )
{
    return kind == QLatin1String( "highlight" ) || kind == QLatin1String( "highlight-order" );
}

// A store item of the actions file: an action, a response or one of their orders.
bool actionsKind( const QString& kind )
{
    return actionKind( kind ) || kind == QLatin1String( "action-order" )
           || kind == QLatin1String( "response-order" );
}

// The documents a version's manifest has, which decide which store items go with it.
struct Documents {
    QStringList listed; // its files
    bool previews = false;
    bool filters = false;
    bool highlights = false;
    bool actions = false;
};

Documents documentsOf( const QJsonObject& manifest )
{
    PackContent content;
    const bool valid = validatePackManifest( manifest, &content ).isEmpty();
    return { packcanonical::listedFiles( manifest ), hasPreviewsDocument( manifest ),
             hasFiltersDocument( manifest ), valid && !content.highlights.isEmpty(),
             valid && !content.actions.isEmpty() };
}

// Whether a store item goes with a version whose manifest has `documents`: a file it no longer
// lists, or anything of a previews document, filters, highlighters or actions file it no longer
// has.
bool goneWith( const QString& storePath, const Documents& documents )
{
    const auto kind = packcanonical::kindOf( storePath );
    return ( kind == QLatin1String( "file" ) && !documents.listed.contains( storePath ) )
           || ( !documents.previews && previewsKind( kind ) )
           || ( !documents.filters && filtersKind( kind ) )
           || ( !documents.highlights && highlightsKind( kind ) )
           || ( !documents.actions && actionsKind( kind ) );
}

// The files of a merge result are exactly those the new version's manifest lists: a file it
// dropped goes (also when kept by keep_mine), and so do the previews and blocks of a version
// without a previews document and the filters of one without a filters file; a listed file is
// never missing.
void followManifest( PackFiles* merged, const PackFiles& shipped, const QJsonObject& manifest )
{
    const auto documents = documentsOf( manifest );
    const auto& listed = documents.listed;
    for ( auto it = merged->begin(); it != merged->end(); ) {
        it = goneWith( it.key(), documents ) ? merged->erase( it ) : std::next( it );
    }
    for ( const auto& path : listed ) {
        if ( !merged->contains( path ) ) {
            merged->insert( path, shipped.value( path ) );
        }
    }
}
} // namespace

QString PluginManager::packStoreRoot() const
{
    return QDir( dataRoot_ ).filePath( "pack-store" );
}

QString PluginManager::packContentDirectory( const QString& pluginId ) const
{
    // The effective content wherever its folder is, also while the repository does not open
    // (another program holds a file of it): the installed folder only when there is none, or
    // while it may hold what an unfinished update wrote (its journal not acted on yet).
    const auto content = PackStore( packStoreRoot(), pluginId ).contentDirectory();
    return content.isEmpty() || packContentPending( pluginId ) ? pluginDirectory( pluginId ) : content;
}

bool PluginManager::packContentPending( const QString& id ) const
{
    return PackStore( packStoreRoot(), id ).contentFromUnfinishedUpdate()
           && !settledJournals_.contains( id );
}

QString PluginManager::packRevision( const QString& pluginId ) const
{
    // What the content folder holds (not the store's tip): an edit whose files could not be
    // written yet keeps the folder, and its repair later changes this, so what loads follows it.
    return PackStore( packStoreRoot(), pluginId ).contentRevision();
}

QString PluginManager::ensurePackStore( const QString& id, const Manifest& installed,
                                        bool create ) const
{
    PackStore store( packStoreRoot(), id );
    // An install or update whose journal is still there: it finished (the package folder holds
    // what the store's `upstream` holds) or stopped part-way (CILogg ended in the middle), and
    // then the store is put back to the installed version first.
    if ( store.hasJournal() ) {
        QString readError;
        const auto installedFiles
            = packcanonical::fromPackFolder( installed.json, installed.directory, &readError );
        if ( !readError.isEmpty() ) {
            return QStringLiteral( "The pack's installed folder cannot be read to finish an update "
                                   "that stopped part-way: %1" )
                .arg( readError );
        }
        if ( const auto error = store.recoverInterruptedUpdate( &installedFiles, installed.json );
             !error.isEmpty() ) {
            return error;
        }
        // Settled, but a journal that could not be removed stays: the content folder is current
        // all the same, so the pack loads it.
        if ( store.hasJournal() ) {
            settledJournals_.insert( id );
        }
        else {
            settledJournals_.remove( id );
        }
    }
    // A store that is there but does not open now (another program holds a file of it) is not a
    // missing one: nothing is done with it until it opens, or its edits could be lost.
    if ( store.hasRepository() && !store.exists() && !store.damaged() ) {
        return QStringLiteral( "The pack's store cannot be opened now (another program may be "
                               "using it). Try again." );
    }
    // A content folder without its repository (moved, or deleted by hand) still holds the
    // edits: that is rebuilt like a damaged store, never replaced by the installed version.
    const bool damaged
        = store.damaged() || ( !store.hasRepository() && !store.contentDirectory().isEmpty() );
    if ( !damaged && store.exists() ) {
        // A content folder lost or left behind after its commit is written again.
        return store.repairContent();
    }
    if ( !damaged && !create ) {
        return {};
    }
    QString error;
    const auto files = packcanonical::fromPackFolder( installed.json, installed.directory, &error );
    if ( error.isEmpty() ) {
        error = damaged ? store.rebuild( files, installed.json, installed.version )
                        : store.install( files, installed.json, installed.version,
                                         QStringLiteral( "the installed folder" ) );
    }
    if ( !error.isEmpty() ) {
        LOG_WARNING << "Pack store not usable id=" << id.toStdString() << " damaged=" << damaged;
    }
    return error;
}

QString PluginManager::preparePackInstall( const StagedPlugin& staged, const QVariantMap& context,
                                           PackFiles* shipped, std::optional<PackFiles>* merged,
                                           QVariantMap* result ) const
{
    QString error;
    *shipped = packcanonical::fromPackFolder( staged.manifest.json, staged.manifest.directory,
                                              &error );
    if ( error.isEmpty() ) {
        error = contentInvalid( *shipped );
    }
    if ( !error.isEmpty() ) {
        return error;
    }
    // A damaged store is rebuilt first, so the update still merges with the local edits.
    const auto installed = entries_.find( staged.manifest.id );
    const bool packInstalled = installed != entries_.end()
                               && isConfigPack( installed->second->manifest.json )
                               && installed->second->manifest.valid();
    if ( packInstalled ) {
        error = ensurePackStore( staged.manifest.id, installed->second->manifest, false );
        if ( !error.isEmpty() ) {
            return QStringLiteral( "The pack's local store is not usable, so the installed version "
                                   "stays: %1" )
                .arg( error );
        }
    }
    PackStore store( packStoreRoot(), staged.manifest.id );
    // A store without its pack is a first install that stopped part-way (its journal removes it)
    // or what an earlier removal could not delete: that is set aside, so its edits do not come
    // back into a new install.
    if ( !packInstalled ) {
        if ( const auto interrupted = store.recoverInterruptedUpdate(); !interrupted.isEmpty() ) {
            return interrupted;
        }
    }
    if ( !packInstalled && ( store.hasRepository() || !store.contentDirectory().isEmpty() ) ) {
        if ( const auto aside = store.setAside(); !aside.isEmpty() ) {
            return aside;
        }
    }
    if ( !store.exists() ) {
        // A first install merges nothing: choices made for a merge are not ignored but refused
        // (given at all, an empty list too).
        if ( context.contains( "resolutions" ) || context.contains( "revision" ) ) {
            return QStringLiteral( "The pack has no local edits to merge, so the resolutions and "
                                   "revision of a merge do not apply. Install it without them." );
        }
        return {};
    }
    PackFiles mergedFiles;
    if ( const auto failed = mergePackEdits( store, *shipped, staged.manifest.json, context, false,
                                             &mergedFiles, result );
         !failed.isEmpty() ) {
        return failed;
    }
    *merged = std::move( mergedFiles );
    return {};
}

QString PluginManager::mergePackEdits( const PackStore& store, const PackFiles& incoming,
                                       const QJsonObject& incomingManifest,
                                       const QVariantMap& context, bool proposal,
                                       PackFiles* merged, QVariantMap* result ) const
{
    const auto* shipped = &incoming;
    const auto strategy = strategyOf( context.value( "strategy" ) ).value_or( MergeStrategy::Fail );
    auto plan = store.planUpdate( *shipped, strategy );
    if ( !plan.error.isEmpty() ) {
        return plan.error;
    }
    const auto mine = store.files();
    const auto base = store.upstreamFiles();
    QSet<QString> known;
    for ( const auto* side :
          std::initializer_list<const PackFiles*>{ &plan.merged, shipped, &mine, &base } ) {
        for ( auto it = side->cbegin(); it != side->cend(); ++it ) {
            known.insert( it.key() );
        }
    }
    // A file the new version's manifest no longer lists goes whatever was edited, and so does
    // anything of a previews document or filters file it no longer has: no conflict. The previews
    // settings (meta.json: version, $schema, ...) are the pack's, never edited: the new version's
    // are taken.
    const auto documents = documentsOf( incomingManifest );
    plan.conflicts.erase( std::remove_if( plan.conflicts.begin(), plan.conflicts.end(),
                                          [ &documents ]( const PackConflict& conflict ) {
                                              return goneWith( conflict.path, documents )
                                                     || conflict.kind == QLatin1String( "meta" );
                                          } ),
                          plan.conflicts.end() );
    for ( auto it = plan.merged.begin(); it != plan.merged.end(); ) {
        it = packcanonical::kindOf( it.key() ) == QLatin1String( "meta" ) ? plan.merged.erase( it )
                                                                         : std::next( it );
    }
    for ( auto it = shipped->cbegin(); it != shipped->cend(); ++it ) {
        if ( packcanonical::kindOf( it.key() ) == QLatin1String( "meta" ) ) {
            plan.merged.insert( it.key(), it.value() );
        }
    }
    // Resolutions from the merge window (or automation) settle conflicts one by one. They were
    // chosen for the edits as they were then (`revision`, the `local` commit the merge was shown
    // for): after another edit they could overwrite it, so they are dropped and the merge is
    // asked for again.
    // Both sides of the merge: the edits (the `local` commit) and the version being installed (its
    // files and manifest), so choices made for another package, a local folder changed meanwhile
    // for one, are not applied either.
    QCryptographicHash incomingHash( QCryptographicHash::Sha256 );
    for ( auto it = shipped->cbegin(); it != shipped->cend(); ++it ) {
        incomingHash.addData( it.key().toUtf8() + '\n' + QByteArray::number( it.value().size() ) + '\n' );
        incomingHash.addData( it.value() );
    }
    incomingHash.addData( QJsonDocument( incomingManifest ).toJson( QJsonDocument::Compact ) );
    const auto revision = QStringLiteral( "%1:%2" ).arg(
        store.localTip(), QString::fromLatin1( incomingHash.result().toHex().left( 24 ) ) );
    ( *result )[ "revision" ] = revision;
    // The new version's preview names (at most 128): Keep Both never names its copy after one,
    // which the copy would replace once the pack is enabled.
    QStringList incomingPreviews;
    for ( auto it = shipped->cbegin(); it != shipped->cend(); ++it ) {
        if ( packcanonical::kindOf( it.key() ) == QLatin1String( "preview" ) ) {
            incomingPreviews.append( packcanonical::itemOf( it.key() ) );
        }
    }
    ( *result )[ "incomingPreviews" ] = incomingPreviews;
    if ( !context.value( "resolutions" ).toList().isEmpty() && !context.contains( "revision" ) ) {
        return QStringLiteral( "resolutions need the revision of the failed %1's result: they "
                               "are applied only to the edits they were chosen for." )
            .arg( proposal ? QStringLiteral( "proposal" ) : QStringLiteral( "update" ) );
    }
    const bool stale = context.contains( "revision" ) && context.value( "revision" ).toString() != revision;
    const auto resolutions = stale ? QVariantList{} : context.value( "resolutions" ).toList();
    QVector<PackConflict> open;
    for ( const auto& conflict : plan.conflicts ) {
        // A resolution without a field settles every conflict of its item (Keep Both).
        const auto resolved = std::any_of(
            resolutions.cbegin(), resolutions.cend(), [ &conflict ]( const QVariant& item ) {
                const auto resolution = item.toMap();
                const auto field = resolution.value( "field" ).toString();
                return resolution.value( "path" ).toString() == conflict.path
                       && ( field.isEmpty() || field == conflict.field );
            } );
        if ( !resolved ) {
            open.append( conflict );
        }
    }
    for ( const auto& item : resolutions ) {
        if ( !applyResolution( &plan.merged, item.toMap(), known, base, mine, *shipped ) ) {
            return QStringLiteral( "Invalid merge resolution for %1." )
                .arg( item.toMap().value( "path" ).toString().left( 128 ) );
        }
    }
    // Edited files (or previews) the new version no longer has go with it; the user is told, and
    // the edits stay in the pack's history.
    QStringList dropped;
    for ( auto it = mine.cbegin(); it != mine.cend(); ++it ) {
        if ( goneWith( it.key(), documents ) && base.value( it.key() ) != it.value() ) {
            const auto kind = packcanonical::kindOf( it.key() );
            dropped.append(
                kind == QLatin1String( "order" )          ? QStringLiteral( "the preview order" )
                : kind == QLatin1String( "filter-order" ) ? QStringLiteral( "the filter order" )
                : kind == QLatin1String( "highlight-order" )
                    ? QStringLiteral( "the highlighter set order" )
                : kind == QLatin1String( "action-order" )   ? QStringLiteral( "the action order" )
                : kind == QLatin1String( "response-order" ) ? QStringLiteral( "the response order" )
                : actionKind( kind )
                    ? QStringLiteral( "%1 %2" ).arg( kind, packcanonical::itemOf( it.key() ) )
                : kind == QLatin1String( "meta" ) ? QStringLiteral( "the previews settings" )
                                                  : packcanonical::itemOf( it.key() ) );
        }
    }
    if ( !dropped.isEmpty() ) {
        ( *result )[ "droppedEdits" ] = dropped;
        ( *result )[ "warning" ]
            = ( proposal ? QStringLiteral( "The pack's source no longer has %1; your edits of it are "
                                           "not proposed and stay in your pack." )
                         : QStringLiteral( "The new version no longer has %1; your edits of it stay in "
                                           "the pack's history." ) )
                  .arg( dropped.join( ", " ).left( 256 ) );
    }
    followManifest( &plan.merged, *shipped, incomingManifest );
    // Each conflicting item whole too, for the merge window (Keep Both, the text merge). No window
    // opens for an automatic update (its notice runs the update again), so it keeps no texts.
    QVariantList conflicts;
    QVariantMap items;
    conflictPayload( plan.conflicts, base, mine, *shipped,
                     context.value( "automatic" ).toBool() ? 0 : MaxConflictTextBytes, &conflicts,
                     &items );
    ( *result )[ "conflicts" ] = conflicts;
    ( *result )[ "items" ] = items;
    // Choices made for other edits or another package are not applied, and that update does not
    // go ahead on its own either, even when it would merge without them (nor would the merge's
    // Keep Both): it is asked for again, with the merge when there are conflicts.
    if ( stale ) {
        ( *result )[ "needsMerge" ] = !plan.conflicts.isEmpty();
        ( *result )[ "mergeOutdated" ] = true;
        return proposal ? QStringLiteral( "The pack's edits or its source changed after the merge "
                                          "was shown, so its choices were not applied and nothing "
                                          "was proposed. Propose again." )
                        : QStringLiteral( "The pack's edits or the new version changed after the "
                                          "merge was shown, so its choices were not applied and "
                                          "nothing was installed. Run the update again." );
    }
    if ( strategy == MergeStrategy::Fail && !open.isEmpty() ) {
        QStringList names;
        for ( const auto& conflict : open ) {
            if ( !names.contains( conflict.item ) && names.size() < MaxConflictsListed ) {
                names.append( conflict.item );
            }
        }
        ( *result )[ "needsMerge" ] = true;
        return ( proposal ? QStringLiteral( "The pack's source changes %1 that you edited (%2). "
                                            "Merge it in Propose Changes, or propose with the "
                                            "strategy keep_mine or take_theirs." )
                          : QStringLiteral( "The new version changes %1 that you edited (%2). Merge "
                                            "it in the Plugins window, or update with the strategy "
                                            "keep_mine or take_theirs." ) )
            .arg( open.size() == 1 ? QStringLiteral( "an item" )
                                   : QStringLiteral( "%1 places" ).arg( open.size() ),
                  names.join( ", " ) );
    }
    // What would be installed must load: checked once the conflicts are settled, so a merge whose
    // open conflicts hold your side (an edited preview the new version removes, beside its own)
    // still offers the merge window instead of failing here.
    for ( auto it = plan.merged.cbegin(); it != plan.merged.cend(); ++it ) {
        if ( it.value().size() > MaxPackFileBytes ) {
            return QStringLiteral( "The merged %1 is larger than 1 MiB." )
                .arg( packcanonical::itemOf( it.key() ).left( 128 ) );
        }
    }
    if ( const auto invalid = contentInvalid( plan.merged ); !invalid.isEmpty() ) {
        return invalid;
    }
    *merged = plan.merged;
    return {};
}

QString PluginManager::finishPackInstall( const StagedPlugin& staged, const PackFiles& shipped,
                                          const std::optional<PackFiles>& merged,
                                          const InstallSource& source )
{
    PackStore store( packStoreRoot(), staged.manifest.id );
    const auto from = source.repository.isEmpty() ? QStringLiteral( "a local package" )
                                                  : source.repository;
    const auto error = merged ? store.applyUpdate( shipped, *merged, staged.manifest.json,
                                                   staged.manifest.version, from )
                              : store.install( shipped, staged.manifest.json,
                                               staged.manifest.version, from );
    LOG_INFO << "Pack store updated id=" << staged.manifest.id.toStdString()
             << " version=" << staged.manifest.version.toStdString() << " merged=" << bool( merged )
             << " error=" << error.toStdString();
    return error;
}

QString PluginManager::checkPackFiles( const QString& id, const PackFiles& files,
                                       const QJsonObject& manifest ) const
{
    if ( !packCheck_ ) {
        return {};
    }
    // Inside the pack's own store folder, so no other pack's name can meet it.
    const auto folder = QDir( packStoreRoot() ).filePath( id + QStringLiteral( "/check" ) );
    auto refusal = PackStore::writeFolder( folder, files, manifest );
    if ( refusal.isEmpty() ) {
        refusal = packCheck_( id, folder, manifest );
    }
    QDir( folder ).removeRecursively();
    return refusal;
}

void PluginManager::removePackStore( const QString& pluginId )
{
    PackStore store( packStoreRoot(), pluginId );
    // By what is on disk, not by whether the repository opens: a damaged store's content folder
    // would otherwise come back as edits when the pack is installed again.
    if ( store.hasRepository() || !store.contentDirectory().isEmpty() ) {
        const auto error = store.remove();
        if ( !error.isEmpty() ) {
            LOG_WARNING << "Pack store not removed id=" << pluginId.toStdString();
        }
    }
    settings_.remove( configurationKey( pluginId ) + "needsMerge" );
}

int PluginManager::packLocalEdits( const QString& pluginId ) const
{
    const PackStore store( packStoreRoot(), pluginId );
    return store.exists() ? static_cast<int>( store.localEdits().size() ) : 0;
}

bool PluginManager::packOperation( const QString& operation )
{
    return operation == QLatin1String( "pack_files" ) || operation == QLatin1String( "pack_read" )
           || operation == QLatin1String( "pack_edit" ) || operation == QLatin1String( "pack_edits" )
           || operation == QLatin1String( "pack_history" )
           || operation == QLatin1String( "pack_reset" )
           || operation == QLatin1String( "pack_changes" )
           || operation == QLatin1String( "pack_export_changes" );
}

Result PluginManager::managePack( const QString& operation, const QString& id,
                                  const QVariantMap& options )
{
    const auto it = entries_.find( id );
    if ( it == entries_.end() ) {
        return { "Plugin not found.", {} };
    }
    const auto& manifest = it->second->manifest;
    if ( !isConfigPack( manifest.json ) || !manifest.valid() ) {
        return { "Pack operations apply to valid configuration packs only.", {} };
    }
    // The options each operation takes; anything else is a mistake of the caller's.
    const QStringList known = operation == "pack_edit"    ? QStringList{ "path", "content", "remove",
                                                                          "message" }
                              : operation == "pack_reset" ? QStringList{ "path", "commit" }
                              : operation == "pack_read" || operation == "pack_history"
                                  ? QStringList{ "path" }
                              : operation == "pack_export_changes"
                                  ? QStringList{ "output", "as", "version" }
                                  : QStringList{};
    for ( auto option = options.cbegin(); option != options.cend(); ++option ) {
        if ( !known.contains( option.key() ) ) {
            return { QStringLiteral( "Unknown %1 option: %2." )
                         .arg( operation, option.key().left( 64 ) ),
                     {} };
        }
    }
    // A pack installed before its store existed gets one now, from its installed folder; a
    // damaged store is rebuilt with the local edits.
    // What loads: the folder (content or installed) and the revision it holds.
    const auto loaded = [ this, &id ] { return packContentDirectory( id ) + '\n' + packRevision( id ); };
    const auto contentBefore = loaded();
    if ( const auto error = ensurePackStore( id, manifest, true ); !error.isEmpty() ) {
        return { error, {} };
    }
    PackStore store( packStoreRoot(), id );
    // The content folder written again on the way (a repair after an edit whose files could not
    // be written, a folder lost and written again, a recovered update) changes what loads: the
    // summary and listeners follow it, also for an operation that only reads.
    if ( loaded() != contentBefore ) {
        const auto content = packContentPending( id ) ? QString{} : store.contentDirectory();
        it->second->pack = packSummary( manifest.json, content.isEmpty() ? manifest.directory : content );
        it->second->pack[ "localEdits" ] = static_cast<int>( store.localEdits().size() );
        Q_EMIT changed();
    }
    const auto path = options.value( "path" ).toString();
    const bool enabled = settings_.value( configurationKey( id ) + "enabled", false ).toBool();
    const auto listing = [ &store ] {
        const auto edits = store.localEdits();
        const auto current = store.files();
        const auto base = store.upstreamFiles();
        QStringList paths = current.keys() + base.keys();
        paths.removeDuplicates();
        QVariantList files;
        for ( const auto& storePath : paths ) {
            const auto kind = packcanonical::kindOf( storePath );
            if ( kind.isEmpty() ) {
                continue;
            }
            const auto state = !edits.contains( storePath )    ? QStringLiteral( "pack" )
                               : !base.contains( storePath )   ? QStringLiteral( "added" )
                               : !current.contains( storePath ) ? QStringLiteral( "deleted" )
                                                                : QStringLiteral( "edited" );
            files.append( QVariantMap{ { "path", storePath },
                                       { "kind", kind },
                                       { "item", packcanonical::itemOf( storePath ) },
                                       { "state", state } } );
        }
        return files;
    };
    if ( operation == "pack_files" || operation == "pack_edits" ) {
        auto files = listing();
        if ( operation == "pack_edits" ) {
            files.erase( std::remove_if( files.begin(), files.end(),
                                         []( const QVariant& file ) {
                                             return file.toMap().value( "state" ) == "pack";
                                         } ),
                         files.end() );
        }
        return { {}, { { "plugin", id }, { "files", files } } };
    }
    if ( operation == "pack_read" ) {
        const auto files = store.files();
        if ( !files.contains( path ) ) {
            return { "No such item in the pack.", {} };
        }
        // Edited as text, a file in another encoding would come back changed.
        if ( !utf8Text( files.value( path ) ) ) {
            return { "The file is not UTF-8 text, so it cannot be edited in CILogg; change it in "
                     "the pack's source instead.",
                     {} };
        }
        return { {},
                 { { "plugin", id },
                   { "path", path },
                   { "content", QString::fromUtf8( files.value( path ) ) },
                   { "edited", store.localEdits().contains( path ) } } };
    }
    if ( operation == "pack_history" ) {
        if ( !path.isEmpty() && !packcanonical::isCanonical( path ) ) {
            return { "Not an item of the pack.", {} };
        }
        QVariantList commits;
        for ( const auto& commit : store.history( path ) ) {
            commits.append( QVariantMap{ { "commit", commit.id },
                                         { "message", commit.message },
                                         { "time", commit.time.toUTC().toString( Qt::ISODate ) },
                                         { "packVersion", commit.upstream } } );
        }
        return { {}, { { "plugin", id }, { "path", path }, { "commits", commits } } };
    }
    if ( operation == "pack_changes" || operation == "pack_export_changes" ) {
        return packChanges( operation, id, manifest, store, options, listing() );
    }
    QString error;
    if ( operation == "pack_edit" ) {
        const auto kind = packcanonical::kindOf( path );
        const bool remove = options.value( "remove" ).toBool();
        const auto content = options.value( "content" ).toString().toUtf8();
        const auto files = store.files();
        if ( kind.isEmpty() || kind == QLatin1String( "meta" ) || !packcanonical::isCanonical( path ) ) {
            return { "Not an item of the pack.", {} };
        }
        // Exactly one action: a missing content is never taken as an empty file.
        if ( remove == options.contains( "content" ) ) {
            return { "pack_edit takes either content or remove: true.", {} };
        }
        // Items of the pack are edited in place: they can change or go, not appear (your own
        // items come from Copy to My Previews).
        if ( !files.contains( path ) && !store.upstreamFiles().contains( path ) ) {
            return { "No such item in the pack.", {} };
        }
        // The manifest lists the Lua and Python files a pack has; they, the orders and highlighter
        // sets (deactivate a set you do not want) are edited, never deleted.
        if ( remove && textKind( kind ) ) {
            return {
                "Pack files, highlighter sets and the preview, filter, highlighter set, action "
                "and response orders can be edited, not deleted.",
                {}
            };
        }
        if ( !remove && content.size() > MaxPackFileBytes ) {
            return { "The item is larger than 1 MiB.", {} };
        }
        std::optional<QByteArray> bytes;
        if ( !remove ) {
            bytes = content;
            if ( kind == QLatin1String( "preview" ) || kind == QLatin1String( "block" )
                 || kind == QLatin1String( "filter" ) || actionKind( kind ) ) {
                QJsonParseError parseError;
                const auto document = QJsonDocument::fromJson( content, &parseError );
                if ( parseError.error != QJsonParseError::NoError || !document.isObject() ) {
                    return { QStringLiteral( "The item is not a JSON object: %1" )
                                 .arg( parseError.errorString() ),
                             {} };
                }
                if ( identityText( kind, document.object().value( identityField( kind ) ) )
                     != packcanonical::itemOf( path ) ) {
                    return {
                        kind == QLatin1String( "filter" ) || actionKind( kind )
                            ? QStringLiteral( "The %1's id must stay the same (copy it to make "
                                              "another)." )
                                  .arg( kind )
                            : QStringLiteral(
                                  "The item's name must stay the same (copy it to rename it)." ),
                        {}
                    };
                }
                bytes = packcanonical::itemBytes( document.object() );
            }
            // A highlighter set keeps its id and is stored as CILogg writes it (E16c2).
            if ( kind == QLatin1String( "highlight" ) ) {
                if ( const auto refusal
                     = packcanonical::highlightSetError( content, packcanonical::itemOf( path ) );
                     !refusal.isEmpty() ) {
                    return { refusal, {} };
                }
                bytes = packcanonical::canonicalHighlightSet( content );
            }
        }
        auto candidate = files;
        if ( bytes ) {
            candidate.insert( path, *bytes );
        }
        else {
            candidate.remove( path );
        }
        // The content folder must load afterwards: the previews document as written stays within
        // 1 MiB, and every filter is one CILogg reads.
        if ( const auto invalid = contentInvalid( candidate ); !invalid.isEmpty() ) {
            return { invalid, {} };
        }
        // An enabled pack loads the edit at once: it must pass the same check as enabling it.
        if ( enabled ) {
            if ( const auto refusal = checkPackFiles( id, candidate, manifest.json );
                 !refusal.isEmpty() ) {
                return { refusal, {} };
            }
        }
        // A readable message, such as "Edit preview 'Frame'" or "Edit filter 'Software or Reset'"
        // (design 4.6): a filter, an action or a response by its name, which its id is not.
        auto item = packcanonical::itemOf( path );
        if ( kind == QLatin1String( "filter" ) || actionKind( kind ) ) {
            const auto name = QJsonDocument::fromJson( bytes.value_or( files.value( path ) ) )
                                  .object()
                                  .value( "name" )
                                  .toString()
                                  .left( 128 );
            item = name.isEmpty() ? item : name;
        }
        if ( kind == QLatin1String( "highlight" ) ) {
            // The name line: `name "..."`.
            const auto lines
                = QString::fromUtf8( bytes.value_or( files.value( path ) ) ).split( '\n' );
            const auto name
                = lines.size() > 1
                      ? QJsonDocument::fromJson( '[' + lines.at( 1 ).mid( 5 ).toUtf8() + ']' )
                            .array()
                            .at( 0 )
                            .toString()
                            .left( 128 )
                      : QString{};
            item = name.isEmpty() ? item : name;
        }
        const auto subject
            = kind == QLatin1String( "file" )           ? item
              : kind == QLatin1String( "filter-order" ) ? QStringLiteral( "the filter order" )
              : kind == QLatin1String( "highlight-order" )
                  ? QStringLiteral( "the highlighter set order" )
              : kind == QLatin1String( "action-order" )   ? QStringLiteral( "the action order" )
              : kind == QLatin1String( "response-order" ) ? QStringLiteral( "the response order" )
              : kind == QLatin1String( "highlight" )
                  ? QStringLiteral( "highlighter set '%1'" ).arg( item )
              : kind == QLatin1String( "order" ) ? QStringLiteral( "the preview order" )
                                                 : QStringLiteral( "%1 '%2'" ).arg( kind, item );
        auto message = options.value( "message" ).toString().left( 256 );
        if ( message.isEmpty() ) {
            message = ( remove ? QStringLiteral( "Delete %1" ) : QStringLiteral( "Edit %1" ) )
                          .arg( subject );
        }
        error = store.commitEdit( path, bytes, message );
    }
    else if ( operation == "pack_reset" ) {
        if ( !path.isEmpty() && !packcanonical::isCanonical( path ) ) {
            return { "Not an item of the pack.", {} };
        }
        const auto commit = options.value( "commit" ).toString();
        // A reset brings back what an edit removed, from another version too: the content folder
        // must load afterwards (the previews within their limits, as after an edit), and an
        // enabled pack loads it at once, so it also passes the pack check.
        PackFiles candidate;
        bool changes = false;
        auto refusal = store.planRestore( path, commit, &candidate, &changes );
        if ( refusal.isEmpty() && changes ) {
            refusal = contentInvalid( candidate );
        }
        if ( refusal.isEmpty() && changes && enabled ) {
            refusal = checkPackFiles( id, candidate, manifest.json );
        }
        if ( !refusal.isEmpty() ) {
            return { refusal, {} };
        }
        const auto what = path.isEmpty() ? QStringLiteral( "the pack" ) : packcanonical::itemOf( path );
        error = store.restore( path, commit,
                               commit.isEmpty()
                                   ? QStringLiteral( "Reset %1 to the pack version" ).arg( what )
                                   : QStringLiteral( "Revert %1 to %2" ).arg( what, commit.left( 12 ) ) );
    }
    // The store can have changed even when its files could not be written afterwards, so the
    // summary and listeners follow it in both cases.
    const auto content = packContentPending( id ) ? QString{} : store.contentDirectory();
    it->second->pack = packSummary( manifest.json, content.isEmpty() ? manifest.directory : content );
    it->second->pack[ "localEdits" ] = static_cast<int>( store.localEdits().size() );
    LOG_INFO << "Pack " << operation.toStdString() << " id=" << id.toStdString()
             << " path=" << path.toStdString() << " ok=" << error.isEmpty();
    Q_EMIT changed();
    if ( !error.isEmpty() ) {
        return { error, {} };
    }
    return { {}, { { "plugin", id }, { "files", listing() } } };
}
} // namespace cilogg::plugins
