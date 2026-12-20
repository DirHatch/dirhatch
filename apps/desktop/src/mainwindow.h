// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "workspace.h"

#include <QList>
#include <QMainWindow>

class QAction;
class QCloseEvent;
class QTabWidget;

namespace dirhatch {

class CoreClient;

// A window with tabs. Each tab is a Workspace: two panels with their
// terminals, independent of the other tabs and windows. The tab bar sits
// above the panels and shows from two tabs on; when the tabs do not fit,
// buttons at its left and right ends scroll it.
//
// File menu: New Window (Ctrl+N, Cmd+N on macOS) and New Tab (Ctrl+T) open
// the home folder in both panels. New Window with Current Tabs
// (Ctrl+Shift+N) opens this window's tabs again in a new window, and New
// Tab with Current Panels (Ctrl+Shift+T) this tab's folders in a new tab,
// on servers too. Close Tab (Ctrl+W) and Close Window (Ctrl+Shift+W) ask
// first, unless the user chose "Don't ask again"; the menu item Ask Before
// Closing Tabs and Windows turns the question on again. Closing the last
// tab closes the window.
class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    // Opens these tabs and shows the one at current. No tabs: one tab with
    // the home folder in both panels.
    explicit MainWindow(CoreClient *core, const QList<Workspace::Locations> &tabs = {},
                        int current = 0);
    ~MainWindow() override;

    Workspace *currentWorkspace() const;
    Workspace *workspace(int index) const;
    int workspaceCount() const;
    QTabWidget *tabs() const { return m_tabs; }

    // The File menu's commands. New windows delete themselves when closed.
    Workspace *newTab();
    Workspace *newTabWithCurrentPanels();
    MainWindow *newWindow();
    MainWindow *newWindowWithCurrentTabs();
    // These ask first (see asksBeforeClosing()).
    void closeTab(int index);
    void closeWindow();

    // Whether closing a tab or window asks first. A setting, true by default.
    static bool asksBeforeClosing();
    static void setAsksBeforeClosing(bool ask);

protected:
    // The title bar's close button asks like Close Window; close() called
    // by code (after the menu asked, or when the app quits) does not. An
    // editor with unsaved changes asks to save them first.
    void closeEvent(QCloseEvent *event) override;

private:
    void createMenus();
    Workspace *addWorkspace(const Workspace::Locations &start, int index);
    void removeWorkspace(Workspace *workspace);
    MainWindow *openWindow(const QList<Workspace::Locations> &tabs, int current);
    void updateTab(Workspace *workspace);
    void onCurrentChanged();
    void updateActions();
    // Asks whether to close tab, or the window if tab is nullptr. False if
    // the user says no, or if tab or this window closed meanwhile: then the
    // caller must not touch them.
    bool confirmClose(Workspace *tab);

    CoreClient *m_core;
    QTabWidget *m_tabs;
    // They act on the active panel: off while the viewer or editor covers it.
    QList<QAction *> m_panelActions;
    // The window closes once the editors with unsaved changes have closed.
    bool m_closing = false;
};

} // namespace dirhatch
