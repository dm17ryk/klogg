// SPDX-License-Identifier: GPL-3.0-or-later
#include "packexport.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSettings>
#include <QTemporaryDir>
#include <kzip.h>

#include "actionsmanager.h"
#include "actionsrepository.h"
#include "configpack.h"
#include "log.h"
#include "packcanonical.h"
#include "packstore.h"
#include "pluginmanifest.h"
#include "previewmanager.h"
#include "previewrepository.h"

namespace PackExport {
namespace {
using cilogg::plugins::Result;
using cilogg::plugins::PackFiles;
namespace packcanonical = cilogg::plugins::packcanonical;

constexpr auto PreviewsFile = "previews.json";
constexpr auto FiltersFile = "filters.conf";
constexpr auto HighlightsFile = "highlights.conf";
constexpr auto ActionsFile = "actions.json";
constexpr auto LuaFolder = "lua";
constexpr auto PythonFolder = "python";

const QStringList& identityKeys()
{
    static const QStringList keys{ "id", "name", "version", "description", "output" };
    return keys;
}

Result failure( const QString& message )
{
    LOG_WARNING << "Export as Pack refused: " << message;
    return { message, {} };
}

// An item's source: the user's own (empty) or an installed pack's ID.
struct Selector {
    QString pack;
    QString key;  // "name", "id" or "file"; empty: the user's item by ID, then by name
    QString value;
};

// Reads one selector of `kind`: a string, or {"pack", "name" | "id" | "file"}.
std::optional<Selector> readSelector( const QString& kind, const QVariant& value, QString* error )
{
    const bool file = kind == QLatin1String( "lua" ) || kind == QLatin1String( "python" );
    if ( value.typeId() == QMetaType::QString ) {
        const auto text = value.toString();
        if ( text.isEmpty() ) {
            *error = QStringLiteral( "%1 has an empty entry." ).arg( kind );
            return std::nullopt;
        }
        return Selector{ {}, file ? QStringLiteral( "path" ) : QString{}, text };
    }
    if ( value.typeId() == QMetaType::Int || value.typeId() == QMetaType::LongLong
         || value.typeId() == QMetaType::Double ) {
        if ( kind == QLatin1String( "actions" ) || kind == QLatin1String( "responses" ) ) {
            return Selector{ {}, QStringLiteral( "id" ), value.toString() };
        }
    }
    if ( value.canConvert<QVariantMap>() && value.typeId() == QMetaType::QVariantMap ) {
        const auto map = value.toMap();
        const QStringList keys = file ? QStringList{ "pack", "file" }
                                      : QStringList{ "pack", "name", "id" };
        for ( auto item = map.cbegin(); item != map.cend(); ++item ) {
            if ( !keys.contains( item.key() ) ) {
                *error = QStringLiteral( "Unknown %1 selector key: %2." )
                             .arg( kind, item.key().left( 64 ) );
                return std::nullopt;
            }
        }
        const auto pack = map.value( "pack" ).toString();
        if ( pack.isEmpty() ) {
            *error = QStringLiteral( "A %1 selector object names its pack." ).arg( kind );
            return std::nullopt;
        }
        const QStringList named = file ? QStringList{ "file" } : QStringList{ "name", "id" };
        QString key;
        for ( const auto& candidate : named ) {
            if ( map.contains( candidate ) ) {
                if ( !key.isEmpty() ) {
                    *error = QStringLiteral( "A %1 selector gives either name or id." ).arg( kind );
                    return std::nullopt;
                }
                key = candidate;
            }
        }
        const auto text = map.value( key ).toString();
        if ( key.isEmpty() || text.isEmpty() ) {
            *error = file ? QStringLiteral( "A %1 selector of a pack gives the file." ).arg( kind )
                          : QStringLiteral( "A %1 selector of a pack gives its name or id." )
                                .arg( kind );
            return std::nullopt;
        }
        return Selector{ pack, key, text };
    }
    *error = QStringLiteral( "%1 lists names, IDs or {\"pack\", ...} objects." ).arg( kind );
    return std::nullopt;
}

QString describe( const Selector& selector )
{
    return selector.pack.isEmpty()
               ? QStringLiteral( "'%1'" ).arg( selector.value.left( 128 ) )
               : QStringLiteral( "'%1' of pack %2" )
                     .arg( selector.value.left( 128 ), selector.pack.left( 128 ) );
}

// Finds the one item a selector names among `count` items: by ID first (when the kind has one),
// then by name. -1 with `error` when none or more than one item has that name.
template <typename IdOf, typename NameOf>
int findItem( const Selector& selector, int count, IdOf idOf, NameOf nameOf, const QString& what,
              QString* error )
{
    if ( selector.key != QLatin1String( "name" ) ) {
        for ( int index = 0; index < count; ++index ) {
            if ( !idOf( index ).isEmpty() && idOf( index ) == selector.value ) {
                return index;
            }
        }
    }
    if ( selector.key != QLatin1String( "id" ) ) {
        int found = -1;
        for ( int index = 0; index < count; ++index ) {
            if ( nameOf( index ) == selector.value ) {
                if ( found >= 0 ) {
                    *error = QStringLiteral( "More than one %1 is named %2: choose it by ID." )
                                 .arg( what, describe( selector ) );
                    return -1;
                }
                found = index;
            }
        }
        if ( found >= 0 ) {
            return found;
        }
    }
    *error = QStringLiteral( "No %1 %2." ).arg( what, describe( selector ) );
    return -1;
}

// The export in progress: the packs read once, and what was chosen and brought along.
class Builder {
public:
    explicit Builder( const Sources& sources )
        : sources_( sources )
    {
    }

