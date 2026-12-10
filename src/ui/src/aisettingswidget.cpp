#include "aisettingswidget.h"

#include <QCheckBox>
#include <QComboBox>
#include <QElapsedTimer>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QApplication>
#include <QMessageBox>
#include <QVBoxLayout>

#include <utility>
#include <vector>

#include "aiembedservice.h"
#include "aiservice.h"
#include "log.h"

using namespace cilogg::ai;

namespace {
constexpr int MaxTokensLimit = 128000;
const QString CustomRulePrefix = QStringLiteral( "custom " );
const QString CustomReplacement = QStringLiteral( "<REDACTED>" );

// Embeddings sent to another server than the local endpoint use a key of their own.
bool embeddingsHaveOwnKey( const ProviderSettings& settings )
{
    return AiKeyStore::embeddingSlotFor( settings )
           != AiKeyStore::slotFor( settings, ProviderKind::LocalEndpoint );
}

// A key write or removal that failed, or a write that fell back to memory only, after the
// preferences closed: logged and shown on the active window.
void reportKeyStoreFailure( const AiKeyStore::Status& status, bool removal = false )
{
    QString text;
    if ( !status.error.isEmpty() && removal ) {
        LOG_ERROR << "AI provider key was not removed: " << status.error;
        text = AiSettingsWidget::tr( "The stored API key was not removed: %1\nOpen Preferences > "
                                     "AI and press Forget stored key again." )
                   .arg( status.error );
    }
    else if ( !status.error.isEmpty() ) {
        LOG_ERROR << "AI provider key was not stored: " << status.error;
        text = AiSettingsWidget::tr( "The API key was not stored: %1\nOpen Preferences > AI and "
                                     "enter it again." )
                   .arg( status.error );
    }
    else if ( status.sessionOnly && !removal ) {
        LOG_WARNING << "AI provider key is kept in memory only: no credential store";
        text = AiSettingsWidget::tr( "No credential store is available: the API key is kept only "
                                     "until CILogg exits." );
    }
    else {
        return;
    }
    auto* box = new QMessageBox( QMessageBox::Warning, AiSettingsWidget::tr( "AI provider key" ),
                                 text, QMessageBox::Ok, QApplication::activeWindow() );
    box->setObjectName( QStringLiteral( "aiKeyStoreFailure" ) );
    box->setAttribute( Qt::WA_DeleteOnClose );
    box->setModal( false );
    box->show();
}
} // namespace

AiSettingsWidget::AiSettingsWidget( QWidget* parent, std::shared_ptr<AiKeyStore> keyStore )
    : QWidget( parent )
    , keyStore_( keyStore ? std::move( keyStore )
                          : std::shared_ptr<AiKeyStore>( createSystemAiKeyStore() ) )
    , factory_( &makeProvider )
{
    setObjectName( QStringLiteral( "aiSettingsPage" ) );
    build();
    const auto& configuration
        = AiConfiguration::isInitialized() ? AiConfiguration::get() : AiConfiguration::getSynced();
    load( configuration.settings() );
    loadAsk( configuration.askSettings() );
    // A detection started here, by a command or by an earlier visit of the page.
    connect( &AiService::instance(), &AiService::localSetupChanged, this,
             &AiSettingsWidget::showLocalSetup );
    showLocalSetup();
}

AiSettingsWidget::~AiSettingsWidget()
{
    *alive_ = false;
    if ( cancelTest_ ) {
        cancelTest_();
    }
}

