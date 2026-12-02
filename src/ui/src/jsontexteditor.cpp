#include "jsontexteditor.h"

#include <QCoreApplication>
#include <QDesktopServices>
#include <QDialog>
#include <QFile>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QStringDecoder>
#include <QTemporaryDir>
#include <QUrl>
#include <QVBoxLayout>

namespace {
QString tr( const char* text )
{
    return QCoreApplication::translate( "JsonTextEditor", text );
}

QPushButton* addButton( QBoxLayout* row, QWidget* parent, const QString& text, const QString& name )
{
    auto* button = new QPushButton( text, parent );
    button->setObjectName( name );
    button->setAccessibleName( QString( text ).remove( QChar( 0x2026 ) ).trimmed() );
    row->addWidget( button );
    return button;
}
ExternalEditorOpener& externalEditorOpener()
{
    static ExternalEditorOpener opener;
    return opener;
}
} // namespace

void setExternalEditorOpener( ExternalEditorOpener opener )
{
    externalEditorOpener() = std::move( opener );
}

bool writeEditedTextFile( const QString& path, const QString& text )
{
    QFile file( path );
    return file.open( QIODevice::WriteOnly ) && file.write( text.toUtf8() ) >= 0;
}

std::optional<QString> readEditedTextFile( const QString& path, QString* error )
{
    QFile file( path );
    if ( !file.open( QIODevice::ReadOnly ) || file.size() > MaxEditedTextBytes ) {
        *error = tr( "Cannot read the edited file (at most 1 MiB)." );
        return std::nullopt;
    }
    // Saved in another encoding, the text would be loaded with replacement characters and saved
    // with them: refused, and the editor keeps what it has.
    auto decoder = QStringDecoder( QStringDecoder::Utf8 );
    const QString text = decoder( file.readAll() );
    if ( decoder.hasError() ) {
        *error = tr( "The edited file is not UTF-8 text. Save it as UTF-8 in the editor and "
                     "reload it." );
        return std::nullopt;
    }
    return text;
}

QVariantMap parseJsonObjectText( const QString& text, QString* error )
{
    QJsonParseError parseError;
    const auto document = QJsonDocument::fromJson( text.toUtf8(), &parseError );
    if ( parseError.error != QJsonParseError::NoError ) {
        *error = tr( "The text is not valid JSON: %1 (at character %2)." )
                     .arg( parseError.errorString() )
                     .arg( parseError.offset );
        return {};
    }
    if ( !document.isObject() ) {
        *error = tr( "The text must be one JSON object." );
        return {};
    }
    return document.object().toVariantMap();
}

QString jsonObjectText( const QVariantMap& map )
{
    return QString::fromUtf8(
        QJsonDocument( QJsonObject::fromVariantMap( map ) ).toJson( QJsonDocument::Indented ) );
}

std::optional<QString> editJsonText( QWidget* parent, const QString& title, const QString& text,
                                     const std::function<QString( const QString& )>& check )
{
    QDialog dialog( parent );
    dialog.setObjectName( "jsonTextEditor" );
    dialog.setWindowTitle( title );
    auto* layout = new QVBoxLayout( &dialog );
    auto* note = new QLabel( tr( "Apply loads the JSON into the form; OK in the form saves it." ),
                             &dialog );
    note->setWordWrap( true );
    layout->addWidget( note );
    auto* editor = new QPlainTextEdit( &dialog );
    editor->setObjectName( "jsonTextEditorText" );
    editor->setAccessibleName( tr( "JSON" ) );
    editor->setFont( QFontDatabase::systemFont( QFontDatabase::FixedFont ) );
    editor->setLineWrapMode( QPlainTextEdit::NoWrap );
    editor->setPlainText( text );
    layout->addWidget( editor, 1 );
    auto* row = new QHBoxLayout;
    layout->addLayout( row );
    auto* external
        = addButton( row, &dialog, tr( "Open in External Editor" ), "jsonTextEditorExternal" );
    auto* reload = addButton( row, &dialog, tr( "Reload From External Editor" ),
                              "jsonTextEditorReload" );
    reload->setEnabled( false );
    row->addStretch( 1 );
    auto* apply = addButton( row, &dialog, tr( "Apply" ), "jsonTextEditorApply" );
    auto* cancel = addButton( row, &dialog, tr( "Cancel" ), "jsonTextEditorCancel" );
    apply->setDefault( true );

    QTemporaryDir folder;
    const auto externalFile = folder.filePath( QStringLiteral( "item.json" ) );
    QObject::connect( external, &QPushButton::clicked, &dialog, [ & ] {
        if ( !folder.isValid() || !writeEditedTextFile( externalFile, editor->toPlainText() ) ) {
            QMessageBox::warning( &dialog, title, tr( "Cannot write the file for the editor." ) );
            return;
        }
        const auto& opener = externalEditorOpener();
        if ( !( opener ? opener( externalFile )
                       : QDesktopServices::openUrl( QUrl::fromLocalFile( externalFile ) ) ) ) {
            QMessageBox::warning( &dialog, title, tr( "Cannot open the external editor." ) );
        }
        reload->setEnabled( true );
    } );
    QObject::connect( reload, &QPushButton::clicked, &dialog, [ & ] {
        QString error;
        if ( const auto edited = readEditedTextFile( externalFile, &error ) ) {
            editor->setPlainText( *edited );
        }
        else {
            QMessageBox::warning( &dialog, title, error );
        }
    } );
    std::optional<QString> result;
    QObject::connect( apply, &QPushButton::clicked, &dialog, [ & ] {
        const auto edited = editor->toPlainText();
        const auto error = check ? check( edited ) : QString{};
        if ( !error.isEmpty() ) {
            QMessageBox::warning( &dialog, title, error );
            return;
        }
        result = edited;
        dialog.accept();
    } );
    QObject::connect( cancel, &QPushButton::clicked, &dialog, &QDialog::reject );
    dialog.resize( 720, 560 );
    dialog.exec();
    return result;
}
