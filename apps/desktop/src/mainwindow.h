// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "workspace.h"

#include <QKeySequence>
#include <QList>
#include <QMainWindow>
#include <QPointer>

#include <memory>

class QAction;
class QCloseEvent;
class QLabel;
class QMouseEvent;
class QTabWidget;

namespace dirhatch {

class CoreClient;
struct ThemeSourceInfo;

// A window with tabs. Each tab is a Workspace: two panels with their
// terminals, independent of the other tabs and windows. The tab bar sits
// above the panels and shows from two tabs on; when the tabs do not fit,
// buttons at its left and right ends scroll it.
//
// Every command is in a menu, with its keys: File, Edit, Mark, View, Go,
// Terminal, Editor, Window, and Help (menus.cpp). The keys follow
// internal/planning/keyboard-shortcuts.md: F-keys from Midnight Commander and
// Total Commander, Ctrl keys (Cmd on macOS) from Finder, Explorer, and text
// editors. A command works only where it belongs: panel commands while the
// keyboard is in the panels, terminal commands in the terminal, editor
// commands while the viewer or editor is open. So one key can do one thing
// in the panels and another in the editor (F4 edits a file; in the editor
// it replaces). Cmd+W (Ctrl+W) closes the editor while one is open, else
// the tab.
//
// File menu: New Window (Ctrl+N, Cmd+N on macOS) and New Tab (Ctrl+T) open
// the home folder in both panels. New Window with Current Tabs opens this
// window's tabs again in a new window, and New Tab with Current Panels
// (Ctrl+Shift+T) this tab's folders in a new tab, on servers too. Close
// Tab (Ctrl+W) and Close Window (Ctrl+Shift+W) ask first, unless the user
// chose "Don't ask again"; the menu item Ask Before Closing Tabs and
// Windows turns the question on again. Closing the last tab closes the
// window.
//
// Window menu: Show Previous Tab and Show Next Tab (Cmd+Shift+[ and
// Cmd+Shift+] on macOS; Ctrl+Shift+[ and ], or Ctrl+Shift+Tab and Ctrl+Tab
// elsewhere), Show Tab 1…9 (Cmd+1…9, Ctrl+1…9), and Move Tab to New
// Window. A tab moves to another window with everything in it (shells,
// connections, copies, the editor): with that command, or by dragging it
// out of the tab bar onto another window, or outside all windows for a new
// one (Esc cancels).
//
// Help menu: Check for Updates, and whether DirHatch does that by itself
// once a day (UpdateChecker).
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

    // The File and Window menus' commands. New windows delete themselves
    // when closed.
    Workspace *newTab();
    Workspace *newTabWithCurrentPanels();
    MainWindow *newWindow();
    MainWindow *newWindowWithCurrentTabs();
    // These ask first (see asksBeforeClosing()).
    void closeTab(int index);
    void closeWindow();
    // They go round: after the last tab comes the first.
    void showPreviousTab();
    void showNextTab();
    // Returns nullptr if tab is the only one here.
    MainWindow *moveTabToNewWindow(Workspace *tab);
    // Moves tab to target at index (-1: at the end) and shows it there. A
    // window without tabs closes.
    void moveTab(Workspace *tab, MainWindow *target, int index = -1);
    // Where a tab dragged out of the tab bar lands: another window (at the
    // tab under globalPos, if over its tab bar), or a new window outside
    // all windows.
    void dropTab(Workspace *tab, const QPoint &globalPos);

    // Whether closing a tab or window asks first. A setting, true by default.
    static bool asksBeforeClosing();
    static void setAsksBeforeClosing(bool ask);

    // Makes a DirHatch theme from a file of another program and chooses it.
    void importTheme(const ThemeSourceInfo &source, const QString &path);

    // Asks for a newer version of DirHatch and shows the answer.
    void checkForUpdates();
    // Shows the update that an automatic check found, over the window in use.
    static void announceUpdate();

protected:
    // The title bar's close button asks like Close Window; close() called
    // by code (after the menu asked, or when the app quits) does not. An
    // editor with unsaved changes asks to save them first.
    void closeEvent(QCloseEvent *event) override;
    // Drags tabs out of the tab bar.
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    // Opens with tab, taken from another window.
    MainWindow(CoreClient *core, Workspace *tab);
    void setUp();
    void createMenus();
    void fillThemeMenu(QMenu *menu);
    void applyTheme();
    void duplicateTheme();
    // Asks for a theme file of another program and imports it.
    void openThemeOf(const ThemeSourceInfo &source);
    // Opens the folder in the active panel, with the cursor on fileName.
    void showThemesFolder(const QString &fileName);
    void showThemeProblem();
    Workspace *addWorkspace(const Workspace::Locations &start, int index);
    void insertWorkspace(Workspace *workspace, int index);
    // Removes workspace from the tabs without deleting it.
    void takeWorkspace(Workspace *workspace);
    void removeWorkspace(Workspace *workspace);
    MainWindow *openWindow(const QList<Workspace::Locations> &tabs, int current);
    // Shows a window opened from this one, next to it.
    MainWindow *showNewWindow(MainWindow *window);
    void showTab(int step);
    bool dragTab(QMouseEvent *event);
    // Ends dragging a tab out; drops it at globalPos unless cancelled.
    void finishTabDrag(const QPoint &globalPos, bool cancelled);
    void updateTab(Workspace *workspace);
    void onCurrentChanged();
    void updateActions();
    // Asks whether to close tab, or the window if tab is nullptr. False if
    // the user says no, or if tab or this window closed meanwhile: then the
    // caller must not touch them.
    bool confirmClose(Workspace *tab);

    CoreClient *m_core;
    QTabWidget *m_tabs;
    // Where the menus' commands work; updateActions() turns them on and off.
    // The panels have the keyboard (the viewer and editor are closed).
    QList<QAction *> m_panelActions;
    // The terminal has the keyboard.
    QList<QAction *> m_terminalActions;
    // The viewer or editor is open; only the viewer; only the editor.
    QList<QAction *> m_editorActions;
    QList<QAction *> m_viewerActions;
    QList<QAction *> m_editingActions;
    // The viewer and editor are closed.
    QList<QAction *> m_noEditorActions;
    // Off with one tab.
    QList<QAction *> m_tabActions;
    // Show Tab 1…9.
    QList<QAction *> m_goToTabActions;
    QAction *m_closeTab = nullptr;
    QAction *m_terminalFull = nullptr;
    // Editor commands with other keys in the viewer.
    struct ContextKeys
    {
        QAction *action;
        QList<QKeySequence> viewer;
        QList<QKeySequence> editing;
    };
    QList<ContextKeys> m_contextKeys;
    // The window closes once the editors with unsaved changes have closed.
    bool m_closing = false;
    bool m_checkingForUpdates = false;

    // A tab being dragged with the mouse: QTabBar moves it within the bar,
    // this window takes over once it leaves the bar.
    QPointer<Workspace> m_draggedTab;
    bool m_dragOut = false;
    // Set while QTabBar ends its own drag.
    bool m_endingBarDrag = false;
    // Follows the mouse while a tab is dragged out.
    std::unique_ptr<QLabel> m_dragPreview;
};

} // namespace dirhatch