void AiSettingsWidget::build()
{
    auto* layout = new QVBoxLayout( this );

    auto* intro = new QLabel(
        tr( "AI assistance is optional and off by default. Nothing is sent until you choose what "
            "to send and press Send." ) );
    intro->setWordWrap( true );
    layout->addWidget( intro );

    auto* top = new QFormLayout;
    providerBox_ = new QComboBox;
    providerBox_->setObjectName( QStringLiteral( "aiProviderBox" ) );
    // Local first: CILogg analyses logs with a model running on this PC; the cloud is an option.
    providerBox_->addItem( tr( "Off" ), providerKindId( ProviderKind::Off ) );
    providerBox_->addItem( tr( "Local endpoint (colibri, llama.cpp server, Ollama, LM Studio)" ),
                           providerKindId( ProviderKind::LocalEndpoint ) );
    providerBox_->addItem( tr( "Cloud: Anthropic API" ), providerKindId( ProviderKind::Cloud ) );
    top->addRow( tr( "Provider:" ), providerBox_ );
    privateModeBox_ = new QCheckBox( tr( "Private mode: refuse any address that is not this PC "
                                         "(localhost, 127.0.0.1, ::1)" ) );
    privateModeBox_->setObjectName( QStringLiteral( "aiPrivateModeBox" ) );
    top->addRow( QString{}, privateModeBox_ );
    layout->addLayout( top );

    localGroup_ = new QGroupBox( tr( "Local endpoint" ) );
    auto* local = new QFormLayout( localGroup_ );
    localUrlEdit_ = new QLineEdit;
    localUrlEdit_->setObjectName( QStringLiteral( "aiLocalUrlEdit" ) );
    localUrlEdit_->setPlaceholderText( QStringLiteral( "http://127.0.0.1:8000" ) );
    local->addRow( tr( "Base URL:" ), localUrlEdit_ );
    localProtocolBox_ = new QComboBox;
    localProtocolBox_->setObjectName( QStringLiteral( "aiLocalProtocolBox" ) );
    localProtocolBox_->addItem( tr( "OpenAI (/v1/chat/completions)" ),
                                protocolId( Protocol::OpenAi ) );
    localProtocolBox_->addItem( tr( "Anthropic (/v1/messages)" ),
                                protocolId( Protocol::Anthropic ) );
    local->addRow( tr( "Protocol:" ), localProtocolBox_ );
    localModelEdit_ = new QLineEdit;
    localModelEdit_->setObjectName( QStringLiteral( "aiLocalModelEdit" ) );
    local->addRow( tr( "Model id:" ), localModelEdit_ );
    localKeyEdit_ = new QLineEdit;
    localKeyEdit_->setObjectName( QStringLiteral( "aiLocalKeyEdit" ) );
    localKeyEdit_->setEchoMode( QLineEdit::Password );
    local->addRow( tr( "Key (optional):" ), localKeyEdit_ );
    localToolsBox_ = new QCheckBox( tr( "The engine supports tool calling" ) );
    localToolsBox_->setObjectName( QStringLiteral( "aiLocalToolsBox" ) );
    local->addRow( QString{}, localToolsBox_ );
    localDecideBox_ = new QCheckBox( tr( "The engine serves typed decisions (/v1/systemone)" ) );
    localDecideBox_->setObjectName( QStringLiteral( "aiLocalDecideBox" ) );
    local->addRow( QString{}, localDecideBox_ );
    layout->addWidget( localGroup_ );

    buildLocalSetup( layout );

    cloudGroup_ = new QGroupBox( tr( "Cloud" ) );
    auto* cloud = new QFormLayout( cloudGroup_ );
    cloudModelEdit_ = new QLineEdit;
    cloudModelEdit_->setObjectName( QStringLiteral( "aiCloudModelEdit" ) );
    cloud->addRow( tr( "Model:" ), cloudModelEdit_ );
    cloudKeyEdit_ = new QLineEdit;
    cloudKeyEdit_->setObjectName( QStringLiteral( "aiCloudKeyEdit" ) );
    cloudKeyEdit_->setEchoMode( QLineEdit::Password );
    cloud->addRow( tr( "API key:" ), cloudKeyEdit_ );
    cloudUrlEdit_ = new QLineEdit;
    cloudUrlEdit_->setObjectName( QStringLiteral( "aiCloudUrlEdit" ) );
    cloud->addRow( tr( "Address:" ), cloudUrlEdit_ );
    layout->addWidget( cloudGroup_ );

    auto* limits = new QFormLayout;
    timeoutSpin_ = new QSpinBox;
    timeoutSpin_->setObjectName( QStringLiteral( "aiTimeoutSpin" ) );
    timeoutSpin_->setRange( ProviderSettings::MinTimeoutSeconds,
                            ProviderSettings::MaxTimeoutSeconds );
    timeoutSpin_->setSuffix( tr( " s" ) );
    limits->addRow( tr( "Timeout:" ), timeoutSpin_ );
    maxTokensSpin_ = new QSpinBox;
    maxTokensSpin_->setObjectName( QStringLiteral( "aiMaxTokensSpin" ) );
    maxTokensSpin_->setRange( 1, MaxTokensLimit );
    limits->addRow( tr( "Longest answer (tokens):" ), maxTokensSpin_ );
    layout->addLayout( limits );

    auto* sent = new QGroupBox( tr( "What Ask AI sends" ) );
    auto* sentLayout = new QFormLayout( sent );
    maxSendSpin_ = new QSpinBox;
    maxSendSpin_->setObjectName( QStringLiteral( "aiMaxSendSpin" ) );
    maxSendSpin_->setRange( static_cast<int>( AskSettings::MinMaxSendBytes / 1024 ),
                            static_cast<int>( AskSettings::MaxMaxSendBytes / 1024 ) );
    maxSendSpin_->setSuffix( tr( " KB" ) );
    maxSendSpin_->setToolTip( tr( "Larger scopes are cut at this size and marked partial." ) );
    sentLayout->addRow( tr( "Size cap:" ), maxSendSpin_ );
    auto* rulesRow = new QWidget;
    auto* rulesLayout = new QHBoxLayout( rulesRow );
    rulesLayout->setContentsMargins( 0, 0, 0, 0 );
    for ( const auto& rule : defaultRedactionRules() ) {
        auto* box = new QCheckBox( rule.name );
        box->setObjectName( QStringLiteral( "aiRedact_" ) + rule.name );
        box->setToolTip( tr( "Replaced by %1 before sending." ).arg( rule.replacement ) );
        rulesLayout->addWidget( box );
        builtInRules_.emplace_back( rule, box );
    }
    rulesLayout->addStretch();
    sentLayout->addRow( tr( "Redact:" ), rulesRow );
    customRulesEdit_ = new QPlainTextEdit;
    customRulesEdit_->setObjectName( QStringLiteral( "aiCustomRulesEdit" ) );
    customRulesEdit_->setPlaceholderText(
        tr( "One regular expression per line; each match is replaced by <REDACTED>." ) );
    customRulesEdit_->setMaximumHeight( 80 );
    sentLayout->addRow( tr( "Also redact:" ), customRulesEdit_ );
    customRulesStatus_ = new QLabel;
    customRulesStatus_->setObjectName( QStringLiteral( "aiCustomRulesStatus" ) );
    sentLayout->addRow( QString{}, customRulesStatus_ );
    layout->addWidget( sent );

    // Similar lines (#351): local by default, the address of the local endpoint unless set.
    auto* embeddings = new QGroupBox( tr( "Similar lines (embeddings)" ) );
    auto* embeddingsLayout = new QFormLayout( embeddings );
    embeddingModelEdit_ = new QLineEdit;
    embeddingModelEdit_->setObjectName( QStringLiteral( "aiEmbeddingModelEdit" ) );
    embeddingModelEdit_->setPlaceholderText( tr( "e.g. nomic-embed-text; empty: off" ) );
    embeddingsLayout->addRow( tr( "Embedding model:" ), embeddingModelEdit_ );
    embeddingUrlEdit_ = new QLineEdit;
    embeddingUrlEdit_->setObjectName( QStringLiteral( "aiEmbeddingUrlEdit" ) );
    embeddingUrlEdit_->setPlaceholderText( tr( "empty: the local endpoint's address" ) );
    embeddingsLayout->addRow( tr( "Address:" ), embeddingUrlEdit_ );
    // Another server than the local endpoint has its own key; the same server shares that key.
    embeddingKeyEdit_ = new QLineEdit;
    embeddingKeyEdit_->setObjectName( QStringLiteral( "aiEmbeddingKeyEdit" ) );
    embeddingKeyEdit_->setEchoMode( QLineEdit::Password );
    embeddingsLayout->addRow( tr( "Key (optional):" ), embeddingKeyEdit_ );
    embeddingStatus_ = new QLabel;
    embeddingStatus_->setObjectName( QStringLiteral( "aiEmbeddingStatus" ) );
    embeddingStatus_->setWordWrap( true );
    embeddingsLayout->addRow( QString{}, embeddingStatus_ );
    deleteIndexesButton_ = new QPushButton( tr( "Delete all vector indexes" ) );
    deleteIndexesButton_->setObjectName( QStringLiteral( "aiDeleteIndexesButton" ) );
    deleteIndexesButton_->setToolTip(
        tr( "The indexes kept on this PC for similar-lines search; they are built again on "
            "request." ) );
    embeddingsLayout->addRow( QString{}, deleteIndexesButton_ );
    layout->addWidget( embeddings );

    statusLabel_ = new QLabel;
    statusLabel_->setObjectName( QStringLiteral( "aiStatusLabel" ) );
    statusLabel_->setWordWrap( true );
    layout->addWidget( statusLabel_ );

    auto* buttons = new QHBoxLayout;
    testButton_ = new QPushButton( tr( "Test connection" ) );
    testButton_->setObjectName( QStringLiteral( "aiTestButton" ) );
    testButton_->setToolTip( tr( "Sends a short prompt (\"%1\") to the provider and reports how "
                                 "long the answer took." )
                                 .arg( speedTestRequest().messages.front().text ) );
    forgetKeyButton_ = new QPushButton( tr( "Forget stored key" ) );
    forgetKeyButton_->setObjectName( QStringLiteral( "aiForgetKeyButton" ) );
    buttons->addWidget( testButton_ );
    buttons->addWidget( forgetKeyButton_ );
    buttons->addStretch();
    layout->addLayout( buttons );
    testResultLabel_ = new QLabel;
    testResultLabel_->setObjectName( QStringLiteral( "aiTestResultLabel" ) );
    testResultLabel_->setWordWrap( true );
    testResultLabel_->setTextInteractionFlags( Qt::TextSelectableByMouse );
    layout->addWidget( testResultLabel_ );
    layout->addStretch();

    // A change of what a running test tests makes its result meaningless.
    const auto changed = [ this ] {
        invalidateTest();
        updateState();
    };
    connect( providerBox_, QOverload<int>::of( &QComboBox::currentIndexChanged ), this, changed );
    // The selected provider's stored key is looked up when it is chosen.
    connect( providerBox_, QOverload<int>::of( &QComboBox::currentIndexChanged ), this,
             &AiSettingsWidget::refreshStoredKeys );
    connect( localProtocolBox_, QOverload<int>::of( &QComboBox::currentIndexChanged ), this,
             changed );
    for ( auto* edit : { cloudUrlEdit_, cloudModelEdit_, localUrlEdit_, localModelEdit_ } ) {
        connect( edit, &QLineEdit::textChanged, this, changed );
    }
    // Keys belong to an address: a key typed for the old address is not kept for the new one, and
    // the field shows whether the new address has a stored key.
    for ( const auto kind : { ProviderKind::Cloud, ProviderKind::LocalEndpoint } ) {
        auto* url = kind == ProviderKind::Cloud ? cloudUrlEdit_ : localUrlEdit_;
        connect( url, &QLineEdit::textChanged, this, [ this, kind ] {
            keyEditFor( kind )->clear();
            refreshStoredKeys();
        } );
        // A test of another key says nothing about this one.
        connect( keyEditFor( kind ), &QLineEdit::textChanged, this, [ this ] { invalidateTest(); } );
    }
    for ( auto* box : { privateModeBox_, localToolsBox_, localDecideBox_ } ) {
        connect( box, &QCheckBox::toggled, this, changed );
    }
    connect( customRulesEdit_, &QPlainTextEdit::textChanged, this, [ this ] {
        const Redactor redactor( currentAsk().redactionRules );
        customRulesStatus_->setText(
            redactor.invalidRules().isEmpty()
                ? QString{}
                : tr( "Not valid, skipped: %1" ).arg( redactor.invalidRules().join( ", " ) ) );
    } );
    // The timeout and the answer length are part of what a test uses as well.
    for ( auto* spin : { timeoutSpin_, maxTokensSpin_ } ) {
        connect( spin, QOverload<int>::of( &QSpinBox::valueChanged ), this, changed );
    }
    connect( testButton_, &QPushButton::clicked, this, &AiSettingsWidget::testConnection );
    connect( forgetKeyButton_, &QPushButton::clicked, this, &AiSettingsWidget::forgetKey );
    for ( auto* edit : { embeddingModelEdit_, embeddingUrlEdit_ } ) {
        connect( edit, &QLineEdit::textChanged, this, &AiSettingsWidget::updateState );
    }
    // A key typed for one embeddings address is not kept for another (nor for the local one).
    for ( auto* url : { embeddingUrlEdit_, localUrlEdit_ } ) {
        connect( url, &QLineEdit::textChanged, embeddingKeyEdit_, &QLineEdit::clear );
    }
    connect( deleteIndexesButton_, &QPushButton::clicked, this, [ this ] {
        const auto deleted = AiEmbeddings::instance().deleteAll();
        LOG_INFO << "AI vector indexes deleted from Preferences count=" << deleted;
        embeddingStatus_->setText( tr( "%n vector index(es) deleted.", nullptr, deleted ) );
    } );
}

