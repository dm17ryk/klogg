// SPDX-License-Identifier: GPL-3.0-or-later
#include "packexportdialog.h"

#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSplitter>
#include <QTreeWidget>
#include <QVBoxLayout>

#include "log.h"
#include "packexport.h"
#include "previewdecodersettings.h"
#include "previewpackregistry.h"

namespace {
constexpr int SelectorRole = Qt::UserRole;
constexpr int KindRole = Qt::UserRole + 1;

QString kindLabel( const QString& kind )
{
    if ( kind == QLatin1String( "previews" ) ) {
        return PackExportDialog::tr( "Previews" );
    }
    if ( kind == QLatin1String( "filters" ) ) {
        return PackExportDialog::tr( "Filters" );
    }
    if ( kind == QLatin1String( "highlights" ) ) {
        return PackExportDialog::tr( "Highlighter sets" );
    }
    if ( kind == QLatin1String( "actions" ) ) {
        return PackExportDialog::tr( "Actions" );
    }
    if ( kind == QLatin1String( "responses" ) ) {
        return PackExportDialog::tr( "Automatic responses" );
    }
    if ( kind == QLatin1String( "lua" ) ) {
        return PackExportDialog::tr( "Lua files" );
    }
    return PackExportDialog::tr( "Python files" );
}

QLineEdit* field( QWidget* parent, const QString& name, const QString& accessible,
                  const QString& placeholder = {} )
{
    auto* edit = new QLineEdit( parent );
    edit->setObjectName( name );
    edit->setAccessibleName( accessible );
    edit->setPlaceholderText( placeholder );
    return edit;
}
} // namespace

PackExportDialog::PackExportDialog( pluginsui::Executor executor, QWidget* parent,
                                    const QString& kind )
    : QDialog( parent )
    , executor_( std::move( executor ) )
{
    setObjectName( QStringLiteral( "packExportDialog" ) );
    setWindowTitle( tr( "Export as Pack" ) );
    auto* layout = new QVBoxLayout( this );
    auto* intro = new QLabel(
        tr( "Choose your items, and items of installed packs as they are now (with your edits), "
            "to share as a configuration pack. Previews bring the blocks they need and responses "
            "the actions they run; responses arrive switched off. Your preferences and session "
            "are not included." ),
        this );
    intro->setWordWrap( true );
    layout->addWidget( intro );

    items_ = new QTreeWidget( this );
    items_->setObjectName( QStringLiteral( "packExportItems" ) );
    items_->setAccessibleName( tr( "Items to export" ) );
    items_->setHeaderLabels( { tr( "Item" ), tr( "From" ) } );
    items_->header()->setStretchLastSection( true );
    layout->addWidget( items_, 1 );

    auto* fileRow = new QHBoxLayout;
    auto* addFileButton = new QPushButton( tr( "Add Lua or Python File..." ), this );
    addFileButton->setObjectName( QStringLiteral( "packExportAddFile" ) );
    addFileButton->setAccessibleName( tr( "Add Lua or Python File" ) );
    fileRow->addWidget( addFileButton );
    fileRow->addStretch();
    layout->addLayout( fileRow );

    auto* form = new QFormLayout;
    id_ = field( this, QStringLiteral( "packExportId" ), tr( "Pack ID" ),
                 QStringLiteral( "org.example.my-pack" ) );
    name_ = field( this, QStringLiteral( "packExportName" ), tr( "Pack name" ) );
    version_ = field( this, QStringLiteral( "packExportVersion" ), tr( "Pack version" ) );
    version_->setText( QStringLiteral( "1.0.0" ) );
    description_ = field( this, QStringLiteral( "packExportDescription" ), tr( "Pack description" ) );
    form->addRow( tr( "ID:" ), id_ );
    form->addRow( tr( "Name:" ), name_ );
    form->addRow( tr( "Version:" ), version_ );
    form->addRow( tr( "Description:" ), description_ );
    auto* outputRow = new QHBoxLayout;
    output_ = field( this, QStringLiteral( "packExportOutput" ), tr( "Output" ),
                     tr( "A .zip file, or a new or empty folder" ) );
    auto* zipButton = new QPushButton( tr( "Zip..." ), this );
    zipButton->setObjectName( QStringLiteral( "packExportZip" ) );
    zipButton->setAccessibleName( tr( "Choose a zip file" ) );
    auto* folderButton = new QPushButton( tr( "Folder..." ), this );
    folderButton->setObjectName( QStringLiteral( "packExportFolder" ) );
    folderButton->setAccessibleName( tr( "Choose a folder" ) );
    outputRow->addWidget( output_, 1 );
    outputRow->addWidget( zipButton );
    outputRow->addWidget( folderButton );
    form->addRow( tr( "Output:" ), outputRow );
    layout->addLayout( form );

    auto* buttons = new QDialogButtonBox( QDialogButtonBox::Cancel, this );
    auto* exportButton = buttons->addButton( tr( "Export" ), QDialogButtonBox::AcceptRole );
    exportButton->setObjectName( QStringLiteral( "packExportRun" ) );
    exportButton->setDefault( true );
    layout->addWidget( buttons );

    connect( addFileButton, &QPushButton::clicked, this, [ this ] {
        for ( const auto& path : QFileDialog::getOpenFileNames(
                  this, tr( "Add Lua or Python Files" ), {},
                  tr( "Lua and Python files (*.lua *.py)" ) ) ) {
            addFile( path );
        }
    } );
    connect( zipButton, &QPushButton::clicked, this, [ this ] { chooseOutput( true ); } );
    connect( folderButton, &QPushButton::clicked, this, [ this ] { chooseOutput( false ); } );
    connect( buttons, &QDialogButtonBox::rejected, this, &QDialog::reject );
    connect( buttons, &QDialogButtonBox::accepted, this, [ this ] { exportPack(); } );

    populate( kind );
    resize( 640, 640 );
}

