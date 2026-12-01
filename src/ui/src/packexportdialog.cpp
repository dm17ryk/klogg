// SPDX-License-Identifier: GPL-3.0-or-later
#include "packexportdialog.h"

#include <QDesktopServices>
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
#include <QUrl>
#include <QVBoxLayout>
#include <optional>

#include "log.h"
#include "packeditors.h"
#include "packexport.h"
#include "previewdecodersettings.h"
#include "previewpackregistry.h"
#include "semanticversion.h"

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
            QLineEdit::Normal, cilogg::plugins::raisedPatchVersion( version ), &ok );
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

namespace {
// A message box whose text comes from a job: plain text, because errors name items from the pack's
// source, which must not be read as rich text (Codex review of #239). Returns the button pressed.
QMessageBox::StandardButton plainMessage( QWidget* parent, QMessageBox::Icon icon, const QString& title,
                                          const QString& text,
                                          QMessageBox::StandardButtons buttons = QMessageBox::Ok )
{
    QMessageBox box( icon, title, text, buttons, parent );
    box.setTextFormat( Qt::PlainText );
    return static_cast<QMessageBox::StandardButton>( box.exec() );
}

// Sign In to GitHub (decided on 2026-11-30): the Git Credential Manager, or a fine-grained token
// with Contents and Pull requests read and write. Runs github_sign_in; `done` gets true on success.
void signInToGitHub( QWidget* parent, QPointer<cilogg::plugins::PluginManager> manager,
                     Executor executor, std::function<void( bool )> done )
{
    QMessageBox choice( QMessageBox::Question, PackExportDialog::tr( "Sign In to GitHub" ),
                        PackExportDialog::tr( "Propose Changes needs a GitHub sign-in with write "
                                              "access to the pack's repository. Sign in through "
                                              "the Git Credential Manager, or with a fine-grained "
                                              "personal access token that has Contents and Pull "
                                              "requests read and write on that repository." ),
                        QMessageBox::Cancel, parent );
    choice.setObjectName( QStringLiteral( "githubSignInChoice" ) );
    auto* manager_ = choice.addButton( PackExportDialog::tr( "Git Credential Manager" ),
                                       QMessageBox::AcceptRole );
    auto* token = choice.addButton( PackExportDialog::tr( "Personal Access Token..." ),
                                    QMessageBox::AcceptRole );
    choice.exec();
    QVariantMap options;
    if ( choice.clickedButton() == manager_ ) {
        options = { { "method", "git-credential-manager" } };
    }
    else if ( choice.clickedButton() == token ) {
        bool ok = false;
        const auto entered = QInputDialog::getText( parent, PackExportDialog::tr( "GitHub Token" ),
                                                    PackExportDialog::tr( "Personal access token:" ),
                                                    QLineEdit::Password, {}, &ok );
        if ( !ok || entered.trimmed().isEmpty() ) {
            done( false );
            return;
        }
        options = { { "method", "personal-access-token" }, { "token", entered.trimmed() } };
    }
    else {
        done( false );
        return;
    }
    const auto started = executor( changesRequest( "github_sign_in", {}, options ) );
    if ( !started.ok() ) {
        QMessageBox::warning( parent, PackExportDialog::tr( "Sign In to GitHub" ), started.message );
        done( false );
        return;
    }
    QPointer<QWidget> owner( parent );
    followJob( parent, manager, started.payload.value( "jobId" ).toString(),
               [ owner, done ]( const QVariantMap& job ) {
                   // Nothing more once the window is gone (Codex review of #237).
                   if ( !owner ) {
                       return;
                   }
                   const bool ok = job.value( "state" ) == QLatin1String( "completed" );
                   if ( !ok ) {
                       plainMessage( owner, QMessageBox::Warning, PackExportDialog::tr( "Sign In to GitHub" ),
                                     job.value( "error" ).toString() );
                   }
                   done( ok );
               } );
}

// The confirmation (design 4.8: target repository, branch name, changed items); the title and
// description as edited, or nothing when cancelled.
std::optional<QPair<QString, QString>> confirmProposal( QWidget* parent, const QString& packName,
                                                        const QVariantMap& plan )
{
    QDialog dialog( parent );
    dialog.setObjectName( QStringLiteral( "packProposeDialog" ) );
    dialog.setWindowTitle( PackExportDialog::tr( "Propose Changes to %1" ).arg( packName ) );
    auto* layout = new QVBoxLayout( &dialog );
    const auto path = plan.value( "path" ).toString();
    auto* where = new QLabel(
        PackExportDialog::tr( "A new branch <b>%1</b> in <b>%2</b>%3, from <b>%4</b>, with one "
                              "commit of these changes, and a pull request into <b>%4</b>:" )
            .arg( plan.value( "branch" ).toString().toHtmlEscaped(),
                  plan.value( "repository" ).toString().toHtmlEscaped(),
                  path.isEmpty() ? QString{}
                                 : PackExportDialog::tr( " (folder %1)" ).arg( path.toHtmlEscaped() ),
                  plan.value( "baseBranch" ).toString().toHtmlEscaped() ),
        &dialog );
    where->setWordWrap( true );
    layout->addWidget( where );
    // What the merge with the source left out (E16e2), said before anything is proposed.
    if ( const auto warning = plan.value( "warning" ).toString(); !warning.isEmpty() ) {
        auto* note = new QLabel( warning, &dialog );
        note->setObjectName( QStringLiteral( "packProposeWarning" ) );
        // Item names come from the pack's source: never read as rich text (Codex review of #239).
        note->setTextFormat( Qt::PlainText );
        note->setWordWrap( true );
        layout->addWidget( note );
    }
    auto* items = new QListWidget( &dialog );
    items->setObjectName( QStringLiteral( "packProposeItems" ) );
    items->setAccessibleName( PackExportDialog::tr( "Changed items" ) );
    for ( const auto& entry : plan.value( "items" ).toList() ) {
        const auto item = entry.toMap();
        items->addItem( QStringLiteral( "%1 %2 (%3)" ).arg( item.value( "kind" ).toString(),
                                                            item.value( "item" ).toString(),
                                                            item.value( "state" ).toString() ) );
    }
    layout->addWidget( items );
    auto* form = new QFormLayout;
    auto* title = new QLineEdit( plan.value( "title" ).toString(), &dialog );
    title->setObjectName( QStringLiteral( "packProposeTitle" ) );
    title->setAccessibleName( PackExportDialog::tr( "Pull request title" ) );
    auto* description = new QPlainTextEdit( plan.value( "description" ).toString(), &dialog );
    description->setObjectName( QStringLiteral( "packProposeDescription" ) );
    description->setAccessibleName( PackExportDialog::tr( "Pull request description" ) );
    form->addRow( PackExportDialog::tr( "Title:" ), title );
    form->addRow( PackExportDialog::tr( "Description:" ), description );
    layout->addLayout( form );
    auto* buttons = new QDialogButtonBox( QDialogButtonBox::Cancel, &dialog );
    auto* propose = buttons->addButton( PackExportDialog::tr( "Propose" ), QDialogButtonBox::AcceptRole );
    propose->setObjectName( QStringLiteral( "packProposeConfirm" ) );
    propose->setDefault( true );
    QObject::connect( buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept );
    QObject::connect( buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject );
    layout->addWidget( buttons );
    dialog.resize( 640, 520 );
    if ( dialog.exec() != QDialog::Accepted ) {
        return std::nullopt;
    }
    return QPair<QString, QString>{ title->text().trimmed(), description->toPlainText() };
}
} // namespace