QString AiSettingsWidget::embeddingStatusText() const
{
    return embeddingStatus_->text();
}

void AiSettingsWidget::load( const ProviderSettings& settings )
{
    providerBox_->setCurrentIndex(
        std::max( 0, providerBox_->findData( providerKindId( settings.kind ) ) ) );
    privateModeBox_->setChecked( settings.privateMode );
    cloudUrlEdit_->setText( settings.cloudBaseUrl );
    cloudModelEdit_->setText( settings.cloudModel );
    localUrlEdit_->setText( settings.localBaseUrl );
    localProtocolBox_->setCurrentIndex(
        std::max( 0, localProtocolBox_->findData( protocolId( settings.localProtocol ) ) ) );
    localModelEdit_->setText( settings.localModel );
    localToolsBox_->setChecked( settings.localTools );
    localDecideBox_->setChecked( settings.localDecide );
    timeoutSpin_->setValue( settings.timeoutSeconds );
    maxTokensSpin_->setValue( settings.maxOutputTokens );
    embeddingModelEdit_->setText( settings.embeddingModel );
    embeddingUrlEdit_->setText( settings.embeddingBaseUrl );
    cloudKeyEdit_->clear();
    localKeyEdit_->clear();
    embeddingKeyEdit_->clear();
    refreshStoredKeys();
    updateState();
}

