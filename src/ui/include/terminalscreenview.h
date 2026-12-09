// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// UT02a: the terminal screen shown in a serial session's own tab. It reads state and screen pages
// through the shared Commander route (the same one the CLI, MCP and Python use) and keeps only the
// current screen. It never answers the device.
// UT03a: while the user armed input, the same viewport takes the keyboard. What is typed goes to
// an input sender as text, named keys or one paste; unarmed, the view consumes no keys at all.

#include "commander.h"
#include "terminalemulator.h"

#include <QColor>
#include <QVector>
#include <QWidget>
#include <functional>
#include <optional>

class QAction;
class QHBoxLayout;
class QLabel;
class QScrollArea;
class TerminalScreenCanvas;

class TerminalScreenView : public QWidget {
    Q_OBJECT

public:
    // Runs a terminal Commander request (the caller sets the GUI origin and the tab).
    using Executor = std::function<CommanderResult( CommanderRequest )>;

    // One piece of typed input, bound to the connection the view shows.
    struct Input {
        enum class Kind { Text, Key, Paste };
        Kind kind = Kind::Text;
        QString text;
        terminal::Key key = terminal::Key::Enter;
        bool shift = false;
        bool control = false;
        bool alt = false;
        bool confirmMultiline = false;
        QString endpointId;
        quint64 connectionGeneration = 0;
    };
    using InputSender = std::function<CommanderResult( const Input& )>;
    // Asked before a paste of more than one line is sent; true sends it.
    using PasteConfirmer = std::function<bool( int lines )>;

    explicit TerminalScreenView( Executor executor, QWidget* parent = nullptr );

    // Reads the state and screen again; repeated calls before it runs coalesce to one.
    void refresh();
    // The last status line (also shown above the screen).
    QString statusText() const;
    // Text of one screen row as currently shown (concealed cells are blank); for tests.
    QString rowText( int row ) const;

    // UT03a. The sender delivers typed input; without one the view never takes keys.
    void setInputSender( InputSender sender );
    // The checkable "Type into device" control, shown on the status line.
    void setInputAction( QAction* action );
    // The device name shown while input is armed (the serial port).
    void setEndpointName( const QString& name );
    void setPasteConfirmer( PasteConfirmer confirmer );

    QVariant inputMethodQuery( Qt::InputMethodQuery query ) const override;

protected:
    bool event( QEvent* event ) override;
    void inputMethodEvent( QInputMethodEvent* event ) override;

private:
    struct ShownCell {
        QString text;
        int width = 1;
        QColor foreground;
        QColor background;
        bool bold = false;
        bool italic = false;
        bool underline = false;
        bool reverse = false;
    };
    void reload();
    bool loadScreen( const QVariantMap& state );
    void applyInputState( const QVariantMap& state );
    // The input a key press stands for, or nothing when the key belongs to the application.
    std::optional<Input> inputForKey( const QKeyEvent& key ) const;
    static bool isPasteChord( const QKeyEvent& key );
    void sendInput( Input input );
    void pasteClipboard();

    Executor executor_;
    InputSender inputSender_;
    PasteConfirmer pasteConfirmer_;
    QString endpointName_;
    QLabel* status_ = nullptr;
    QHBoxLayout* statusRow_ = nullptr;
    QScrollArea* scroll_ = nullptr;
    TerminalScreenCanvas* canvas_ = nullptr;
    // Input is active from the arm request until disarmed (arming included): keys are taken.
    bool inputActive_ = false;
    bool inputArmed_ = false;
    QString inputEndpointId_;
    quint64 inputGeneration_ = 0;
    // A refusal of the last send, shown until the next refresh after a successful one.
    QString inputNotice_;
    bool refreshPending_ = false;
    int columns_ = 0;
    int rows_ = 0;
    int cursorRow_ = -1;
    int cursorColumn_ = -1;
    bool cursorVisible_ = false;
    QVector<ShownCell> cells_;

    friend class TerminalScreenCanvas;
};
