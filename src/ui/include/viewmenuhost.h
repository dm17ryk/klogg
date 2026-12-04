// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CILOGG_VIEWMENUHOST_H
#define CILOGG_VIEWMENUHOST_H

class QAction;
class QWidget;

// A window whose View menu holds the Wrap text, line-number and Follow file settings. The log
// views of its tabs show the same settings in their context menu (issue #292) and change them
// through these actions, so the View menu, the toolbar and the context menus share one state.
class ViewMenuHost {
public:
    struct ViewToggles {
        QAction* textWrap = nullptr;    // per tab
        QAction* lineNumbers = nullptr; // global, one for the main and one for the filtered view
        QAction* follow = nullptr;      // per tab
    };

    // The View menu actions for the context menu of `origin`, a log view of a tab. The tab of
    // `origin` becomes the current one first, so the per-tab actions show and change that tab.
    // An action is null when `origin` is not in a tab of this window.
    virtual ViewToggles viewToggles( QWidget* origin, bool filteredView ) = 0;

protected:
    ViewMenuHost() = default;
    ~ViewMenuHost() = default;
    ViewMenuHost( const ViewMenuHost& ) = default;
    ViewMenuHost& operator=( const ViewMenuHost& ) = default;
};

#endif