ProviderSettings AiSettingsWidget::current() const
{
    ProviderSettings settings;
    settings.kind = providerKindFromId( providerBox_->currentData().toString() )
                        .value_or( ProviderKind::Off );
    settings.privateMode = privateModeBox_->isChecked();
    settings.cloudBaseUrl = cloudUrlEdit_->text().trimmed();
    settings.cloudModel = cloudModelEdit_->text().trimmed();
    settings.localBaseUrl = localUrlEdit_->text().trimmed();
    settings.localProtocol = protocolFromId( localProtocolBox_->currentData().toString() )
                                 .value_or( Protocol::OpenAi );
    settings.localModel = localModelEdit_->text().trimmed();
    settings.localTools = localToolsBox_->isChecked();
    settings.localDecide = localDecideBox_->isChecked();
    settings.timeoutSeconds = timeoutSpin_->value();
    settings.maxOutputTokens = maxTokensSpin_->value();
    settings.embeddingModel = embeddingModelEdit_->text().trimmed();
    settings.embeddingBaseUrl = embeddingUrlEdit_->text().trimmed();
    return settings;
}

void AiSettingsWidget::loadAsk( const AskSettings& settings )
{
    maxSendSpin_->setValue( static_cast<int>( settings.maxSendBytes / 1024 ) );
    QStringList custom;
    for ( auto& [ rule, box ] : builtInRules_ ) {
        const auto found = std::find_if(
            settings.redactionRules.begin(), settings.redactionRules.end(),
            [ name = rule.name ]( const RedactionRule& saved ) { return saved.name == name; } );
        box->setChecked( found != settings.redactionRules.end() && found->enabled );
    }
    for ( const auto& rule : settings.redactionRules ) {
        if ( rule.name.startsWith( CustomRulePrefix ) ) {
            custom.append( rule.pattern );
        }
    }
    customRulesEdit_->setPlainText( custom.join( QLatin1Char( '\n' ) ) );
}

