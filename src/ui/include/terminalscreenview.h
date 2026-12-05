// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// UT02a: the read-only terminal screen shown in a serial session's own tab. It reads state and
// screen pages through the shared Commander route (the same one the CLI, MCP and Python use),
// keeps only the current screen, and never sends a key or a reply.

#include "commander.h"

#include <QColor>
#include <QVector>
#include <QWidget>
#include <functional>

class QLabel;
class TerminalScreenCanvas;

class TerminalScreenView : public QWidget {
    Q_OBJECT

public:
    // Runs a terminal Commander request (the caller sets the GUI origin and the tab).
    using Executor = std::function<CommanderResult( CommanderRequest )>;

    explicit TerminalScreenView( Executor executor, QWidget* parent = nullptr );

    // Reads the state and screen again; repeated calls before it runs coalesce to one.
    void refresh();
    // The last status line (also shown above the screen).
    QString statusText() const;
    // Text of one screen row as currently shown (concealed cells are blank); for tests.
    QString rowText( int row ) const;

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

    Executor executor_;
    QLabel* status_ = nullptr;
    TerminalScreenCanvas* canvas_ = nullptr;
    bool refreshPending_ = false;
    int columns_ = 0;
    int rows_ = 0;
    int cursorRow_ = -1;
    int cursorColumn_ = -1;
    bool cursorVisible_ = false;
    QVector<ShownCell> cells_;

    friend class TerminalScreenCanvas;
};
