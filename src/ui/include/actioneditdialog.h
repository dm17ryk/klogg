#pragma once

#include <QDialog>

#include "actionsconfig.h"

class QCheckBox;
class QComboBox;
class QDialogButtonBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class ActionParametersEditorWidget;
class QPushButton;
class QSpinBox;

class ActionEditDialog : public QDialog {
    Q_OBJECT
  public:
    explicit ActionEditDialog( QWidget* parent = nullptr );

    void setAction( const ActionDefinition& action );
    ActionDefinition action() const;

    // A pack's action (#257): a note over the form, and buttons of the caller's (History,
    // Reset to Pack Version) beside OK and Cancel.
    void setNote( const QString& text );
    QPushButton* addButton( const QString& text, const QString& objectName );

  protected:
    void accept() override;
    bool eventFilter( QObject* watched, QEvent* event ) override;

  private:
    // Reads the form into action_; false (after saying why) when it is not a valid action.
    bool collect();
    // Edit as JSON: the form's action as JSON text; Apply loads the edited text into the form.
    void editAsJson();
    void populateFromAction( const ActionDefinition& action );
    void syncHexFromString();
    void syncStringFromHex();
    void setSequenceEditors( const ActionSequence& sequence );

    ActionDefinition action_;
    QLabel* noteLabel_ = nullptr;
    QDialogButtonBox* buttons_ = nullptr;
    QLineEdit* nameEdit_ = nullptr;
    QPlainTextEdit* descriptionEdit_ = nullptr;
    QComboBox* sequenceTypeCombo_ = nullptr;
    QComboBox* lineEndingCombo_ = nullptr;
    QPlainTextEdit* stringValueEdit_ = nullptr;
    QPlainTextEdit* hexValueEdit_ = nullptr;
    QSpinBox* delaySpin_ = nullptr;
    QSpinBox* repeatCountSpin_ = nullptr;
    QSpinBox* repeatIntervalSpin_ = nullptr;
    QLineEdit* variableNamesEdit_ = nullptr;
    QPlainTextEdit* expressionEdit_ = nullptr;
    QPlainTextEdit* fieldsJsonEdit_ = nullptr;
    ActionParametersEditorWidget* parametersEditor_ = nullptr;
    QPushButton* applyFieldsJsonButton_ = nullptr;
    QCheckBox* checksumEnabledCheck_ = nullptr;
    QComboBox* checksumAlgorithmCombo_ = nullptr;
    QLineEdit* checksumPlaceholderEdit_ = nullptr;
    bool syncingSequenceEditors_ = false;
};