AskSettings AiSettingsWidget::currentAsk() const
{
    AskSettings settings;
    settings.maxSendBytes = static_cast<qint64>( maxSendSpin_->value() ) * 1024;
    settings.redactionRules.clear();
    for ( const auto& [ rule, box ] : builtInRules_ ) {
        auto saved = rule;
        saved.enabled = box->isChecked();
        settings.redactionRules.push_back( saved );
    }
    int index = 0;
    for ( const auto& line : customRulesEdit_->toPlainText().split( QLatin1Char( '\n' ) ) ) {
        const auto pattern = line.trimmed();
        if ( !pattern.isEmpty() ) {
            settings.redactionRules.push_back(
                { CustomRulePrefix + QString::number( ++index ), pattern, CustomReplacement, true } );
        }
    }
    return settings;
}

QLineEdit* AiSettingsWidget::keyEditFor( ProviderKind kind ) const
{
    return kind == ProviderKind::Cloud ? cloudKeyEdit_ : localKeyEdit_;
}

void AiSettingsWidget::apply()
{
    auto& configuration = AiConfiguration::isInitialized() ? AiConfiguration::get()
                                                           : AiConfiguration::getSynced();
    const auto settings = current();
    configuration.setSettings( settings );
    configuration.setAskSettings( currentAsk() );
    configuration.save();
    AiService::instance().reloadSettings();
    std::vector<std::pair<QLineEdit*, QString>> keys{
        { cloudKeyEdit_, AiKeyStore::slotFor( settings, ProviderKind::Cloud ) },
        { localKeyEdit_, AiKeyStore::slotFor( settings, ProviderKind::LocalEndpoint ) } };
    // The embeddings key only for a server of its own: on the local endpoint's server, the
    // local key field is the one that applies.
    if ( embeddingsHaveOwnKey( settings ) ) {
        keys.emplace_back( embeddingKeyEdit_, AiKeyStore::embeddingSlotFor( settings ) );
    }
    for ( const auto& entry : keys ) {
        auto* edit = entry.first;
        const auto slot = entry.second; // a lambda below captures it: no structured binding
        auto key = edit->text().trimmed().toUtf8();
        if ( key.isEmpty() ) {
            continue;
        }
        const auto alive = alive_;
        // No ask builds a provider until the new key is stored (it would pair the new endpoint
        // with the previous key).
        AiService::instance().beginKeyUpdate();
        keyStore_->write( slot, key, [ this, alive, slot ]( auto status ) {
            AiService::instance().endKeyUpdate( slot, status.error );
            if ( !*alive ) {
                // OK closed the preferences before the store answered: a failure must still
                // reach the user, so it is shown on whatever window is active now.
                reportKeyStoreFailure( status );
                return;
            }
            if ( !status.error.isEmpty() ) {
                testResultLabel_->setText( status.error );
            }
            else if ( status.sessionOnly ) {
                testResultLabel_->setText(
                    tr( "No credential store is available: the key is kept until CILogg exits." ) );
            }
            refreshStoredKeys();
        } );
        key.fill( '\0' );
        // Storing the key changes nothing a test used: emptying the field must not mark a
        // shown result as stale, nor overwrite the store's message.
        const QSignalBlocker blocker( edit );
        edit->clear();
    }
}

