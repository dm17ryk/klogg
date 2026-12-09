#pragma once

#include "commander.h"

#include <QDockWidget>

#include <functional>

class QCheckBox;
class QComboBox;
class QLabel;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QTextBrowser;

// Ask AI (#261): the question, the scope, exactly what would be sent (lines, bytes, redactions,
// partial note), an explicit Send, the answer with clickable cited lines, and the history. Every
// operation goes through the ai_ask / ai_history / ai_cancel commands, so the GUI, CLI and MCP do
// the same thing.
// "Find lines" mode (#340) sends the same preview through ai_search: the model proposes a search,
// shown with its check on the sent lines; it runs only through "Open in Regex Lab" or "Search".
class AiAskDock : public QDockWidget {
    Q_OBJECT
public:
    using Executor = std::function<CommanderResult( const CommanderRequest& )>;
    // Opens a cited line of a stored answer; returns a note to show (empty when there is none).
    using LineOpener = std::function<QString( const QString& entryId, quint64 line )>;
    // The current tab: its id and whether it is marked "never send".
    using CurrentTab = std::function<QString()>;
    using NeverSend = std::function<void( const QString& tabId, bool neverSend )>;

    AiAskDock( QWidget* parent, Executor execute, LineOpener openLine, CurrentTab currentTab,
               NeverSend setNeverSend );

    // Shows the dock for the given scope (e.g. "selection" from the context menu) and previews it.
    void prepare( const QString& scope );
    void refreshPreview();
    void refreshHistory();
    void showEntry( const QString& id );

    QVariantMap state() const;

    // The shown search proposal: into the Regex Lab draft (to run and apply there), or run as the
    // tab's search.
    CommanderResult openProposalInLab();
    CommanderResult runProposalSearch();

private:
    void send();
    void cancel();
    void modeChanged();
    CommanderAction askAction() const;
    void entryChanged( const QString& id );
    CommanderRequest request( CommanderAction action, const QVariantMap& arguments ) const;

    Executor execute_;
    LineOpener openLine_;
    CurrentTab currentTab_;
    NeverSend setNeverSend_;

    QPlainTextEdit* question_ = nullptr;
    QComboBox* mode_ = nullptr;
    QComboBox* scope_ = nullptr;
    QCheckBox* neverSend_ = nullptr;
    QPushButton* previewButton_ = nullptr;
    QLabel* summary_ = nullptr;
    QPlainTextEdit* sentText_ = nullptr;
    QPushButton* sendButton_ = nullptr;
    QPushButton* cancelButton_ = nullptr;
    QPushButton* openLabButton_ = nullptr;
    QPushButton* runSearchButton_ = nullptr;
    QTextBrowser* answer_ = nullptr;
    QListWidget* history_ = nullptr;

    QString previewTabId_;
    QString previewDigest_;
    QString shownId_;
    QString shownTabId_;
    QVariantMap shownProposal_; // a valid proposal of the shown search entry, else empty
    bool previewSendable_ = false;
};
