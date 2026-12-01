#include "packitemforms.h"

#include "actioneditdialog.h"
#include "jsontexteditor.h"
#include "log.h"
#include "packeditors.h"
#include "responseeditdialog.h"
#include <QCoreApplication>
#include <QJsonDocument>
#include <QMessageBox>
#include <QPushButton>
#include <QSet>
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
        // Within an object (match, response, parameters) only what changed, too.
        if ( value.typeId() == QMetaType::QVariantMap && result.value( key ).isObject() ) {
            result.insert( key, packItemWithEdit( result.value( key ).toObject(),
                                                  before.value( key ).toMap(), value.toMap() ) );
            continue;
        }
        result.insert( key, QJsonValue::fromVariant( value ) );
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
} // namespace pluginsui