QTreeWidgetItem* PackExportDialog::group( const QString& kind ) const
{
    for ( int index = 0; index < items_->topLevelItemCount(); ++index ) {
        auto* item = items_->topLevelItem( index );
        if ( item->data( 0, KindRole ).toString() == kind ) {
            return item;
        }
    }
    return nullptr;
}

void PackExportDialog::populate( const QString& kind )
{
    for ( const auto& itemKind : PackExport::itemKinds() ) {
        auto* top = new QTreeWidgetItem( items_, { kindLabel( itemKind ) } );
        top->setData( 0, KindRole, itemKind );
        top->setFlags( top->flags() | Qt::ItemIsAutoTristate | Qt::ItemIsUserCheckable );
        top->setCheckState( 0, Qt::Unchecked );
    }
    const auto add = [ this ]( const QString& itemKind, const QString& label, const QString& from,
                               const QVariant& selector, const QString& tip = {} ) {
        auto* item = new QTreeWidgetItem( group( itemKind ), { label, from } );
        item->setFlags( item->flags() | Qt::ItemIsUserCheckable );
        item->setCheckState( 0, Qt::Unchecked );
        item->setData( 0, SelectorRole, selector );
        item->setData( 0, KindRole, itemKind );
        item->setToolTip( 0, tip.isEmpty() ? label : tip );
        return item;
    };
    const auto mine = tr( "Yours" );
    const auto sources = PackExport::liveSources();
    for ( const auto& preview : sources.previews ) {
        add( QStringLiteral( "previews" ), preview.name, mine, preview.name );
    }
    for ( const auto& filter : sources.filters ) {
        add( QStringLiteral( "filters" ), filter.name, mine, filter.id );
    }
    for ( const auto& set : sources.highlighterSets ) {
        add( QStringLiteral( "highlights" ), set.name(), mine, set.id() );
    }
    for ( const auto& action : sources.actions ) {
        add( QStringLiteral( "actions" ), action.name, mine, action.id );
    }
    for ( const auto& response : sources.responses ) {
        add( QStringLiteral( "responses" ), response.name, mine, response.id );
    }
    for ( const auto& script : PreviewDecoderSettings::instance().configuration().value( "lua" ).toList() ) {
        const auto path = QFileInfo( script.toString() ).absoluteFilePath();
        add( QStringLiteral( "lua" ), QFileInfo( path ).fileName(), mine, path,
             QDir::toNativeSeparators( path ) );
    }

    // The installed packs, enabled or not, as they are now.
    CommanderRequest request;
    request.action = CommanderAction::GetPlugins;
    request.origin = CommanderOriginGui;
    const auto plugins = executor_ ? executor_( request ) : CommanderResult{};
    for ( const auto& entry : plugins.payload.value( "plugins" ).toList() ) {
        const auto plugin = entry.toMap();
        if ( plugin.value( "kind" ).toString() != QLatin1String( "config-pack" ) ) {
            continue;
        }
        const auto packId = plugin.value( "id" ).toString();
        QString error;
        const auto pack = PreviewPackRegistry::instance().snapshotOfPack( packId, &error );
        if ( !pack ) {
            LOG_WARNING << "Export as Pack: pack not listed id=" << packId << " " << error;
            continue;
        }
        const auto from = pack->name.isEmpty() ? packId : pack->name;
        const auto tip = tr( "%1, as it is now (with your edits)" );
        const auto selector = [ &packId ]( const QString& key, const QVariant& value ) {
            return QVariantMap{ { "pack", packId }, { key, value } };
        };
        for ( const auto& preview : pack->previews.previews ) {
            add( QStringLiteral( "previews" ), preview.name, from,
                 selector( QStringLiteral( "name" ), preview.name ), tip.arg( preview.name ) );
        }
        for ( const auto& listed : pack->filters ) {
            add( QStringLiteral( "filters" ), listed.filter.name, from,
                 selector( QStringLiteral( "id" ), listed.filter.id ), tip.arg( listed.filter.name ) );
        }
        for ( const auto& listed : pack->highlighterSets ) {
            add( QStringLiteral( "highlights" ), listed.set.name(), from,
                 selector( QStringLiteral( "id" ), listed.set.id() ), tip.arg( listed.set.name() ) );
        }
        for ( const auto& action : pack->actions ) {
            add( QStringLiteral( "actions" ), action.name, from,
                 selector( QStringLiteral( "id" ), action.id ), tip.arg( action.name ) );
        }
        for ( const auto& response : pack->responses ) {
            add( QStringLiteral( "responses" ), response.name, from,
                 selector( QStringLiteral( "id" ), response.id ), tip.arg( response.name ) );
        }
        const QDir root( pack->root );
        for ( const auto& file : pack->luaFiles ) {
            const auto relative = root.relativeFilePath( file );
            add( QStringLiteral( "lua" ), relative, from, selector( QStringLiteral( "file" ), relative ),
                 tip.arg( relative ) );
        }
        for ( const auto& module : pack->pythonModules ) {
            const auto relative = module.toMap().value( "module" ).toString();
            add( QStringLiteral( "python" ), relative, from,
                 selector( QStringLiteral( "file" ), relative ), tip.arg( relative ) );
        }
    }
    for ( int index = 0; index < items_->topLevelItemCount(); ++index ) {
        auto* top = items_->topLevelItem( index );
        top->setText( 0, QStringLiteral( "%1 (%2)" ).arg( kindLabel( top->data( 0, KindRole ).toString() ) )
                             .arg( top->childCount() ) );
        top->setExpanded( kind.isEmpty() || top->data( 0, KindRole ).toString() == kind );
    }
    items_->resizeColumnToContents( 0 );
}