void AiSettingsWidget::refreshStoredKeys()
{
    const auto alive = alive_;
    const auto settings = current();
    for ( const auto kind : { ProviderKind::Cloud, ProviderKind::LocalEndpoint } ) {
        const auto slot = AiKeyStore::slotFor( settings, kind );
        // Only the latest read of a kind may set its field: an earlier one (another address, or
        // before a write or removal) is stale.
        const auto generation = ++keyReadGeneration_[ kind == ProviderKind::Cloud ? 0 : 1 ];
        // Only the selected provider's key is looked up, and none while AI is off: opening
        // Preferences must not open the credential store (a wallet may ask to be unlocked).
        if ( kind != settings.kind ) {
            keyEditFor( kind )->setPlaceholderText( {} );
            continue;
        }
        keyStore_->read( slot, [ this, alive, kind, generation ]( auto key,
                                                                  AiKeyStore::Status status ) {
                             if ( !*alive
                                  || generation
                                         != keyReadGeneration_[ kind == ProviderKind::Cloud ? 0
                                                                                            : 1 ] ) {
                                 return;
                             }
                             QString text;
                             if ( !status.error.isEmpty() ) {
                                 text = status.error;
                             }
                             else if ( !key || key->isEmpty() ) {
                                 text = tr( "not set" );
                             }
                             else if ( status.sessionOnly ) {
                                 text = tr( "kept until CILogg exits (no credential store)" );
                             }
                             else {
                                 text = tr( "stored in the credential store" );
                             }
                             keyEditFor( kind )->setPlaceholderText( text );
                         } );
    }
}