    QString addPreview( const Selector& selector );
    QString addFilter( const Selector& selector );
    QString addHighlighterSet( const Selector& selector );
    QString addAction( const Selector& selector );
    QString addResponse( const Selector& selector );
    QString addFile( const Selector& selector, bool python );
    // Brings the actions the responses run, numbers actions and responses from 0 in the pack and
    // points the responses at those numbers.
    QString linkResponses();
    bool empty() const
    {
        return previews_.isEmpty() && filters_.isEmpty() && sets_.isEmpty() && actions_.isEmpty()
               && responses_.isEmpty() && luaFiles_.isEmpty() && pythonFiles_.isEmpty();
    }
    // The canonical files and the manifest's content object.
    QString canonical( PackFiles* files, QJsonObject* content ) const;
    QVariantMap contents() const;
    QVariantMap included() const
    {
        return { { "blocks", includedBlocks_ }, { "actions", includedActions_ } };
    }
    bool hasPython() const
    {
        return !pythonFiles_.isEmpty();
    }

private:
    struct ActionKey {
        QString pack;
        int id = -1;
        bool operator==( const ActionKey& other ) const
        {
            return pack == other.pack && id == other.id;
        }
    };
    struct ExportedAction {
        ActionKey key;
        ActionDefinition action;
    };
    struct ExportedResponse {
        QString pack;
        ResponseDefinition response;
    };
    struct ExportedFile {
        QString name;     // file name in the pack folder (lua/<name> or python/<name>)
        QString decoder;  // the Python decoder ID
        QByteArray bytes;
    };

    const PreviewPackRegistry::Contribution* pack( const QString& id, QString* error );
    QString addBlocks( const QVector<PreviewFieldSpec>& fields,
                       const QMap<QString, PreviewFieldSpec>& blocks );
    // The action a response's link names, or nullptr.
    const ActionDefinition* sourceAction( const ActionKey& key, QString* error );
    int actionIndex( const ActionKey& key ) const;

