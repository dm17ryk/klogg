// Local setup help on the AI preferences page (#311): find a model server already running on this
// PC, fill in the local endpoint from it, and show which models suit the machine. The detection
// itself is AiService's, shared with the ai_detect_local command.
#include "aisettingswidget.h"

#include <QCheckBox>
#include <QComboBox>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTreeWidget>
#include <QVBoxLayout>

#include "aiservice.h"

using namespace cilogg::ai;

namespace {
QString gigabytes( quint64 bytes )
{
    return QString::number( static_cast<double>( bytes ) / ( 1024.0 * 1024.0 * 1024.0 ), 'f', 1 );
}

QString link( const QString& url, const QString& text )
{
    return QStringLiteral( "<a href=\"%1\">%2</a>" ).arg( url.toHtmlEscaped(), text.toHtmlEscaped() );
}

// The detected server a list row stands for, or nullptr.
const DetectedServer* serverOf( const QTreeWidgetItem* item )
{
    const auto& servers = AiService::instance().localSetup().detection.servers;
    if ( !item ) {
        return nullptr;
    }
    const auto index = static_cast<size_t>( item->data( 0, Qt::UserRole ).toULongLong() );
    return index < servers.size() ? &servers[ index ] : nullptr;
}
} // namespace

void AiSettingsWidget::buildLocalSetup( QVBoxLayout* layout )
{
    localSetupGroup_ = new QGroupBox( tr( "Local setup help" ) );
    localSetupGroup_->setObjectName( QStringLiteral( "aiLocalSetupGroup" ) );
    auto* setup = new QVBoxLayout( localSetupGroup_ );

    auto* findRow = new QHBoxLayout;
    findLocalButton_ = new QPushButton( tr( "Find local servers" ) );
    findLocalButton_->setObjectName( QStringLiteral( "aiFindLocalButton" ) );
    findLocalButton_->setToolTip(
        tr( "Looks for colibri, llama.cpp llama-server, Ollama and LM Studio on this PC "
            "(127.0.0.1 only: their default ports and the local endpoint address)." ) );
    findRow->addWidget( findLocalButton_ );
    localSetupStatus_ = new QLabel;
    localSetupStatus_->setObjectName( QStringLiteral( "aiLocalSetupStatus" ) );
    localSetupStatus_->setWordWrap( true );
    findRow->addWidget( localSetupStatus_, 1 );
    setup->addLayout( findRow );

    localServersList_ = new QTreeWidget;
    localServersList_->setObjectName( QStringLiteral( "aiLocalServersList" ) );
    localServersList_->setHeaderLabels( { tr( "Server" ), tr( "Address" ), tr( "Models" ) } );
    localServersList_->setRootIsDecorated( false );
    localServersList_->setSelectionMode( QAbstractItemView::SingleSelection );
    localServersList_->header()->setStretchLastSection( true );
    localServersList_->setMaximumHeight( 110 );
    setup->addWidget( localServersList_ );

    auto* useRow = new QHBoxLayout;
    useRow->addWidget( new QLabel( tr( "Model:" ) ) );
    detectedModelBox_ = new QComboBox;
    detectedModelBox_->setObjectName( QStringLiteral( "aiDetectedModelBox" ) );
    useRow->addWidget( detectedModelBox_, 1 );
    useServerButton_ = new QPushButton( tr( "Use this server" ) );
    useServerButton_->setObjectName( QStringLiteral( "aiUseServerButton" ) );
    useServerButton_->setToolTip( tr( "Fills in the local endpoint; OK saves it." ) );
    useRow->addWidget( useServerButton_ );
    setup->addLayout( useRow );

    machineLabel_ = new QLabel;
    machineLabel_->setObjectName( QStringLiteral( "aiMachineLabel" ) );
    machineLabel_->setWordWrap( true );
    machineLabel_->setTextFormat( Qt::RichText );
    machineLabel_->setOpenExternalLinks( true );
    machineLabel_->setTextInteractionFlags( Qt::TextBrowserInteraction );
    setup->addWidget( machineLabel_ );

    layout->addWidget( localSetupGroup_ );

    connect( findLocalButton_, &QPushButton::clicked, this, &AiSettingsWidget::findLocalServers );
    connect( localServersList_, &QTreeWidget::currentItemChanged, this,
             &AiSettingsWidget::showDetectedModels );
    connect( useServerButton_, &QPushButton::clicked, this, &AiSettingsWidget::useDetectedServer );
}

QString AiSettingsWidget::localSetupText() const
{
    return localSetupStatus_->text();
}

QString AiSettingsWidget::machineText() const
{
    return machineLabel_->text();
}

void AiSettingsWidget::findLocalServers()
{
    AiService::instance().startLocalDetection();
}