QString AiSettingsWidget::statusText() const
{
    return statusLabel_->text();
}

QString AiSettingsWidget::testResultText() const
{
    return testResultLabel_->text();
}

void AiSettingsWidget::updateState()
{
    const auto settings = current();
    cloudGroup_->setVisible( settings.kind == ProviderKind::Cloud );
    localGroup_->setVisible( settings.kind == ProviderKind::LocalEndpoint );
    // Setup help while choosing a local model: with the provider off or local.
    localSetupGroup_->setVisible( settings.kind != ProviderKind::Cloud );
    forgetKeyButton_->setEnabled( settings.kind != ProviderKind::Off );

    const bool ownKey = embeddingsHaveOwnKey( settings );
    embeddingKeyEdit_->setEnabled( ownKey );
    embeddingKeyEdit_->setPlaceholderText(
        ownKey ? tr( "for this address; stored in the credential store" )
               : tr( "the local endpoint's key is used" ) );
    if ( settings.kind == ProviderKind::Off || settings.embeddingModel.isEmpty() ) {
        embeddingStatus_->setText( tr( "Similar-lines search is off: no embedding model is set." ) );
    }
    else if ( const auto embedding = validateEmbeddings( settings ); !embedding.endpoint ) {
        embeddingStatus_->setText( tr( "Not usable: %1" ).arg( embedding.error ) );
    }
    else {
        embeddingStatus_->setText(
            embedding.endpoint->loopback
                ? tr( "Local only: the lines are embedded on this PC (%1)." )
                      .arg( embedding.endpoint->baseUrl.toString() )
                : tr( "Sends the redacted line texts of the files you index to %1." )
                      .arg( embedding.endpoint->baseUrl.host() ) );
    }

    if ( settings.kind == ProviderKind::Off ) {
        statusLabel_->setText( tr( "AI features are off. CILogg works exactly as without them." ) );
        testButton_->setEnabled( false );
        return;
    }
    const auto validation = validate( settings );
    // One test at a time: editing while a test runs does not start another.
    testButton_->setEnabled( validation.endpoint.has_value() && !testPending_ );
    if ( !validation.endpoint ) {
        statusLabel_->setText( tr( "Not usable: %1" ).arg( validation.error ) );
        return;
    }
    const auto& endpoint = *validation.endpoint;
    const auto capabilities = QStringList{ tr( "chat" ) }
                              + ( endpoint.capabilities.tools ? QStringList{ tr( "tools" ) }
                                                              : QStringList{} )
                              + ( endpoint.capabilities.decide ? QStringList{ tr( "decide" ) }
                                                               : QStringList{} );
    statusLabel_->setText(
        ( endpoint.loopback
              ? tr( "Local only: requests stay on this PC." )
              : tr( "Sends the data you approve to %1." ).arg( endpoint.baseUrl.host() ) )
        + QLatin1Char( ' ' )
        + tr( "Capabilities: %1." ).arg( capabilities.join( QStringLiteral( ", " ) ) ) );
}