    const Sources& sources_;
    QMap<QString, PreviewPackRegistry::Contribution> packs_;
    QVector<PreviewDefinition> previews_;
    QMap<QString, PreviewFieldSpec> blocks_;
    QStringList includedBlocks_;
    QList<PredefinedFilter> filters_;
    QList<HighlighterSet> sets_;
    QVector<ExportedAction> actions_;
    QStringList includedActions_;
    QVector<ExportedResponse> responses_;
    QVector<ExportedFile> luaFiles_;
    QVector<ExportedFile> pythonFiles_;
};

const PreviewPackRegistry::Contribution* Builder::pack( const QString& id, QString* error )
{
    const auto found = packs_.constFind( id );
    if ( found != packs_.cend() ) {
        return &found.value();
    }
    if ( !sources_.pack ) {
        *error = QStringLiteral( "No installed pack %1." ).arg( id.left( 128 ) );
        return nullptr;
    }
    QString reason;
    const auto read = sources_.pack( id, &reason );
    if ( !read ) {
        *error = QStringLiteral( "Pack %1 cannot be read: %2" )
                     .arg( id.left( 128 ), reason.isEmpty() ? QStringLiteral( "not installed" )
                                                            : reason );
        return nullptr;
    }
    return &packs_.insert( id, *read ).value();
}

QByteArray blockText( const QString& name, const PreviewFieldSpec& block )
{
    return PreviewRepository::serialize( {}, { { name, block } } );
}

QString Builder::addBlocks( const QVector<PreviewFieldSpec>& fields,
                            const QMap<QString, PreviewFieldSpec>& blocks )
{
    for ( const auto& name : PreviewManager::blockClosure( fields, blocks ) ) {
        const auto block = blocks.value( name );
        const auto existing = blocks_.constFind( name );
        if ( existing != blocks_.cend() ) {
            if ( blockText( name, existing.value() ) != blockText( name, block ) ) {
                return QStringLiteral( "Two selected previews need different blocks named '%1'." )
                    .arg( name.left( 128 ) );
            }
            continue;
        }
        blocks_.insert( name, block );
        includedBlocks_.append( name );
    }
    return {};
}

QString Builder::addPreview( const Selector& selector )
{
    QString error;
    const QVector<PreviewDefinition>* previews = &sources_.previews;
    const QMap<QString, PreviewFieldSpec>* blocks = &sources_.blocks;
    if ( !selector.pack.isEmpty() ) {
        const auto* source = pack( selector.pack, &error );
        if ( !source ) {
            return error;
        }
        previews = &source->previews.previews;
        blocks = &source->previews.blocks;
    }
    if ( selector.key == QLatin1String( "id" ) ) {
        return QStringLiteral( "A preview is chosen by its name." );
    }
    const auto index = findItem(
        selector, static_cast<int>( previews->size() ), []( int ) { return QString{}; },
        [ previews ]( int i ) { return previews->at( i ).name; }, QStringLiteral( "preview" ),
        &error );
    if ( index < 0 ) {
        return error;
    }
    const auto& preview = previews->at( index );
    for ( const auto& chosen : previews_ ) {
        if ( chosen.name == preview.name ) {
            return QStringLiteral( "Two selected previews are named '%1'." )
                .arg( preview.name.left( 128 ) );
        }
    }
    if ( const auto blocked = addBlocks( preview.fields, *blocks ); !blocked.isEmpty() ) {
        return blocked;
    }
    previews_.append( preview );
    return {};
}

QString Builder::addFilter( const Selector& selector )
{
    QString error;
    QList<PredefinedFilter> source = sources_.filters;
    if ( !selector.pack.isEmpty() ) {
        const auto* contribution = pack( selector.pack, &error );
        if ( !contribution ) {
            return error;
        }
        source.clear();
        for ( const auto& listed : contribution->filters ) {
            source.append( listed.filter );
        }
    }
    const auto index = findItem(
        selector, static_cast<int>( source.size() ),
        [ &source ]( int i ) { return source.at( i ).id; },
        [ &source ]( int i ) { return source.at( i ).name; }, QStringLiteral( "filter" ),
        &error );
    if ( index < 0 ) {
        return error;
    }
    const auto& filter = source.at( index );
    for ( const auto& chosen : filters_ ) {
        if ( chosen.id == filter.id ) {
            return QStringLiteral( "Two selected filters have the ID '%1'." )
                .arg( filter.id.left( 128 ) );
        }
    }
    filters_.append( filter );
    return {};
}

QString Builder::addHighlighterSet( const Selector& selector )
{
    QString error;
    QList<HighlighterSet> source = sources_.highlighterSets;
    if ( !selector.pack.isEmpty() ) {
        const auto* contribution = pack( selector.pack, &error );
        if ( !contribution ) {
            return error;
        }
        source.clear();
        for ( const auto& listed : contribution->highlighterSets ) {
            source.append( listed.set );
        }
    }
    const auto index = findItem(
        selector, static_cast<int>( source.size() ),
        [ &source ]( int i ) { return source.at( i ).id(); },
        [ &source ]( int i ) { return source.at( i ).name(); },
        QStringLiteral( "highlighter set" ), &error );
    if ( index < 0 ) {
        return error;
    }
    const auto& set = source.at( index );
    for ( const auto& chosen : sets_ ) {
        if ( chosen.id() == set.id() ) {
            return QStringLiteral( "Two selected highlighter sets have the ID '%1'." )
                .arg( set.id().left( 128 ) );
        }
    }
    sets_.append( set );
    return {};
}

int Builder::actionIndex( const ActionKey& key ) const
{
    for ( int index = 0; index < static_cast<int>( actions_.size() ); ++index ) {
        if ( actions_.at( index ).key == key ) {
            return index;
        }
    }
    return -1;
}

QString Builder::addAction( const Selector& selector )
{
    QString error;
    const QVector<ActionDefinition>* source = &sources_.actions;
    if ( !selector.pack.isEmpty() ) {
        const auto* contribution = pack( selector.pack, &error );
        if ( !contribution ) {
            return error;
        }
        source = &contribution->actions;
    }
    const auto index = findItem(
        selector, static_cast<int>( source->size() ),
        [ source ]( int i ) { return QString::number( source->at( i ).id ); },
        [ source ]( int i ) { return source->at( i ).name; }, QStringLiteral( "action" ), &error );
    if ( index < 0 ) {
        return error;
    }
    const ActionKey key{ selector.pack, source->at( index ).id };
    if ( actionIndex( key ) >= 0 ) {
        return QStringLiteral( "The action %1 is selected twice." ).arg( describe( selector ) );
    }
    actions_.append( { key, source->at( index ) } );
    return {};
}

QString Builder::addResponse( const Selector& selector )
{
    QString error;
    const QVector<ResponseDefinition>* source = &sources_.responses;
    if ( !selector.pack.isEmpty() ) {
        const auto* contribution = pack( selector.pack, &error );
        if ( !contribution ) {
            return error;
        }
        source = &contribution->responses;
    }
    const auto index = findItem(
        selector, static_cast<int>( source->size() ),
        [ source ]( int i ) { return QString::number( source->at( i ).id ); },
        [ source ]( int i ) { return source->at( i ).name; }, QStringLiteral( "response" ),
        &error );
    if ( index < 0 ) {
        return error;
    }
    for ( const auto& chosen : responses_ ) {
        if ( chosen.pack == selector.pack && chosen.response.id == source->at( index ).id ) {
            return QStringLiteral( "The response %1 is selected twice." ).arg( describe( selector ) );
        }
    }
    responses_.append( { selector.pack, source->at( index ) } );
    return {};
}

const ActionDefinition* Builder::sourceAction( const ActionKey& key, QString* error )
{
    const QVector<ActionDefinition>* source = &sources_.actions;
    if ( !key.pack.isEmpty() ) {
        const auto* contribution = pack( key.pack, error );
        if ( !contribution ) {
            return nullptr;
        }
        source = &contribution->actions;
    }
    const auto found = std::find_if( source->cbegin(), source->cend(),
                                     [ &key ]( const auto& action ) { return action.id == key.id; } );
    return found == source->cend() ? nullptr : &*found;
}

QString Builder::linkResponses()
{
    // What each response runs, in its source's terms: a step of the user's response that runs a
    // pack action names it ("<pack-id>/<local-id>"); a pack response runs its own pack's actions.
    const auto keyOf = []( const ExportedResponse& owner, const ResponseActionStep& step )
        -> std::optional<ActionKey> {
        if ( !owner.pack.isEmpty() ) {
            return ActionKey{ owner.pack, step.actionId };
        }
        if ( step.packAction.isEmpty() ) {
            return ActionKey{ {}, step.actionId };
        }
        const auto slash = step.packAction.lastIndexOf( '/' );
        bool ok = false;
        const auto local = step.packAction.mid( slash + 1 ).toInt( &ok );
        if ( slash <= 0 || !ok ) {
            return std::nullopt;
        }
        return ActionKey{ step.packAction.left( slash ), local };
    };
    QVector<QVector<ActionKey>> links;
    for ( const auto& exported : responses_ ) {
        const auto& definition = exported.response.response;
        QVector<ActionKey> keys;
        for ( const auto& step : definition.steps ) {
            const auto key = keyOf( exported, step );
            if ( !key ) {
                return QStringLiteral( "The response '%1' runs an action that is not available: %2." )
                    .arg( exported.response.name.left( 128 ), step.packAction.left( 128 ) );
            }
            keys.append( *key );
        }
        if ( definition.steps.isEmpty() && definition.hasActionId ) {
            keys.append( { exported.pack, definition.actionId } );
        }
        for ( const auto& key : keys ) {
            if ( actionIndex( key ) >= 0 ) {
                continue;
            }
            QString error;
            const auto* action = sourceAction( key, &error );
            if ( !action ) {
                return error.isEmpty()
                           ? QStringLiteral( "The response '%1' runs an action that is not "
                                             "available." )
                                 .arg( exported.response.name.left( 128 ) )
                           : error;
            }
            actions_.append( { key, *action } );
            includedActions_.append( action->name );
        }
        links.append( keys );
    }
    // Numbered from 0 in the pack, in the order chosen; the responses run those numbers.
    for ( int index = 0; index < static_cast<int>( actions_.size() ); ++index ) {
        actions_[ index ].action.id = index;
        actions_[ index ].action.order = index;
    }
    for ( int index = 0; index < static_cast<int>( responses_.size() ); ++index ) {
        auto& response = responses_[ index ].response;
        response.id = index;
        response.order = index;
        // Every pack response arrives switched off; written off, it is off also where the file
        // is imported as the user's own actions.
        response.enabled = false;
        const auto& keys = links.at( index );
        auto& definition = response.response;
        for ( int step = 0; step < static_cast<int>( definition.steps.size() ); ++step ) {
            definition.steps[ step ].actionId = actionIndex( keys.at( step ) );
            definition.steps[ step ].packAction.clear();
        }
        if ( definition.hasActionId ) {
            definition.actionId = definition.steps.isEmpty() ? actionIndex( keys.first() )
                                                             : definition.steps.first().actionId;
        }
    }
    return {};
}

QString Builder::addFile( const Selector& selector, bool python )
{
    const auto suffix = python ? QStringLiteral( "py" ) : QStringLiteral( "lua" );
    const auto kind = python ? QStringLiteral( "python" ) : QStringLiteral( "lua" );
    QString path = selector.value;
    QString decoder;
    if ( !selector.pack.isEmpty() ) {
        QString error;
        const auto* contribution = pack( selector.pack, &error );
        if ( !contribution ) {
            return error;
        }
        const auto wanted = QDir::cleanPath( selector.value );
        QStringList listed;
        if ( python ) {
            for ( const auto& module : contribution->pythonModules ) {
                const auto entry = module.toMap();
                if ( QDir::cleanPath( entry.value( "module" ).toString() ) == wanted ) {
                    decoder = entry.value( "id" ).toString();
                    listed.append( wanted );
                }
            }
        }
        else {
            const QDir root( contribution->root );
            for ( const auto& file : contribution->luaFiles ) {
                if ( QDir::cleanPath( root.relativeFilePath( file ) ) == wanted ) {
                    listed.append( wanted );
                }
            }
        }
        if ( listed.isEmpty() ) {
            return QStringLiteral( "Pack %1 has no %2 file %3." )
                .arg( selector.pack.left( 128 ), kind, selector.value.left( 128 ) );
        }
        path = QDir( contribution->root ).filePath( wanted );
    }
    else if ( !QDir::isAbsolutePath( path ) ) {
        return QStringLiteral( "%1 files are given by absolute path: %2" )
            .arg( kind, path.left( 256 ) );
    }
    const QFileInfo info( path );
    if ( info.suffix().compare( suffix, Qt::CaseInsensitive ) != 0 ) {
        return QStringLiteral( "Not a .%1 file: %2" ).arg( suffix, QDir::toNativeSeparators( path ) );
    }
    if ( info.isSymLink() || !info.isFile() ) {
        return QStringLiteral( "No such file (links are not followed): %1" )
            .arg( QDir::toNativeSeparators( path ) );
    }
    if ( info.size() > cilogg::plugins::MaxPackFileBytes ) {
        return QStringLiteral( "The file exceeds 1 MiB: %1" ).arg( QDir::toNativeSeparators( path ) );
    }
    auto& files = python ? pythonFiles_ : luaFiles_;
    const auto name = info.fileName();
    for ( const auto& chosen : files ) {
        if ( chosen.name.compare( name, Qt::CaseInsensitive ) == 0 ) {
            return QStringLiteral( "Two selected %1 files are named %2." ).arg( kind, name );
        }
    }
    if ( python && decoder.isEmpty() ) {
        // A decoder ID from the file name: lower case, and anything outside the ID characters
        // becomes '_'.
        decoder = info.completeBaseName().toLower();
        static const QRegularExpression outside( QStringLiteral( "[^a-z0-9._-]" ) );
        decoder.replace( outside, QStringLiteral( "_" ) );
        if ( decoder.isEmpty() || !decoder.at( 0 ).isLetterOrNumber() ) {
            decoder.prepend( QLatin1Char( 'm' ) );
        }
        decoder = decoder.left( 64 );
    }
    for ( const auto& chosen : files ) {
        if ( python && chosen.decoder == decoder ) {
            return QStringLiteral( "Two selected Python files give the decoder ID %1." ).arg( decoder );
        }
    }
    QFile file( path );
    if ( !file.open( QIODevice::ReadOnly ) ) {
        return QStringLiteral( "Cannot read %1: %2" )
            .arg( QDir::toNativeSeparators( path ), file.errorString() );
    }
    files.append( { name, decoder, file.read( cilogg::plugins::MaxPackFileBytes + 1 ) } );
    if ( files.last().bytes.size() > cilogg::plugins::MaxPackFileBytes ) {
        return QStringLiteral( "The file exceeds 1 MiB: %1" ).arg( QDir::toNativeSeparators( path ) );
    }
    if ( !python && files.size() > cilogg::plugins::MaxPackLuaFiles ) {
        return QStringLiteral( "A pack has at most %1 Lua files." ).arg( cilogg::plugins::MaxPackLuaFiles );
    }
    if ( python && files.size() > cilogg::plugins::MaxPackPythonDecoders ) {
        return QStringLiteral( "A pack has at most %1 Python decoders." )
            .arg( cilogg::plugins::MaxPackPythonDecoders );
    }
    return {};
}

// A settings document (filters, highlighters) as CILogg exports it.
template <typename Writer>
QByteArray settingsDocument( Writer writer, QString* error )
{
    QTemporaryDir directory;
    if ( !directory.isValid() ) {
        *error = QStringLiteral( "Cannot create a temporary folder." );
        return {};
    }
    const auto path = directory.filePath( QStringLiteral( "export.conf" ) );
    {
        QSettings settings( path, QSettings::IniFormat );
        writer( settings );
        settings.sync();
        if ( settings.status() != QSettings::NoError ) {
            *error = QStringLiteral( "Cannot write the settings document." );
            return {};
        }
    }
    QFile file( path );
    if ( !file.open( QIODevice::ReadOnly ) ) {
        *error = QStringLiteral( "Cannot read the settings document." );
        return {};
    }
    return file.readAll();
}

QString merged( PackFiles* files, const PackFiles& part, const QString& error )
{
    if ( !error.isEmpty() ) {
        return error;
    }
    for ( auto item = part.cbegin(); item != part.cend(); ++item ) {
        files->insert( item.key(), item.value() );
    }
    return {};
}

QString Builder::canonical( PackFiles* files, QJsonObject* content ) const
{
    QString error;
    if ( !previews_.isEmpty() ) {
        const auto document = PreviewRepository::serialize( previews_, blocks_ );
        if ( const auto failed
             = merged( files, packcanonical::fromPreviews( document, &error ), error );
             !failed.isEmpty() ) {
            return QStringLiteral( "The previews cannot be written as a pack: %1" ).arg( failed );
        }
        content->insert( "previews", PreviewsFile );
    }
    if ( !filters_.isEmpty() ) {
        PredefinedFiltersCollection collection;
        collection.setFilters( filters_ );
        const auto document = settingsDocument(
            [ &collection ]( QSettings& settings ) { collection.saveToStorage( settings ); },
            &error );
        if ( const auto failed = merged(
                 files, error.isEmpty() ? packcanonical::fromFilters( document, &error ) : PackFiles{},
                 error );
             !failed.isEmpty() ) {
            return QStringLiteral( "The filters cannot be written as a pack: %1" ).arg( failed );
        }
        content->insert( "filters", FiltersFile );
    }
    if ( !sets_.isEmpty() ) {
        HighlighterSetCollection collection;
        collection.setHighlighterSets( sets_ );
        const auto document = settingsDocument(
            [ &collection ]( QSettings& settings ) { collection.saveToStorage( settings ); },
            &error );
        if ( const auto failed
             = merged( files,
                       error.isEmpty() ? packcanonical::fromHighlights( document, &error )
                                       : PackFiles{},
                       error );
             !failed.isEmpty() ) {
            return QStringLiteral( "The highlighter sets cannot be written as a pack: %1" )
                .arg( failed );
        }
        content->insert( "highlights", HighlightsFile );
    }
    if ( !actions_.isEmpty() || !responses_.isEmpty() ) {
        QVector<ActionDefinition> actions;
        for ( const auto& exported : actions_ ) {
            actions.append( exported.action );
        }
        QVector<ResponseDefinition> responses;
        for ( const auto& exported : responses_ ) {
            responses.append( exported.response );
        }
        const auto document = ActionsRepository::serialize( actions, responses );
        if ( const auto failed
             = merged( files, packcanonical::fromActions( document, &error ), error );
             !failed.isEmpty() ) {
            return QStringLiteral( "The actions cannot be written as a pack: %1" ).arg( failed );
        }
        content->insert( "actions", ActionsFile );
    }
    if ( !luaFiles_.isEmpty() ) {
        QJsonArray load;
        for ( const auto& file : luaFiles_ ) {
            files->insert( packcanonical::filePath( QStringLiteral( "%1/%2" ).arg( LuaFolder, file.name ) ),
                           file.bytes );
            load.append( file.name );
        }
        content->insert( "lua", QJsonObject{ { "folder", LuaFolder }, { "load", load } } );
    }
    if ( !pythonFiles_.isEmpty() ) {
        QJsonArray decoders;
        for ( const auto& file : pythonFiles_ ) {
            const auto module = QStringLiteral( "%1/%2" ).arg( PythonFolder, file.name );
            files->insert( packcanonical::filePath( module ), file.bytes );
            decoders.append( QJsonObject{ { "id", file.decoder }, { "module", module } } );
        }
        content->insert( "python_decoders", decoders );
    }
    return {};
}

QVariantMap Builder::contents() const
{
    QStringList previews;
    for ( const auto& preview : previews_ ) {
        previews.append( preview.name );
    }
    QStringList filters;
    for ( const auto& filter : filters_ ) {
        filters.append( filter.id );
    }
    QStringList sets;
    for ( const auto& set : sets_ ) {
        sets.append( set.id() );
    }
    QStringList actions;
    for ( const auto& exported : actions_ ) {
        actions.append( exported.action.name );
    }
    QStringList responses;
    for ( const auto& exported : responses_ ) {
        responses.append( exported.response.name );
    }
    QStringList lua;
    for ( const auto& file : luaFiles_ ) {
        lua.append( file.name );
    }
    QStringList python;
    for ( const auto& file : pythonFiles_ ) {
        python.append( file.decoder );
    }
    return { { "previews", previews },   { "blocks", blocks_.keys() }, { "filters", filters },
             { "highlights", sets },     { "actions", actions },       { "responses", responses },
             { "lua", lua },             { "python", python } };
}

// Copies the staged pack into the zip `output` (replaced as a whole when written).
QString writeZip( const QString& staged, const QString& output )
{
    KZip zip( output );
    if ( !zip.open( QIODevice::WriteOnly ) ) {
        return QStringLiteral( "Cannot write %1." ).arg( QDir::toNativeSeparators( output ) );
    }
    const QDir root( staged );
    QDirIterator it( staged, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories );
    QStringList paths;
    while ( it.hasNext() ) {
        paths.append( root.relativeFilePath( it.next() ) );
    }
    paths.sort();
    bool ok = true;
    for ( const auto& relative : paths ) {
        ok = zip.addLocalFile( root.filePath( relative ), relative ) && ok;
    }
    ok = zip.close() && ok;
    return ok ? QString{}
              : QStringLiteral( "Cannot write %1." ).arg( QDir::toNativeSeparators( output ) );
}
} // namespace

QStringList itemKinds()
{
    return { "previews", "filters", "highlights", "actions", "responses", "lua", "python" };
}

Sources liveSources()
{
    Sources sources;
    sources.previews = PreviewManager::instance().all();
    sources.blocks = PreviewManager::instance().blocks();
    sources.filters = PredefinedFiltersCollection::getSynced().getFilters();
    sources.highlighterSets = HighlighterSetCollection::getSynced().highlighterSets();
    sources.actions = ActionsManager::instance().actions();
    sources.responses = ActionsManager::instance().responses();
    sources.pack = []( const QString& packId, QString* error ) {
        return PreviewPackRegistry::instance().snapshotOfPack( packId, error );
    };
    return sources;
}

Result exportPack( const QVariantMap& options, const Sources& sources )
{
    const auto kinds = itemKinds();
    for ( auto option = options.cbegin(); option != options.cend(); ++option ) {
        if ( !identityKeys().contains( option.key() ) && !kinds.contains( option.key() ) ) {
            return failure(
                QStringLiteral( "Unknown pack_export option: %1." ).arg( option.key().left( 64 ) ) );
        }
    }
    for ( const auto& key : identityKeys() ) {
        if ( options.contains( key ) && options.value( key ).typeId() != QMetaType::QString ) {
            return failure( QStringLiteral( "pack_export %1 is text." ).arg( key ) );
        }
    }
    const auto id = options.value( "id" ).toString();
    const auto name = options.value( "name" ).toString().trimmed();
    const auto version = options.value( "version" ).toString();
    const auto description = options.value( "description" ).toString();
    const auto output = options.value( "output" ).toString();
    if ( id.isEmpty() || name.isEmpty() || version.isEmpty() ) {
        return failure( QStringLiteral( "pack_export needs the new pack's id, name and version." ) );
    }
    if ( output.isEmpty() || !QDir::isAbsolutePath( output ) ) {
        return failure( QStringLiteral( "pack_export needs output: the absolute path of a folder "
                                        "or a .zip file." ) );
    }

    Builder builder( sources );
    for ( const auto& kind : kinds ) {
        if ( !options.contains( kind ) ) {
            continue;
        }
        if ( options.value( kind ).typeId() != QMetaType::QVariantList
             && options.value( kind ).typeId() != QMetaType::QStringList ) {
            return failure( QStringLiteral( "pack_export %1 is a list." ).arg( kind ) );
        }
        for ( const auto& entry : options.value( kind ).toList() ) {
            QString error;
            const auto selector = readSelector( kind, entry, &error );
            if ( !selector ) {
                return failure( error );
            }
            if ( kind == QLatin1String( "previews" ) ) {
                error = builder.addPreview( *selector );
            }
            else if ( kind == QLatin1String( "filters" ) ) {
                error = builder.addFilter( *selector );
            }
            else if ( kind == QLatin1String( "highlights" ) ) {
                error = builder.addHighlighterSet( *selector );
            }
            else if ( kind == QLatin1String( "actions" ) ) {
                error = builder.addAction( *selector );
            }
            else if ( kind == QLatin1String( "responses" ) ) {
                error = builder.addResponse( *selector );
            }
            else {
                error = builder.addFile( *selector, kind == QLatin1String( "python" ) );
            }
            if ( !error.isEmpty() ) {
                return failure( error );
            }
        }
    }
    if ( builder.empty() ) {
        return failure( QStringLiteral( "Choose at least one item to export." ) );
    }
    if ( const auto error = builder.linkResponses(); !error.isEmpty() ) {
        return failure( error );
    }

    PackFiles files;
    QJsonObject content;
    if ( const auto error = builder.canonical( &files, &content ); !error.isEmpty() ) {
        return failure( error );
    }
    QJsonObject manifest{ { "id", id },
                          { "name", name },
                          { "version", version },
                          { "protocol_version", 1 },
                          { "kind", cilogg::plugins::ConfigPackKind },
                          { "pack_format", cilogg::plugins::PackFormat },
                          { "content", content } };
    if ( !description.isEmpty() ) {
        manifest.insert( "description", description );
    }
    if ( builder.hasPython() ) {
        manifest.insert( "requires",
                         QJsonObject{ { "host_features", QJsonArray{ "python_decoders" } } } );
    }
    // The identity as an install checks it, before anything is written.
    const auto parsed = cilogg::plugins::Manifest::parse(
        QJsonDocument( manifest ).toJson( QJsonDocument::Compact ), {} );
    if ( !parsed.error.isEmpty() ) {
        return failure( parsed.error );
    }

    const QFileInfo target( output );
    const bool zip = target.suffix().compare( QStringLiteral( "zip" ), Qt::CaseInsensitive ) == 0;
    if ( zip && target.isDir() ) {
        return failure( QStringLiteral( "The output is a folder: %1" )
                            .arg( QDir::toNativeSeparators( output ) ) );
    }
    if ( !zip && target.exists()
         && ( !target.isDir() || target.isSymLink()
              || !QDir( output ).isEmpty( QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden
                                          | QDir::System ) ) ) {
        return failure( QStringLiteral( "The output folder must be new or empty: %1" )
                            .arg( QDir::toNativeSeparators( output ) ) );
    }
    const auto parent = target.absolutePath();
    if ( !QDir().mkpath( parent ) ) {
        return failure( QStringLiteral( "Cannot create %1." ).arg( QDir::toNativeSeparators( parent ) ) );
    }
    // Staged next to the output and checked as an install checks a package; a folder output is
    // then moved into place, a zip written from it.
    QTemporaryDir staging( QDir( parent ).filePath( QStringLiteral( ".cilogg-export-XXXXXX" ) ) );
    if ( !staging.isValid() ) {
        return failure( QStringLiteral( "Cannot write in %1." ).arg( QDir::toNativeSeparators( parent ) ) );
    }
    const auto staged = staging.filePath( QStringLiteral( "pack" ) );
    if ( const auto error = cilogg::plugins::PackStore::writeFolder( staged, files, manifest );
         !error.isEmpty() ) {
        return failure( error );
    }
    const auto checked = cilogg::plugins::Manifest::read( staged );
    if ( !checked.error.isEmpty() ) {
        return failure( QStringLiteral( "The written pack does not install: %1" ).arg( checked.error ) );
    }
    if ( zip ) {
        if ( const auto error = writeZip( staged, output ); !error.isEmpty() ) {
            return failure( error );
        }
    }
    else {
        if ( target.exists() && !QDir( output ).removeRecursively() ) {
            return failure( QStringLiteral( "Cannot replace the empty folder %1." )
                                .arg( QDir::toNativeSeparators( output ) ) );
        }
        if ( !QDir().rename( staged, output ) ) {
            return failure( QStringLiteral( "Cannot write %1." ).arg( QDir::toNativeSeparators( output ) ) );
        }
    }
    LOG_INFO << "Exported pack " << id << " " << version << " to " << output;
    return { {},
             { { "path", QDir::toNativeSeparators( output ) },
               { "format", zip ? QStringLiteral( "zip" ) : QStringLiteral( "folder" ) },
               { "id", id },
               { "name", name },
               { "version", version },
               { "contents", builder.contents() },
               { "included", builder.included() } } };
}
} // namespace PackExport
