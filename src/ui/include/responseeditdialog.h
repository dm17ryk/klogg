#pragma once

#include <QDialog>

#include "actionsconfig.h"

class QCheckBox;
class QComboBox;
class QDialogButtonBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QStackedWidget;
class QTableWidget;

class ResponseEditDialog : public QDialog {
    Q_OBJECT
  public:
    explicit ResponseEditDialog( QWidget* parent = nullptr );

    void setResponse( const ResponseDefinition& response,
                      const QVector<ActionDefinition>& actions );
    ResponseDefinition response() const;

    // A pack's response (#257): a note over the form, and buttons of the caller's (History,
    // Reset to Pack Version) beside OK and Cancel.
    void setNote( const QString& text );
    QPushButton* addButton( const QString& text, const QString& objectName );

  protected:
    void accept() override;
    bool eventFilter( QObject* watched, QEvent* event ) override;

  private:
    // Reads the form into response_; false (after saying why) when it is not a valid response.
    bool collect();
    // Edit as JSON: the form's response as JSON text; Apply loads the edited text into the form.
    void editAsJson();
    void populateFromResponse( const ResponseDefinition& response );
    void setLiteralEditors( const ResponseMatchDefinition& match );
    void syncHexFromString();
    void syncStringFromHex();
    void updateMatchEditorMode();
    void refreshStepTable();
    int selectedStepRow() const;
    void addStep();
    void editSelectedStep();
    void deleteSelectedStep();
    void moveSelectedStep( int offset );

    ResponseDefinition response_;
    QVector<ActionDefinition> actions_;
    QLabel* noteLabel_ = nullptr;
    QDialogButtonBox* buttons_ = nullptr;
    QLineEdit* nameEdit_ = nullptr;
    QPlainTextEdit* descriptionEdit_ = nullptr;
    QComboBox* matchTypeCombo_ = nullptr;
    QComboBox* lineEndingCombo_ = nullptr;
    QStackedWidget* matchEditorStack_ = nullptr;
    QPlainTextEdit* stringValueEdit_ = nullptr;
    QPlainTextEdit* hexValueEdit_ = nullptr;
    QPlainTextEdit* expressionValueEdit_ = nullptr;
    QTableWidget* stepsTable_ = nullptr;
    QPushButton* addStepButton_ = nullptr;
    QPushButton* editStepButton_ = nullptr;
    QPushButton* deleteStepButton_ = nullptr;
    QPushButton* moveStepUpButton_ = nullptr;
    QPushButton* moveStepDownButton_ = nullptr;
    QCheckBox* inlineActionCheck_ = nullptr;
    QComboBox* inlineTypeCombo_ = nullptr;
    QPlainTextEdit* inlineValueEdit_ = nullptr;
    QPlainTextEdit* commentEdit_ = nullptr;
    QCheckBox* linebreakCheck_ = nullptr;
    QCheckBox* timestampCheck_ = nullptr;
    QCheckBox* snapshotCheck_ = nullptr;
    QCheckBox* stopCommunicationCheck_ = nullptr;
    QVector<ResponseActionStep> steps_;
    bool syncingLiteralEditors_ = false;
};