void PackExportDialog::addFile( const QString& path )
{
    const QFileInfo info( path );
    const auto kind = info.suffix().compare( QStringLiteral( "py" ), Qt::CaseInsensitive ) == 0
                          ? QStringLiteral( "python" )
                          : QStringLiteral( "lua" );
    auto* top = group( kind );
    auto* item = new QTreeWidgetItem( top, { info.fileName(), tr( "Yours" ) } );
    item->setFlags( item->flags() | Qt::ItemIsUserCheckable );
    item->setData( 0, SelectorRole, info.absoluteFilePath() );
    item->setData( 0, KindRole, kind );
    item->setToolTip( 0, QDir::toNativeSeparators( info.absoluteFilePath() ) );
    item->setCheckState( 0, Qt::Checked );
    top->setExpanded( true );
}

QVariantMap PackExportDialog::options() const
{
    QVariantMap options{ { "id", id_->text().trimmed() },
                         { "name", name_->text().trimmed() },
                         { "version", version_->text().trimmed() },
                         { "output", output_->text().trimmed() } };
    if ( !description_->text().trimmed().isEmpty() ) {
        options.insert( "description", description_->text().trimmed() );
    }
    for ( int index = 0; index < items_->topLevelItemCount(); ++index ) {
        const auto* top = items_->topLevelItem( index );
        QVariantList selectors;
        for ( int child = 0; child < top->childCount(); ++child ) {
            if ( top->child( child )->checkState( 0 ) == Qt::Checked ) {
                selectors.append( top->child( child )->data( 0, SelectorRole ) );
            }
        }
        if ( !selectors.isEmpty() ) {
            options.insert( top->data( 0, KindRole ).toString(), selectors );
        }
    }
    return options;
}