void proposePackChanges( QWidget* parent, QPointer<cilogg::plugins::PluginManager> manager,
                         Executor executor, const QString& packId, const QString& packName,
                         const QString& version, std::function<void( const QString& )> status )
{
    QPointer<QWidget> owner( parent );
    // The merge window's choices for a source that moved past the installed version (E16e2): the
    // resolutions and the revision they were chosen for, given to every later pack_propose run.
    const auto merge = std::make_shared<QVariantMap>();
    // What failed, said once: sign in and try again, merge, or offer Export Changes.
    const auto failed = [ owner, manager, executor, packId, packName, version, status,
                          merge ]( const QVariantMap& job, auto retry ) {
        if ( !owner ) {
            return;
        }
        const auto result = job.value( "result" ).toMap();
        const auto error = job.value( "error" ).toString();
        if ( needsPackMerge( job ) ) {
            // The update's merge window, worded for the source and without Keep Both; Apply
            // proposes again with its choices.
            const auto revision = result.value( "revision" ).toString();
            const bool applied = openPackMerge(
                owner, packName, job,
                [ merge, revision, retry ]( const QVariantList& resolutions, const AfterPackMerge& ) {
                    *merge = { { "resolutions", resolutions }, { "revision", revision } };
                    retry();
                },
                PackMergeMode::Proposal );
            if ( !applied ) {
                status( error );
            }
            return;
        }
        // Choices made for a source that moved again without new conflicts, or that is back at
        // the installed version, no longer apply: dropped, and the proposal is shown again
        // (independent review of #239). The merge is empty then, so this happens once.
        if ( !merge->isEmpty()
             && ( result.value( "mergeOutdated" ).toBool() || result.value( "nothingToMerge" ).toBool() ) ) {
            merge->clear();
            retry();
            return;
        }
        if ( result.value( "signInNeeded" ).toBool()
             && result.value( "host" ) == QLatin1String( "github.com" ) ) {
            signInToGitHub( owner, manager, executor, [ owner, retry ]( bool signedIn ) {
                if ( signedIn && owner ) {
                    retry();
                }
            } );
            return;
        }
        if ( result.value( "previewOutdated" ).toBool() ) {
            QMessageBox::information( owner, PackExportDialog::tr( "Propose Changes" ),
                                      PackExportDialog::tr( "The pack's source changed since the "
                                                            "preview. Review the proposal again." ) );
            retry();
            return;
        }
        if ( result.value( "exportChanges" ).toBool() ) {
            if ( plainMessage( owner, QMessageBox::Question, PackExportDialog::tr( "Propose Changes" ),
                               error + QStringLiteral( "\n\n" )
                                   + PackExportDialog::tr( "Export your changes now?" ),
                               QMessageBox::Yes | QMessageBox::No )
                 == QMessageBox::Yes ) {
                const auto done = exportPackChanges( owner, executor, packId, packName, version );
                if ( !done.isEmpty() ) {
                    status( done );
                }
            }
            return;
        }
        QString details;
        for ( const auto& entry : result.value( "conflicts" ).toList() ) {
            const auto conflict = entry.toMap();
            details += QStringLiteral( "\n- %1 %2" ).arg( conflict.value( "item" ).toString(),
                                                          conflict.value( "field" ).toString() );
        }
        plainMessage( owner, QMessageBox::Warning, PackExportDialog::tr( "Propose Changes" ), error + details );
        status( error );
    };
    // The flow keeps itself alive only through the jobs it waits for: the function holds a weak
    // reference to itself, each pending callback a strong one (Codex review of #237).
    const auto flow = std::make_shared<std::function<void()>>();
    const std::weak_ptr<std::function<void()>> weakPropose = flow;
    *flow = [ owner, manager, executor, packId, packName, status, failed, merge, weakPropose ] {
        const auto propose = weakPropose.lock();
        if ( !propose || !owner ) {
            return;
        }
        auto previewOptions = *merge;
        previewOptions.insert( "preview", true );
        const auto preview = executor( changesRequest( "pack_propose", packId, previewOptions ) );
        if ( !preview.ok() ) {
            if ( owner ) {
                plainMessage( owner, QMessageBox::Warning, PackExportDialog::tr( "Propose Changes" ),
                              preview.message );
            }
            status( preview.message );
            return;
        }
        status( PackExportDialog::tr( "Reading the pack's source repository..." ) );
        followJob( owner, manager, preview.payload.value( "jobId" ).toString(),
                   [ owner, manager, executor, packId, packName, status, failed, merge,
                     propose ]( const QVariantMap& job ) {
                       if ( !owner ) {
                           return;
                       }
                       if ( job.value( "state" ) != QLatin1String( "completed" ) ) {
                           failed( job, [ propose ] { ( *propose )(); } );
                           return;
                       }
                       const auto chosen = confirmProposal( owner, packName, job.value( "result" ).toMap() );
                       if ( !chosen ) {
                           status( {} );
                           return;
                       }
                       // Bound to what the confirmation showed: a source that moved since makes
                       // the proposal stop and preview again (Codex review of #237).
                       auto confirmOptions = *merge;
                       confirmOptions.insert( "confirm", true );
                       confirmOptions.insert( "title", chosen->first );
                       confirmOptions.insert( "description", chosen->second );
                       confirmOptions.insert( "plan", job.value( "result" ).toMap().value( "plan" ) );
                       const auto started
                           = executor( changesRequest( "pack_propose", packId, confirmOptions ) );
                       if ( !started.ok() ) {
                           plainMessage( owner, QMessageBox::Warning, PackExportDialog::tr( "Propose Changes" ),
                                         started.message );
                           return;
                       }
                       status( PackExportDialog::tr( "Proposing your changes..." ) );
                       followJob( owner, manager, started.payload.value( "jobId" ).toString(),
                                  [ owner, status, failed, propose ]( const QVariantMap& done ) {
                                      if ( !owner ) {
                                          return;
                                      }
                                      if ( done.value( "state" ) != QLatin1String( "completed" ) ) {
                                          failed( done, [ propose ] { ( *propose )(); } );
                                          return;
                                      }
                                      const auto url = done.value( "result" ).toMap().value( "pullRequest" ).toString();
                                      status( PackExportDialog::tr( "Pull request opened: %1" ).arg( url ) );
                                      QMessageBox box( QMessageBox::Information,
                                                       PackExportDialog::tr( "Propose Changes" ),
                                                       PackExportDialog::tr( "The pull request is open:<br><a href=\"%1\">%1</a>" )
                                                           .arg( url.toHtmlEscaped() ),
                                                       QMessageBox::Ok, owner );
                                      box.setObjectName( QStringLiteral( "packProposeDone" ) );
                                      box.setTextFormat( Qt::RichText );
                                      box.setTextInteractionFlags( Qt::TextBrowserInteraction );
                                      auto* open = box.addButton( PackExportDialog::tr( "Open Pull Request" ),
                                                                  QMessageBox::ActionRole );
                                      box.exec();
                                      if ( box.clickedButton() == open ) {
                                          QDesktopServices::openUrl( QUrl( url ) );
                                      }
                                  } );
                   } );
    };
    ( *flow )();
}
} // namespace pluginsui
