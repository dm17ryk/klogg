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

private:
    void send();
    void cancel();
    void entryChanged( const QString& id );
    CommanderRequest request( CommanderAction action, const QVariantMap& arguments ) const;

    Executor execute_;
    LineOpener openLine_;
    CurrentTab currentTab_;
    NeverSend setNeverSend_;

    QPlainTextEdit* question_ = nullptr;
    QComboBox* scope_ = nullptr;
    QCheckBox* neverSend_ = nullptr;
    QPushButton* previewButton_ = nullptr;
    QLabel* summary_ = nullptr;
    QPlainTextEdit* sentText_ = nullptr;
    QPushButton* sendButton_ = nullptr;
    QPushButton* cancelButton_ = nullptr;
    QTextBrowser* answer_ = nullptr;
    QListWidget* history_ = nullptr;

    QString previewTabId_;
    QString previewDigest_;
    QString shownId_;
    bool previewSendable_ = false;
};
