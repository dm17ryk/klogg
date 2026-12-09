#pragma once

#include <QWidget>

#include <functional>
#include <memory>

#include "aiprovider.h"
#include "aisettings.h"

class QCheckBox;
class QComboBox;
class QGroupBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QTreeWidget;
class QVBoxLayout;

// The "AI" page of the preferences (#263 step 1): provider Off / Local endpoint / Cloud, private
// mode, the endpoint and model, the API key (OS credential store) and a connection test that
// reports the answer time and speed. Local setup help (#311): find a server already running on
// this PC, use it, and see which models suit the machine.
class AiSettingsWidget : public QWidget {
    Q_OBJECT
public:
    using ProviderFactory = std::function<std::unique_ptr<cilogg::ai::AiProvider>(
        const cilogg::ai::ProviderSettings&, const QByteArray& key, QString* error )>;

    explicit AiSettingsWidget( QWidget* parent = nullptr,
                               std::shared_ptr<cilogg::ai::AiKeyStore> keyStore = {} );
    ~AiSettingsWidget() override;

    void load( const cilogg::ai::ProviderSettings& settings );
    cilogg::ai::ProviderSettings current() const;
    // What Ask AI sends (#261): the size cap and the redaction rules.
    void loadAsk( const cilogg::ai::AskSettings& settings );
    cilogg::ai::AskSettings currentAsk() const;

    // Saves the settings to AiConfiguration and any typed key to the credential store.
    void apply();

    // Tests replace the provider used by "Test connection".
    void setProviderFactory( ProviderFactory factory )
    {
        factory_ = std::move( factory );
    }

    QString statusText() const;
    QString testResultText() const;
    QString localSetupText() const;
    QString machineText() const;
    // Similar lines (#351): whether the embedding settings can be used, or why not.
    QString embeddingStatusText() const;

Q_SIGNALS:
    void testFinished( bool ok );

private:
    void build();
    void updateState();
    void refreshStoredKeys();
    void testConnection();
    void finishTest( quint64 generation, bool ok, const QString& text );
    // Settings that a running test uses changed: its result is dropped.
    void invalidateTest();
    void forgetKey();
    void buildLocalSetup( QVBoxLayout* layout );
    void findLocalServers();
    void showLocalSetup();
    void showDetectedModels();
    void useDetectedServer();
    QLineEdit* keyEditFor( cilogg::ai::ProviderKind kind ) const;

    std::shared_ptr<cilogg::ai::AiKeyStore> keyStore_;
    ProviderFactory factory_;
    std::unique_ptr<cilogg::ai::AiProvider> testProvider_;
    cilogg::ai::Cancel cancelTest_;
    bool testPending_ = false;
    bool testResultShown_ = false; // a finished test's result is on display
    quint64 keyReadGeneration_[ 2 ] = { 0, 0 }; // cloud, local
    quint64 testGeneration_ = 0;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>( true );

    QComboBox* providerBox_ = nullptr;
    QCheckBox* privateModeBox_ = nullptr;
    QGroupBox* cloudGroup_ = nullptr;
    QLineEdit* cloudUrlEdit_ = nullptr;
    QLineEdit* cloudModelEdit_ = nullptr;
    QLineEdit* cloudKeyEdit_ = nullptr;
    QGroupBox* localGroup_ = nullptr;
    QLineEdit* localUrlEdit_ = nullptr;
    QComboBox* localProtocolBox_ = nullptr;
    QLineEdit* localModelEdit_ = nullptr;
    QLineEdit* localKeyEdit_ = nullptr;
    QCheckBox* localToolsBox_ = nullptr;
    QCheckBox* localDecideBox_ = nullptr;
    QSpinBox* timeoutSpin_ = nullptr;
    QSpinBox* maxTokensSpin_ = nullptr;
    QLabel* statusLabel_ = nullptr;
    QPushButton* testButton_ = nullptr;
    QPushButton* forgetKeyButton_ = nullptr;
    QLabel* testResultLabel_ = nullptr;
    QSpinBox* maxSendSpin_ = nullptr;
    std::vector<std::pair<cilogg::ai::RedactionRule, QCheckBox*>> builtInRules_;
    QPlainTextEdit* customRulesEdit_ = nullptr;
    QLabel* customRulesStatus_ = nullptr;
    QGroupBox* localSetupGroup_ = nullptr;
    QPushButton* findLocalButton_ = nullptr;
    QLabel* localSetupStatus_ = nullptr;
    QTreeWidget* localServersList_ = nullptr;
    QComboBox* detectedModelBox_ = nullptr;
    QPushButton* useServerButton_ = nullptr;
    QLabel* machineLabel_ = nullptr;
    QLineEdit* embeddingModelEdit_ = nullptr;
    QLineEdit* embeddingUrlEdit_ = nullptr;
    QLineEdit* embeddingKeyEdit_ = nullptr;
    QLabel* embeddingStatus_ = nullptr;
    QPushButton* deleteIndexesButton_ = nullptr;
};