void PackExportDialog::chooseOutput( bool zip )
{
    const auto current = output_->text().trimmed();
    const auto chosen
        = zip ? QFileDialog::getSaveFileName( this, tr( "Export Pack as Zip" ),
                                              current.isEmpty() ? id_->text().trimmed() + ".zip"
                                                                : current,
                                              tr( "Pack zip (*.zip)" ) )
              : QFileDialog::getExistingDirectory( this, tr( "Export Pack to a Folder" ), current );
    if ( !chosen.isEmpty() ) {
        output_->setText( QDir::toNativeSeparators( chosen ) );
    }
}

QString PackExportDialog::exportPack()
{
    CommanderRequest request;
    request.action = CommanderAction::PluginManage;
    request.pluginOperation = QStringLiteral( "pack_export" );
    request.pluginArguments = options();
    request.origin = CommanderOriginGui;
    auto output = request.pluginArguments.value( "output" ).toString();
    if ( !output.isEmpty() ) {
        request.pluginArguments.insert( "output", QDir::fromNativeSeparators( output ) );
    }
    const auto result = executor_ ? executor_( request ) : CommanderResult{};
    if ( !result.ok() || !executor_ ) {
        const auto error = result.message.isEmpty() ? tr( "The pack could not be exported." )
                                                    : result.message;
        QMessageBox::warning( this, tr( "Export as Pack" ), error );
        return error;
    }
    QMessageBox::information(
        this, tr( "Export as Pack" ),
        tr( "The pack was written to %1. Publish it with build_catalog.py in a pack repository, "
            "or install it on another computer as a local zip." )
            .arg( result.payload.value( "path" ).toString() ) );
    accept();
    return {};
}