void AiSettingsWidget::showLocalSetup()
{
    const auto& setup = AiService::instance().localSetup();
    using State = AiService::LocalSetup::State;
    findLocalButton_->setEnabled( setup.state != State::Running );
    if ( setup.state == State::Running ) {
        localSetupStatus_->setText( tr( "Looking for local servers..." ) );
        return;
    }

    // The rows are rebuilt: the server chosen before stays chosen when it is still there.
    const auto previous
        = localServersList_->currentItem() ? localServersList_->currentItem()->text( 1 ) : QString{};
    {
        const QSignalBlocker blocker( localServersList_ );
        localServersList_->clear();
        const auto& servers = setup.detection.servers;
        for ( size_t index = 0; index < servers.size(); ++index ) {
            const auto& server = servers[ index ];
            const auto* engine = findLocalEngine( server.engineId );
            auto name = engine ? engine->name : tr( "OpenAI-compatible server" );
            if ( !server.identified ) {
                name = tr( "%1 (by its port)" ).arg( name );
            }
            if ( !server.version.isEmpty() ) {
                name += QLatin1Char( ' ' ) + server.version;
            }
            const auto models = server.models.empty() ? tr( "none loaded" )
                                                      : QString::number( server.models.size() );
            auto* item = new QTreeWidgetItem( localServersList_, { name, server.baseUrl, models } );
            item->setData( 0, Qt::UserRole, static_cast<qulonglong>( index ) );
            if ( server.baseUrl == previous ) {
                localServersList_->setCurrentItem( item );
            }
        }
        if ( !localServersList_->currentItem() && localServersList_->topLevelItemCount() > 0 ) {
            localServersList_->setCurrentItem( localServersList_->topLevelItem( 0 ) );
        }
    }
    showDetectedModels();

    const auto found = static_cast<int>( setup.detection.servers.size() );
    if ( setup.state == State::Idle ) {
        localSetupStatus_->setText( tr( "Nothing is probed until you press the button." ) );
    }
    else if ( found == 0 ) {
        localSetupStatus_->setText(
            tr( "No local server found. Start one (see the links below), then search again." ) );
    }
    else {
        localSetupStatus_->setText( tr( "Found %n local server(s).", "", found ) );
    }

    if ( setup.state != State::Done ) {
        machineLabel_->clear();
        return;
    }
    QStringList parts;
    const auto& machine = setup.machine;
    QString gpu;
    if ( machine.unifiedMemory ) {
        gpu = tr( "%1, sharing the RAM" ).arg( machine.gpuName.toHtmlEscaped() );
    }
    else if ( machine.gpuMemoryBytes > 0 ) {
        gpu = tr( "%1 with %2 GB" )
                  .arg( machine.gpuName.toHtmlEscaped(), gigabytes( machine.gpuMemoryBytes ) );
    }
    else {
        gpu = tr( "no GPU memory reported" );
    }
    parts.append( tr( "<b>This PC:</b> %1 GB of RAM; %2." ).arg( gigabytes( machine.ramBytes ), gpu ) );
    if ( setup.recommendations.empty() ) {
        parts.append( tr( "No model of the catalog fits this PC." ) );
    }
    else {
        QStringList items;
        for ( const auto& recommendation : setup.recommendations ) {
            const auto& model = recommendation.model;
            auto item = QStringLiteral( "<b>%1</b>: %2" )
                            .arg( model.name.toHtmlEscaped(), recommendation.reason.toHtmlEscaped() );
            QStringList ways;
            for ( auto it = model.get.cbegin(); it != model.get.cend(); ++it ) {
                ways.append( QStringLiteral( "<code>%1</code>" ).arg( it.value().toHtmlEscaped() ) );
            }
            if ( !ways.isEmpty() ) {
                item += QStringLiteral( "<br>" ) + tr( "Get it: %1" ).arg( ways.join( tr( " or " ) ) );
            }
            if ( !model.url.isEmpty() ) {
                item += QLatin1Char( ' ' ) + link( model.url, tr( "model page" ) );
            }
            items.append( QStringLiteral( "<li>%1</li>" ).arg( item ) );
        }
        parts.append( tr( "Recommended:" ) + QStringLiteral( "<ul>%1</ul>" ).arg( items.join( QString{} ) ) );
    }
    QStringList engines;
    for ( const auto& engine : knownLocalEngines() ) {
        engines.append( link( engine.setupUrl, engine.name ) );
    }
    parts.append( tr( "Set up an engine: %1" ).arg( engines.join( QStringLiteral( " &middot; " ) ) ) );
    if ( !setup.catalogWarning.isEmpty() ) {
        parts.append( setup.catalogWarning.toHtmlEscaped() );
    }
    machineLabel_->setText( parts.join( QStringLiteral( "<br>" ) ) );
}

void AiSettingsWidget::showDetectedModels()
{
    detectedModelBox_->clear();
    const auto* server = serverOf( localServersList_->currentItem() );
    if ( server ) {
        for ( const auto& model : server->models ) {
            if ( model.embedding ) {
                continue; // not a chat model
            }
            detectedModelBox_->addItem( model.details.isEmpty()
                                            ? model.id
                                            : QStringLiteral( "%1 (%2)" ).arg( model.id, model.details ),
                                        model.id );
        }
    }
    useServerButton_->setEnabled( detectedModelBox_->count() > 0 );
}

void AiSettingsWidget::useDetectedServer()
{
    const auto* server = serverOf( localServersList_->currentItem() );
    if ( !server || detectedModelBox_->currentIndex() < 0 ) {
        return;
    }
    // Copies: filling the fields below can run code that reads the setup again.
    const auto baseUrl = server->baseUrl;
    const auto protocol = server->protocol;
    const auto decide = server->decide;
    const auto model = detectedModelBox_->currentData().toString();
    providerBox_->setCurrentIndex( providerBox_->findData( providerKindId( ProviderKind::LocalEndpoint ) ) );
    localUrlEdit_->setText( baseUrl );
    localProtocolBox_->setCurrentIndex( localProtocolBox_->findData( protocolId( protocol ) ) );
    localModelEdit_->setText( model );
    localDecideBox_->setChecked( decide );
    testResultShown_ = false;
    testResultLabel_->setText(
        tr( "Filled in from %1. Press Test connection, then OK to save." ).arg( baseUrl ) );
}
