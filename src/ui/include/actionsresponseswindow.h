#pragma once

#include <QWidget>
#include <QVariantList>
#include <QVariantMap>
#include <functional>

#include "actionsconfig.h"
#include "commander.h"

class ActionsTableModel;
class ActionParametersDialog;
class QLabel;
class ResponsesTableModel;
class QCheckBox;
class QComboBox;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QSortFilterProxyModel;
class QSplitter;
class QTableView;

class ActionsResponsesWindow : public QWidget {
    Q_OBJECT
  public:
    explicit ActionsResponsesWindow( QWidget* parent = nullptr );

    // The same editor implementation is used for the two user-facing tools.
    // In response-only mode the action list is not shown, so responses remain
    // an editor opened independently from the Actions window.
    void setResponsesOnly( bool responsesOnly );

    void setSendAvailable( bool available );
    void setActionTabs( const QVariantList& tabs, const QString& selectedTabId );
    QString selectedActionTabId() const;

    // Configuration packs (E16c3, #257): Edit on a pack's action or response opens the same form
    // as for the user's own, on its store item (actions/<id>.json, responses/<id>.json), read and
    // saved through `executor` (plugin_manage pack_read and pack_edit); Packs... opens the packs.
    using PackExecutor = std::function<CommanderResult( const CommanderRequest& )>;
    void setPackExecutor( PackExecutor executor );
    void setPacksOpener( std::function<void()> opener );
    // Export as Pack... (E16d) at the actions or the responses ("actions", "responses").
    void setPackExporter( std::function<void( const QString& kind )> exporter );

  Q_SIGNALS:
    void sendActionRequested( int actionId );
    void sendActionWithParametersRequested( int actionId, const QVariantMap& parameters );
    void actionTabSelected( const QString& tabId );

  private Q_SLOTS:
    void refreshActions();
    void refreshResponses();
    void addAction();
    void editSelectedAction();
    void duplicateSelectedAction();
    void deleteSelectedAction();
    void moveSelectedActionUp();
    void moveSelectedActionDown();
    void addResponse();
    void editSelectedResponse();
    void duplicateSelectedResponse();
    void deleteSelectedResponse();
    void moveSelectedResponseUp();
    void moveSelectedResponseDown();
    void copySelectedAction();
    void copySelectedResponse();
    void turnOnPackResponses();
    void updateActionParametersPanel();
    void sendSelectedAction();

  private:
    // A duplicate or a copy (saved already) whose programs are not approved asks to allow them,
    // as saving in Edit Response does; a Yes is stored (#259b review round 2).
    void askToAllowCopiedPrograms( int copyId, const QString& title );
    // #259c: the Responses log (ResponsesLog), read only, with a Clear button.
    QWidget* createResponsesLogPanel();

    ActionsTableModel* actionsModel_ = nullptr;
    ResponsesTableModel* responsesModel_ = nullptr;
    QSortFilterProxyModel* actionsProxy_ = nullptr;
    QSortFilterProxyModel* responsesProxy_ = nullptr;
    QLineEdit* actionsFilter_ = nullptr;
    QLineEdit* responsesFilter_ = nullptr;
    QTableView* actionsTable_ = nullptr;
    QTableView* responsesTable_ = nullptr;
    QWidget* actionsPanel_ = nullptr;
    QComboBox* actionTabsComboBox_ = nullptr;
    QWidget* responsesPanel_ = nullptr;
    QSplitter* splitter_ = nullptr;
    QCheckBox* autoResponsesCheck_ = nullptr;
    QPlainTextEdit* responsesLogView_ = nullptr;
    QWidget* actionParametersPanel_ = nullptr;
    ActionParametersDialog* actionParametersEditor_ = nullptr;
    QLabel* actionParametersHint_ = nullptr;
    QPushButton* sendSelectedActionButton_ = nullptr;
    int actionParametersActionId_ = -1;
    QPushButton* editActionButton_ = nullptr;
    QPushButton* duplicateActionButton_ = nullptr;
    QPushButton* deleteActionButton_ = nullptr;
    QPushButton* moveActionUpButton_ = nullptr;
    QPushButton* moveActionDownButton_ = nullptr;
    QPushButton* editResponseButton_ = nullptr;
    QPushButton* duplicateResponseButton_ = nullptr;
    QPushButton* deleteResponseButton_ = nullptr;
    QPushButton* moveResponseUpButton_ = nullptr;
    QPushButton* moveResponseDownButton_ = nullptr;
    QPushButton* copyActionButton_ = nullptr;
    QPushButton* actionPacksButton_ = nullptr;
    QPushButton* copyResponseButton_ = nullptr;
    QPushButton* turnOnPackResponsesButton_ = nullptr;
    QPushButton* responsePacksButton_ = nullptr;
    QPushButton* actionExportPackButton_ = nullptr;
    QPushButton* responseExportPackButton_ = nullptr;
    PackExecutor packExecutor_;
    std::function<void()> packsOpener_;
    std::function<void( const QString& kind )> packExporter_;

    // False (after saying so) when pack items cannot be edited here: no plugin manager.
    bool canEditPackItems( const QString& title );
    // The actions a response of the user's may run: the user's, then the packs' (named with
    // their pack).
    QVector<ActionDefinition> linkableActions() const;
    // The actions a pack's response may run: its pack's own, with their ids in the pack.
    QVector<ActionDefinition> packOwnActions( const QString& packId ) const;

    void updateWindowSize();
    void updateActionButtons();
    void updateResponseButtons();
    int selectedActionRow() const;
    int selectedResponseRow() const;
    bool sizeInitialized_ = false;
    bool responsesOnly_ = false;
};