namespace pluginsui {
void openPackExport( QWidget* parent, Executor executor, const QString& kind )
{
    PackExportDialog dialog( std::move( executor ), parent, kind );
    dialog.exec();
}

namespace {
CommanderRequest changesRequest( const QString& operation, const QString& packId,
                                 const QVariantMap& options = {} )
{
    CommanderRequest request;
    request.action = CommanderAction::PluginManage;
    request.pluginOperation = operation;
    request.pluginId = packId;
    request.pluginArguments = options;
    request.origin = CommanderOriginGui;
    return request;
}
} // namespace

QString raisedPackVersion( const QString& version )
{
    static const QRegularExpression core( QStringLiteral( "^(\\d+)\\.(\\d+)\\.(\\d+)" ) );
    const auto match = core.match( version );
    return match.hasMatch() ? QStringLiteral( "%1.%2.%3" )
                                  .arg( match.captured( 1 ), match.captured( 2 ) )
                                  .arg( match.captured( 3 ).toLongLong() + 1 )
                            : QString{};
}

QString exportPackChanges( QWidget* parent, Executor executor, const QString& packId,
                           const QString& packName, const QString& version )
{
    QMessageBox choice( QMessageBox::Question, PackExportDialog::tr( "Export Changes" ),
                        PackExportDialog::tr( "Export your changes of %1 as a patch the pack's "
                                              "maintainer applies with git apply in the pack's "
                                              "folder, or as the pack itself with your changes "
                                              "and a raised version?" )
                            .arg( packName ),
                        QMessageBox::Cancel, parent );
    choice.setObjectName( QStringLiteral( "packExportChangesChoice" ) );
    auto* patchButton
        = choice.addButton( PackExportDialog::tr( "Patch..." ), QMessageBox::AcceptRole );
    patchButton->setObjectName( QStringLiteral( "packExportChangesPatch" ) );
    auto* packButton = choice.addButton( PackExportDialog::tr( "Pack with a Raised Version..." ),
                                         QMessageBox::AcceptRole );
    packButton->setObjectName( QStringLiteral( "packExportChangesPack" ) );
    choice.exec();
    QVariantMap options;
    if ( choice.clickedButton() == patchButton ) {
        const auto path = QFileDialog::getSaveFileName(
            parent, PackExportDialog::tr( "Export Changes as a Patch" ),
            QStringLiteral( "%1-changes.patch" ).arg( packId ),
            PackExportDialog::tr( "Patches (*.patch *.diff)" ) );
        if ( path.isEmpty() ) {
            return {};
        }
        options = { { "output", path }, { "as", "patch" } };
    }
    else if ( choice.clickedButton() == packButton ) {
        bool ok = false;
        const auto raised = QInputDialog::getText(
            parent, PackExportDialog::tr( "Pack with a Raised Version" ),
            PackExportDialog::tr( "Version of the exported pack (installed: %1):" ).arg( version ),
            QLineEdit::Normal, raisedPackVersion( version ), &ok );
        if ( !ok || raised.trimmed().isEmpty() ) {
            return {};
        }
        const auto path = QFileDialog::getSaveFileName(
            parent, PackExportDialog::tr( "Export the Pack with Your Changes" ),
            QStringLiteral( "%1-%2.zip" ).arg( packId, raised.trimmed() ),
            PackExportDialog::tr( "Pack zip (*.zip)" ) );
        if ( path.isEmpty() ) {
            return {};
        }
        options = { { "output", path }, { "as", "pack" }, { "version", raised.trimmed() } };
    }
    else {
        return {};
    }
    const auto result = executor( changesRequest( "pack_export_changes", packId, options ) );
    if ( !result.ok() ) {
        QMessageBox::warning( parent, PackExportDialog::tr( "Export Changes" ), result.message );
        return result.message;
    }
    return PackExportDialog::tr( "Your changes of %1 were written to %2." )
        .arg( packName, result.payload.value( "path" ).toString() );
}

void openPackChanges( QWidget* parent, Executor executor, const QString& packId,
                      const QString& packName )
{
    const auto changes = executor( changesRequest( "pack_changes", packId ) );
    if ( !changes.ok() ) {
        QMessageBox::warning( parent, PackExportDialog::tr( "View Changes" ), changes.message );
        return;
    }
    QDialog dialog( parent );
    dialog.setObjectName( QStringLiteral( "packChangesDialog" ) );
    dialog.setWindowTitle( PackExportDialog::tr( "Local Changes of %1" ).arg( packName ) );
    auto* layout = new QVBoxLayout( &dialog );
    auto* intro = new QLabel( PackExportDialog::tr( "What differs from the installed version %1: "
                                                    "each item by field (one per line) or by "
                                                    "line, and the whole patch Export Changes "
                                                    "writes." )
                                  .arg( changes.payload.value( "version" ).toString() ),
                              &dialog );
    intro->setWordWrap( true );
    layout->addWidget( intro );
    auto* splitter = new QSplitter( &dialog );
    auto* items = new QListWidget( splitter );
    items->setObjectName( QStringLiteral( "packChangesItems" ) );
    items->setAccessibleName( PackExportDialog::tr( "Changed items" ) );
    auto* text = new QPlainTextEdit( splitter );
    text->setObjectName( QStringLiteral( "packChangesDiff" ) );
    text->setAccessibleName( PackExportDialog::tr( "Changes" ) );
    text->setReadOnly( true );
    text->setLineWrapMode( QPlainTextEdit::NoWrap );
    text->setFont( QFontDatabase::systemFont( QFontDatabase::FixedFont ) );
    auto* whole = new QListWidgetItem( PackExportDialog::tr( "Whole patch" ), items );
    whole->setData( Qt::UserRole, changes.payload.value( "patch" ) );
    for ( const auto& entry : changes.payload.value( "files" ).toList() ) {
        const auto file = entry.toMap();
        auto* item = new QListWidgetItem( QStringLiteral( "%1 %2 (%3)" ).arg(
                                              file.value( "kind" ).toString(),
                                              file.value( "item" ).toString(),
                                              file.value( "state" ).toString() ),
                                          items );
        item->setData( Qt::UserRole, file.value( "diff" ) );
    }
    QObject::connect( items, &QListWidget::currentItemChanged, text,
                      [ text ]( QListWidgetItem* current ) {
                          text->setPlainText( current ? current->data( Qt::UserRole ).toString()
                                                      : QString{} );
                      } );
    items->setCurrentRow( items->count() > 1 ? 1 : 0 );
    splitter->setStretchFactor( 1, 3 );
    layout->addWidget( splitter, 1 );
    auto* buttons = new QDialogButtonBox( QDialogButtonBox::Close, &dialog );
    auto* exportButton = buttons->addButton( PackExportDialog::tr( "Export Changes..." ),
                                             QDialogButtonBox::ActionRole );
    exportButton->setObjectName( QStringLiteral( "packChangesExport" ) );
    exportButton->setEnabled( items->count() > 1 );
    auto* status = new QLabel( &dialog );
    status->setWordWrap( true );
    layout->addWidget( status );
    layout->addWidget( buttons );
    QObject::connect( buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject );
    const auto version = changes.payload.value( "version" ).toString();
    QObject::connect( exportButton, &QPushButton::clicked, &dialog,
                      [ &dialog, executor, packId, packName, version, status ] {
                          const auto done
                              = exportPackChanges( &dialog, executor, packId, packName, version );
                          if ( !done.isEmpty() ) {
                              status->setText( done );
                          }
                      } );
    dialog.resize( 900, 600 );
    dialog.exec();
}
} // namespace pluginsui
