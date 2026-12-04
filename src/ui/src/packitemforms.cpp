#include "packitemforms.h"

#include "actioneditdialog.h"
#include "highlightersetedit.h"
#include "jsontexteditor.h"
#include "log.h"
#include "packcanonical.h"
#include "packeditors.h"
#include "responseeditdialog.h"
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QFile>
#include <QLabel>
#include <QSettings>
#include <QTemporaryDir>
#include <QVBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMessageBox>
#include <QPushButton>
#include <QSet>
#include <algorithm>
#include <optional>

namespace pluginsui {
namespace {
QString tr( const char* text )
{
    return QCoreApplication::translate( "PackItemForms", text );
}

// The stored item as a JSON object, or nothing with the error.
std::optional<QJsonObject> readStored( const Executor& executor, const QString& packId,
                                       const QString& path, QString* error )
{
    const auto read = executor( packRequest( "pack_read", packId, { { "path", path } } ) );
    if ( !read.ok() ) {
        *error = read.message;
        return std::nullopt;
    }
    const auto map = parseJsonObjectText( read.payload.value( "content" ).toString(), error );
    if ( !error->isEmpty() ) {
        return std::nullopt;
    }
    return QJsonObject::fromVariantMap( map );
}

// What a form and its converters make of one kind of item.
template <typename Dialog, typename Definition> struct FormKind {
    QString title;
    QString noun;
    std::function<Definition( const QVariantMap&, QString* )> fromMap;
    std::function<QVariantMap( const Definition& )> toMap;
    std::function<void( Dialog&, const Definition& )> load;
    std::function<Definition( const Dialog& )> edited;
};

template <typename Dialog, typename Definition>
void editInForm( QWidget* parent, const Executor& executor, const QString& packId,
                 const QString& packName, const QString& path,
                 const FormKind<Dialog, Definition>& kind )
{
    QString error;
    auto stored = readStored( executor, packId, path, &error );
    std::optional<Definition> definition;
    if ( stored ) {
        definition = kind.fromMap( stored->toVariantMap(), &error );
    }
    if ( !error.isEmpty() ) {
        // A pack item the form cannot show (an edit made as text, a newer CILogg's field) still
        // opens: as its JSON text, with the same History and Reset.
        LOG_WARNING << "Pack item " << path.toStdString() << " of " << packId.toStdString()
                    << " opens as text: " << error.toStdString();
        QMessageBox::information( parent, kind.title,
                                  tr( "This item does not fit the form, so it opens as JSON text: "
                                      "%1" )
                                      .arg( error ) );
        openPackItemEditor( parent, executor, packId, packName, path );
        return;
    }

    Dialog dialog( parent );
    dialog.setWindowTitle( tr( "%1 - %2" ).arg( kind.title, packName ) );
    dialog.setNote( tr( "This %1 comes from the pack \"%2\". Your edit stays when the pack is "
                        "updated: a new version is merged with it." )
                        .arg( kind.noun, packName ) );
    kind.load( dialog, *definition );
    // History and Reset change the stored item: the form shows it again.
    const auto reload = [ & ] {
        QString again;
        auto fresh = readStored( executor, packId, path, &again );
        auto freshDefinition = fresh ? kind.fromMap( fresh->toVariantMap(), &again ) : Definition{};
        if ( !again.isEmpty() ) {
            QMessageBox::warning( &dialog, kind.title, again );
            return;
        }
        // History or Reset changed it: a response whose programs changed asks (#259b review).
        if ( stored && fresh ) {
            confirmEditedPackResponsePrograms( &dialog, packId, packName, path, *stored, *fresh );
        }
        stored = fresh;
        definition = freshDefinition;
        kind.load( dialog, *definition );
    };
    QObject::connect( dialog.addButton( tr( "History…" ), QStringLiteral( "packItemHistoryButton" ) ),
                      &QPushButton::clicked, &dialog, [ & ] {
                          showPackItemHistory( &dialog, executor, packId, path,
                                               tr( "History of %1" ).arg( path ), reload );
                      } );
    QObject::connect(
        dialog.addButton( tr( "Reset to Pack Version" ), QStringLiteral( "packItemResetButton" ) ),
        &QPushButton::clicked, &dialog, [ & ] {
            if ( resetPackItem( &dialog, executor, packId, path, kind.title ) ) {
                reload();
            }
        } );

    // A refused save (the pack's checks) keeps the form open with the edit.
    while ( dialog.exec() == QDialog::Accepted ) {
        const auto edited = packItemWithEdit( *stored, kind.toMap( *definition ),
                                              kind.toMap( kind.edited( dialog ) ) );
        if ( edited == *stored ) {
            return;
        }
        const auto result = executor( packRequest(
            "pack_edit", packId,
            { { "path", path },
              { "content", QString::fromUtf8( QJsonDocument( edited ).toJson() ) } } ) );
        if ( result.ok() ) {
            // An edited response's changed programs are asked about, as for a trusted pack:
            // otherwise it would silently stop running (independent review of #259b).
            confirmEditedPackResponsePrograms( parent, packId, packName, path, *stored, edited );
            return;
        }
        QMessageBox::warning( &dialog, kind.title, result.message );
    }
}

// The converters' map without the place in the list, which a pack's order file keeps.
QVariantMap withoutOrder( QVariantMap map )
{
    map.remove( QStringLiteral( "order" ) );
    return map;
}
QJsonValue valueWithEdit( const QJsonValue& stored, const QVariant& before, const QVariant& after );

// Whether an element changed in its place is still the same one, not one deleted and another added
// at its index: an object with the same identifying value (a step's action, a parameter field's
// name, a choice's value...). Without one the element's identity is unknown, and it is not merged.
bool sameElement( const QVariant& before, const QVariant& after )
{
    if ( before.typeId() != QMetaType::QVariantMap || after.typeId() != QMetaType::QVariantMap ) {
        return false;
    }
    const auto old = before.toMap();
    const auto now = after.toMap();
    for ( const auto* key : { "id", "name", "action_id", "value", "label" } ) {
        const auto name = QLatin1String( key );
        if ( old.contains( name ) ) {
            return now.contains( name ) && now.value( name ) == old.value( name );
        }
    }
    return false;
}

// A list the form changed (steps, parameter fields, choices): an element it did not change, also
// one moved, stays as stored. An element changed in its place keeps the keys the form does not
// know, but only when the list kept its length, nothing moved and it is still the same element
// (sameElement), so that it is surely the one stored at its index; otherwise a changed or new
// element is the form's alone, and never takes another element's keys (Codex review of #270).
// Only a stored list that matches the form's (one element each) is merged; otherwise the form's
// list is written.
QJsonArray arrayWithEdit( const QJsonArray& stored, const QVariantList& before,
                          const QVariantList& after )
{
    if ( stored.size() != before.size() ) {
        return QJsonArray::fromVariantList( after );
    }
    // The unchanged elements first. In a list that kept its length, one equal to the stored one at
    // its own index is that one (so of two equal elements each keeps its own keys).
    QVector<bool> used( before.size(), false );
    QVector<qsizetype> source( after.size(), -1 );
    const bool sameLength = before.size() == after.size();
    if ( sameLength ) {
        for ( qsizetype index = 0; index < after.size(); ++index ) {
            if ( before.at( index ) == after.at( index ) ) {
                used[ index ] = true;
                source[ index ] = index;
            }
        }
    }
    // Then one found elsewhere (moved, or the list grew or shrank): it keeps stored keys only when
    // which stored element it is does not matter, the stored elements equal to it being the same
    // JSON. Otherwise (equal elements with different keys, one of them deleted or moved) which
    // one it is cannot be known, and it is the form's alone (Codex review of #270).
    bool inPlace = sameLength;
    for ( qsizetype index = 0; index < after.size(); ++index ) {
        if ( source.at( index ) >= 0 ) {
            continue;
        }
        QVector<qsizetype> equal;
        for ( qsizetype candidate = 0; candidate < before.size(); ++candidate ) {
            if ( before.at( candidate ) == after.at( index ) ) {
                equal.append( candidate );
            }
        }
        if ( equal.isEmpty() ) {
            continue; // changed or new
        }
        inPlace = false;
        const auto identical
            = std::all_of( equal.cbegin(), equal.cend(), [ & ]( qsizetype candidate ) {
                  return stored.at( candidate ) == stored.at( equal.first() );
              } );
        const auto available = std::find_if( equal.cbegin(), equal.cend(),
                                        [ &used ]( qsizetype candidate ) { return !used.at( candidate ); } );
        if ( identical && available != equal.cend() ) {
            used[ *available ] = true;
            source[ index ] = *available;
        }
    }
    QJsonArray result;
    for ( qsizetype index = 0; index < after.size(); ++index ) {
        const auto& element = after.at( index );
        if ( source.at( index ) >= 0 ) {
            result.append( stored.at( source.at( index ) ) );
        }
        else if ( inPlace && sameElement( before.at( index ), element ) ) {
            result.append( valueWithEdit( stored.at( index ), before.at( index ), element ) );
        }
        else {
            result.append( QJsonValue::fromVariant( element ) );
        }
    }
    return result;
}

QJsonValue valueWithEdit( const QJsonValue& stored, const QVariant& before, const QVariant& after )
{
    if ( before == after ) {
        return stored;
    }
    if ( after.typeId() == QMetaType::QVariantMap && stored.isObject() ) {
        return packItemWithEdit( stored.toObject(), before.toMap(), after.toMap() );
    }
    if ( after.typeId() == QMetaType::QVariantList && stored.isArray()
         && before.typeId() == QMetaType::QVariantList ) {
        return arrayWithEdit( stored.toArray(), before.toList(), after.toList() );
    }
    return QJsonValue::fromVariant( after );
}
} // namespace

QJsonObject packItemWithEdit( const QJsonObject& stored, const QVariantMap& before,
                              const QVariantMap& after )
{
    auto result = stored;
    auto keys = QSet<QString>( before.keyBegin(), before.keyEnd() );
    keys.unite( QSet<QString>( after.keyBegin(), after.keyEnd() ) );
    for ( const auto& key : keys ) {
        if ( !after.contains( key ) ) {
            result.remove( key );
            continue;
        }
        const auto value = after.value( key );
        if ( before.contains( key ) && before.value( key ) == value ) {
            continue;
        }
        // Within an object (match, response, parameters) or a list only what changed, too.
        result.insert( key, result.contains( key ) && before.contains( key )
                                ? valueWithEdit( result.value( key ), before.value( key ), value )
                                : QJsonValue::fromVariant( value ) );
    }
    return result;
}

void editPackAction( QWidget* parent, Executor executor, const QString& packId,
                     const QString& packName, const QString& path )
{
    FormKind<ActionEditDialog, ActionDefinition> kind{
        tr( "Edit Action" ),
        tr( "action" ),
        []( const QVariantMap& map, QString* error ) {
            return actionDefinitionFromVariantMap( map, error );
        },
        []( const ActionDefinition& action ) {
            return withoutOrder( actionDefinitionToVariantMap( action ) );
        },
        []( ActionEditDialog& dialog, const ActionDefinition& action ) { dialog.setAction( action ); },
        []( const ActionEditDialog& dialog ) { return dialog.action(); } };
    editInForm( parent, executor, packId, packName, path, kind );
}

void editPackResponse( QWidget* parent, Executor executor, const QString& packId,
                       const QString& packName, const QString& path,
                       const QVector<ActionDefinition>& actions )
{
    FormKind<ResponseEditDialog, ResponseDefinition> kind{
        tr( "Edit Response" ),
        tr( "automatic response" ),
        []( const QVariantMap& map, QString* error ) {
            return responseDefinitionFromVariantMap( map, error );
        },
        []( const ResponseDefinition& response ) {
            return withoutOrder( responseDefinitionToVariantMap( response ) );
        },
        [ actions ]( ResponseEditDialog& dialog, const ResponseDefinition& response ) {
            dialog.setResponse( response, actions );
        },
        []( const ResponseEditDialog& dialog ) { return dialog.response(); } };
    editInForm( parent, executor, packId, packName, path, kind );
}
QByteArray highlighterSetText( const HighlighterSet& set, QString* error )
{
    QTemporaryDir folder;
    if ( !folder.isValid() ) {
        *error = tr( "Cannot create a temporary folder." );
        return {};
    }
    // The highlighters file Export writes, with this set alone, then the store's form of it.
    const auto path = folder.filePath( QStringLiteral( "highlights.conf" ) );
    {
        QSettings settings( path, QSettings::IniFormat );
        HighlighterSetCollection collection;
        collection.setHighlighterSets( { set } );
        collection.saveToStorage( settings );
        settings.sync();
        if ( settings.status() != QSettings::NoError ) {
            *error = tr( "Cannot write the highlighter set." );
            return {};
        }
    }
    QFile file( path );
    if ( !file.open( QIODevice::ReadOnly ) ) {
        *error = tr( "Cannot read the highlighter set back." );
        return {};
    }
    const auto files = cilogg::plugins::packcanonical::fromHighlights( file.readAll(), error );
    for ( auto entry = files.cbegin(); entry != files.cend(); ++entry ) {
        if ( entry.key().endsWith( QLatin1String( ".set" ) ) ) {
            return entry.value();
        }
    }
    if ( error->isEmpty() ) {
        *error = tr( "The highlighter set cannot be stored." );
    }
    return {};
}

std::optional<HighlighterSet> highlighterSetFromText( const QByteArray& text, const QString& path,
                                                      QString* error )
{
    // As a pack's sets are read: the highlighters file, then as the user's are read, from a copy.
    const auto document = cilogg::plugins::packcanonical::toHighlights( { { path, text } }, error );
    if ( !error->isEmpty() || document.isEmpty() ) {
        if ( error->isEmpty() ) {
            *error = tr( "The highlighter set cannot be read." );
        }
        return std::nullopt;
    }
    QTemporaryDir folder;
    const auto copy = folder.filePath( QStringLiteral( "highlights.conf" ) );
    QFile written( copy );
    if ( !folder.isValid() || !written.open( QIODevice::WriteOnly )
         || written.write( document ) != document.size() ) {
        *error = tr( "Cannot create a temporary folder." );
        return std::nullopt;
    }
    written.close();
    QSettings settings( copy, QSettings::IniFormat );
    HighlighterSetCollection collection;
    collection.retrieveFromStorage( settings );
    if ( collection.highlighterSets().size() != 1 ) {
        *error = tr( "The highlighter set cannot be read." );
        return std::nullopt;
    }
    return collection.highlighterSets().first();
}

void editPackHighlighterSet( QWidget* parent, Executor executor, const QString& packId,
                             const QString& packName, const QString& path )
{
    const auto title = tr( "Edit Highlighter Set" );
    // The stored text and the set it is, or nothing with the error.
    const auto readSet = [ & ]( QByteArray* text, QString* error ) -> std::optional<HighlighterSet> {
        const auto read = executor( packRequest( "pack_read", packId, { { "path", path } } ) );
        if ( !read.ok() ) {
            *error = read.message;
            return std::nullopt;
        }
        *text = read.payload.value( "content" ).toString().toUtf8();
        return highlighterSetFromText( *text, path, error );
    };
    QByteArray stored;
    QString error;
    auto set = readSet( &stored, &error );
    if ( !set ) {
        LOG_WARNING << "Pack set " << path.toStdString() << " of " << packId.toStdString()
                    << " opens as text: " << error.toStdString();
        QMessageBox::information( parent, title,
                                  tr( "This set does not fit the set editor, so it opens as text: "
                                      "%1" )
                                      .arg( error ) );
        openPackItemEditor( parent, executor, packId, packName, path );
        return;
    }

    QDialog dialog( parent );
    dialog.setObjectName( QStringLiteral( "packHighlighterSetEditor" ) );
    dialog.setWindowTitle( tr( "%1 - %2" ).arg( title, packName ) );
    auto* layout = new QVBoxLayout( &dialog );
    auto* note = new QLabel( tr( "This highlighter set comes from the pack \"%1\". Your edit stays "
                                 "when the pack is updated: a new version is merged with it." )
                                 .arg( packName ),
                             &dialog );
    note->setObjectName( QStringLiteral( "packHighlighterSetNote" ) );
    note->setWordWrap( true );
    layout->addWidget( note );
    auto* editor = new HighlighterSetEdit( &dialog );
    editor->setObjectName( QStringLiteral( "packHighlighterSetEdit" ) );
    editor->setHighlighters( *set );
    layout->addWidget( editor, 1 );
    auto* buttons = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog );
    const auto addButton = [ buttons ]( const QString& text, const QString& name ) {
        auto* button = buttons->addButton( text, QDialogButtonBox::ActionRole );
        button->setObjectName( name );
        button->setAccessibleName( QString( text ).remove( QChar( 0x2026 ) ).trimmed() );
        return button;
    };
    layout->addWidget( buttons );
    QObject::connect( buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept );
    QObject::connect( buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject );
    // History and Reset change the stored set: the editor shows it again.
    const auto reload = [ & ] {
        QByteArray text;
        QString again;
        if ( const auto fresh = readSet( &text, &again ) ) {
            stored = text;
            set = fresh;
            editor->setHighlighters( *set );
        }
        else {
            QMessageBox::warning( &dialog, title, again );
        }
    };
    QObject::connect( addButton( tr( "History…" ), QStringLiteral( "packItemHistoryButton" ) ),
                      &QPushButton::clicked, &dialog, [ & ] {
                          showPackItemHistory( &dialog, executor, packId, path,
                                               tr( "History of %1" ).arg( path ), reload );
                      } );
    QObject::connect(
        addButton( tr( "Reset to Pack Version" ), QStringLiteral( "packItemResetButton" ) ),
        &QPushButton::clicked, &dialog, [ & ] {
            if ( resetPackItem( &dialog, executor, packId, path, title ) ) {
                reload();
            }
        } );
    // The set's text, as the alternative to the set editor (#257): the editor closes first.
    bool asText = false;
    QObject::connect( addButton( tr( "Edit as Text…" ), QStringLiteral( "packHighlighterSetText" ) ),
                      &QPushButton::clicked, &dialog, [ & ] {
                          asText = true;
                          dialog.reject();
                      } );
    dialog.resize( 760, 560 );

    // A refused save (the pack's checks) keeps the editor open with the edit.
    while ( dialog.exec() == QDialog::Accepted ) {
        QString why;
        const auto text = highlighterSetText( editor->highlighters(), &why );
        if ( text.isEmpty() ) {
            QMessageBox::warning( &dialog, title, why );
            continue;
        }
        if ( text == cilogg::plugins::packcanonical::canonicalHighlightSet( stored ) ) {
            return;
        }
        const auto result = executor( packRequest(
            "pack_edit", packId, { { "path", path }, { "content", QString::fromUtf8( text ) } } ) );
        if ( result.ok() ) {
            return;
        }
        QMessageBox::warning( &dialog, title, result.message );
    }
    if ( asText ) {
        openPackItemEditor( parent, executor, packId, packName, path );
    }
}
} // namespace pluginsui
