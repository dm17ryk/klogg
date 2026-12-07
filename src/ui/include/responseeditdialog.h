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

// Asks whether the programs `response` starts may run (#259b), each full command shown, when it
// starts any that are not approved yet. True only when the user allowed them; the caller stores
// the approval (ActionsManager::approveProcesses, or a save with approveStartedPrograms) once the
// response is saved. False when there was nothing to ask.
bool askResponseProcessApproval( QWidget* parent, const ResponseDefinition& response,
                                 const QString& title );

class ResponseEditDialog : public QDialog {
    Q_OBJECT
  public:
    explicit ResponseEditDialog( QWidget* parent = nullptr );

    void setResponse( const ResponseDefinition& response,
                      const QVector<ActionDefinition>& actions );
    ResponseDefinition response() const;
    // Whether the user allowed the response's new or changed programs on OK (#259b). The dialog
    // stores nothing (review round 2): the caller saves the response, and approves its programs
    // only once that save succeeded.
    bool processesAllowed() const;

    // A pack's response (#257): a note over the form, and buttons of the caller's (History,
    // Reset to Pack Version) beside OK and Cancel. A pack's response does not ask to approve its
    // programs on OK: the pack's trust covers them (#259b), and the user's approvals are keyed by
    // the user's response ids, which a pack's local id is not.
    void setNote( const QString& text );
    QPushButton* addButton( const QString& text, const QString& objectName );

  protected:
    void accept() override;
    bool eventFilter( QObject* watched, QEvent* event ) override;

  private:
    // Reads the form into response_, without validating it.
    void readForm();
    // Reads the form into response_; false (after saying why) when it is not a valid response.
    bool collect();
    // Edit as JSON: the form's response as JSON text, valid or not (#259b review round 7: a kept
    // refused step is fixed there); Apply validates the edited text and loads it into the form.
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
    QPlainTextEdit* commentEdit_ = nullptr;
    QCheckBox* linebreakCheck_ = nullptr;
    QCheckBox* timestampCheck_ = nullptr;
    QCheckBox* snapshotCheck_ = nullptr;
    QCheckBox* stopCommunicationCheck_ = nullptr;
    QCheckBox* skipIfRunningCheck_ = nullptr;
    QVector<ResponseActionStep> steps_;
    bool syncingLiteralEditors_ = false;
    bool packResponse_ = false;
    bool processesAllowed_ = false;
};