void AiSettingsWidget::finishTest( quint64 generation, bool ok, const QString& text )
{
    // Only the latest test reports; an older one finishing late is ignored.
    if ( generation != testGeneration_ ) {
        return;
    }
    testPending_ = false;
    cancelTest_ = {};
    testResultLabel_->setText( text );
    testResultShown_ = true;
    updateState();
    Q_EMIT testFinished( ok );
}

void AiSettingsWidget::invalidateTest()
{
    if ( !testPending_ ) {
        // A finished result ("Connected") describes settings that no longer apply.
        if ( testResultShown_ ) {
            testResultShown_ = false;
            testResultLabel_->setText( tr( "The settings changed: test again." ) );
        }
        return;
    }
    testResultShown_ = false;
    // The running test is for settings that no longer apply: drop its result and stop it.
    ++testGeneration_;
    testPending_ = false;
    auto cancel = std::move( cancelTest_ );
    cancelTest_ = {};
    if ( cancel ) {
        cancel();
    }
    testResultLabel_->setText( tr( "The settings changed: test again." ) );
    updateState(); // the button can test the new settings
}

void AiSettingsWidget::testConnection()
{
    if ( testPending_ ) {
        return;
    }
    const auto generation = ++testGeneration_;
    testPending_ = true;
    const auto settings = current();
    const auto typed = keyEditFor( settings.kind )->text().trimmed().toUtf8();
    testButton_->setEnabled( false );
    testResultLabel_->setText( tr( "Testing..." ) );

    const auto alive = alive_;
    const auto run = [ this, alive, settings, generation ]( QByteArray key ) {
        if ( !*alive || generation != testGeneration_ ) {
            return;
        }
        QString error;
        testProvider_ = factory_( settings, key, &error );
        key.fill( '\0' );
        if ( !testProvider_ ) {
            finishTest( generation, false, tr( "Not usable: %1" ).arg( error ) );
            return;
        }
        // The answer time is the latency test of the local setup help (#311).
        QElapsedTimer elapsed;
        elapsed.start();
        auto cancel = testProvider_->chat(
            speedTestRequest(), [ this, alive, generation, elapsed ]( const ChatResult& result ) {
                if ( !*alive ) {
                    return;
                }
                finishTest( generation, result.ok,
                            result.ok ? tr( "%1 The model answered: %2" )
                                            .arg( speedSummary( elapsed.elapsed(), result.usage ),
                                                  result.text.trimmed().left( 200 ) )
                                      : tr( "Failed: %1" ).arg( result.error ) );
            } );
        if ( testPending_ && generation == testGeneration_ ) {
            cancelTest_ = cancel;
        }
    };
    if ( !typed.isEmpty() ) {
        run( typed );
        return;
    }
    keyStore_->read( AiKeyStore::slotFor( settings, settings.kind ),
                     [ this, alive, run, generation ]( auto key, AiKeyStore::Status status ) {
                         if ( !*alive ) {
                             return;
                         }
                         // A store that failed must not turn into a test without the key.
                         if ( !status.error.isEmpty() ) {
                             finishTest( generation, false,
                                         tr( "Failed: %1" ).arg( status.error ) );
                             return;
                         }
                         run( key.value_or( QByteArray{} ) );
                     } );
}

void AiSettingsWidget::forgetKey()
{
    const auto settings = current();
    const auto kind = settings.kind;
    // A running test may be using the key that goes away: its result would no longer apply.
    invalidateTest();
    keyEditFor( kind )->clear();
    const auto alive = alive_;
    AiService::instance().beginKeyUpdate();
    const auto slot = AiKeyStore::slotFor( settings, kind );
    keyStore_->remove( slot, [ this, alive, slot ]( auto status ) {
        AiService::instance().endKeyUpdate( slot, status.error );
        if ( !*alive ) {
            // The preferences closed first: a key that is still stored must not go unnoticed.
            reportKeyStoreFailure( status, true );
            return;
        }
        testResultLabel_->setText( status.error.isEmpty() ? tr( "The stored key was removed." )
                                                          : status.error );
        refreshStoredKeys();
    } );
}
