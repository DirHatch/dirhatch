// SPDX-License-Identifier: MPL-2.0

// The menus of MainWindow, their keys, and where each command works. The
// keys follow internal/planning/keyboard-shortcuts.md.

#include "mainwindow.h"

#include "commandline.h"
#include "connectionmanager.h"
#include "editorview.h"
#include "filepanel.h"
#include "keys.h"
#include "terminalwidget.h"
#include "updatechecker.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QStatusBar>
#include <QTabWidget>
#include <QTableView>

#include <utility>

namespace dirhatch {

namespace {

using Keys = QList<QKeySequence>;

// On macOS Qt::CTRL is Cmd, Qt::META the Control key, and Qt::ALT Option.
Keys keys([[maybe_unused]] const Keys &mac, [[maybe_unused]] const Keys &windows,
          [[maybe_unused]] const Keys &linux_)
{
#if defined(Q_OS_MACOS)
    return mac;
#elif defined(Q_OS_WIN)
    return windows;
#else
    return linux_;
#endif
}

Keys keys(const Keys &mac, const Keys &other)
{
    return keys(mac, other, other);
}

// The Return key and the number pad's Enter.
Keys enterKeys(Qt::KeyboardModifiers modifiers)
{
    return {QKeySequence(QKeyCombination(modifiers, Qt::Key_Return)),
            QKeySequence(QKeyCombination(modifiers, Qt::Key_Enter))};
}

void enableAll(const QList<QAction *> &actions, bool enabled)
{
    for (QAction *action : actions)
        action->setEnabled(enabled);
}

} // namespace

void MainWindow::createMenus()
{
    const auto add = [this](QMenu *menu, const QString &text, const Keys &shortcuts, auto &&slot) {
        QAction *action = menu->addAction(text);
        action->setShortcuts(shortcuts);
        connect(action, &QAction::triggered, this, std::forward<decltype(slot)>(slot));
        return action;
    };
    // The current tab, and its active panel.
    const auto tab = [this] { return currentWorkspace(); };
    const auto panel = [this] { return currentWorkspace()->activePanel(); };

    // File
    QMenu *file = menuBar()->addMenu(tr("&File"));
    add(file, tr("&New Window"), {Qt::CTRL | Qt::Key_N}, [this] { newWindow(); });
    add(file, tr("New &Tab"), {Qt::CTRL | Qt::Key_T}, [this] { newTab(); });
    // Its old key, Ctrl+Shift+N, makes a folder now, as in Finder and Explorer.
    add(file, tr("New Window with Current Tabs"), {}, [this] { newWindowWithCurrentTabs(); });
    add(file, tr("New Tab with Current Panels"), {Qt::CTRL | Qt::SHIFT | Qt::Key_T},
        [this] { newTabWithCurrentPanels(); });
    file->addSeparator();
    m_panelActions = {
        add(file, tr("New &Folder…"), {Qt::Key_F7, Qt::CTRL | Qt::SHIFT | Qt::Key_N},
            [tab] { tab()->startMakeDir(); }),
        add(file, tr("New File…"), {Qt::SHIFT | Qt::Key_F4}, [tab] { tab()->startNewFile(); }),
    };
    file->addSeparator();
#if defined(Q_OS_MACOS)
    const QString revealText = tr("Show in Finder");
#elif defined(Q_OS_WIN)
    const QString revealText = tr("Show in Explorer");
#else
    const QString revealText = tr("Show in File Manager");
#endif
    m_panelActions += {
        add(file, tr("&View"), keys({Qt::Key_F3, Qt::CTRL | Qt::Key_Y}, {Qt::Key_F3}),
            [tab] { tab()->openEditor(false); }),
        add(file, tr("&Edit"), keys({Qt::Key_F4, Qt::CTRL | Qt::Key_E}, {Qt::Key_F4}),
            [tab] { tab()->openEditor(true); }),
        add(file, tr("Open with Default App"),
            keys({Qt::CTRL | Qt::Key_O}, enterKeys(Qt::ShiftModifier)),
            [tab] { tab()->openWithSystemApp(); }),
        add(file, revealText,
            keys({Qt::ALT | Qt::CTRL | Qt::Key_R}, {Qt::SHIFT | Qt::ALT | Qt::Key_R},
                 {Qt::CTRL | Qt::ALT | Qt::Key_R}),
            [tab] { tab()->revealInFileManager(); }),
        add(file, IsMac ? tr("Get Info…") : tr("P&roperties…"),
            keys({Qt::CTRL | Qt::Key_I}, enterKeys(Qt::AltModifier)),
            [tab] { tab()->startProperties(); }),
    };
    file->addSeparator();
#ifdef Q_OS_WIN
    const QString trash = tr("Move to Recycle Bin…");
#else
    const QString trash = tr("Move to Trash…");
#endif
    m_panelActions += {
        add(file, tr("&Copy…"), {Qt::Key_F5}, [tab] { tab()->startCopy(false); }),
        add(file, tr("&Move…"), {Qt::Key_F6}, [tab] { tab()->startCopy(true); }),
        add(file, tr("Copy Here…"), {Qt::SHIFT | Qt::Key_F5},
            [tab] { tab()->startCopyInPlace(false); }),
        add(file, tr("&Rename…"), {Qt::SHIFT | Qt::Key_F6, Qt::Key_F2},
            [tab] { tab()->startCopyInPlace(true); }),
        add(file, trash,
            keys({Qt::Key_F8, Qt::CTRL | Qt::Key_Backspace}, {Qt::Key_F8, Qt::Key_Delete}),
            [tab] { tab()->startDelete(false); }),
        add(file, tr("&Delete for Good…"),
            keys({Qt::SHIFT | Qt::Key_F8, Qt::ALT | Qt::CTRL | Qt::Key_Backspace},
                 {Qt::SHIFT | Qt::Key_F8, Qt::SHIFT | Qt::Key_Delete}),
            [tab] { tab()->startDelete(true); }),
    };
    file->addSeparator();
    QAction *forget = add(file, tr("Forget SSH Agent Forwarding Answers"), {}, [this] {
        ConnectionManager::forgetForwardAgentAnswers();
        currentWorkspace()->statusBar()->showMessage(
            tr("DirHatch will ask again about forwarding the SSH agent (from the next "
               "connection)."),
            8000);
    });
    forget->setToolTip(tr("DirHatch asks again whether to forward your SSH agent to servers "
                          "that ~/.ssh/config says nothing about."));
    QAction *ask =
        add(file, tr("Ask Before Closing Tabs and Windows"), {}, &MainWindow::setAsksBeforeClosing);
    ask->setCheckable(true);
    // Another window may have changed the setting.
    connect(file, &QMenu::aboutToShow, ask, [ask] { ask->setChecked(asksBeforeClosing()); });
    file->addSeparator();
    m_closeTab = add(file, tr("Close T&ab"), {Qt::CTRL | Qt::Key_W}, [this] {
        // Cmd+W in the editor closes the editor, as in other editors.
        if (EditorView *editor = currentWorkspace()->editorView())
            editor->requestClose();
        else
            closeTab(m_tabs->currentIndex());
    });
    add(file, tr("Close &Window"), {Qt::CTRL | Qt::SHIFT | Qt::Key_W}, [this] { closeWindow(); });

    // Edit: files on the clipboard, and names for the command line.
    QMenu *edit = menuBar()->addMenu(tr("&Edit"));
    m_panelActions += {
        add(edit, tr("Copy to Clipboard"), {Qt::CTRL | Qt::Key_C},
            [tab] { tab()->copyFilesToClipboard(false); }),
        // Finder has no Cut for files: Copy, then Move Here.
        add(edit, tr("Cut to Clipboard"), keys({}, {Qt::CTRL | Qt::Key_X}),
            [tab] { tab()->copyFilesToClipboard(true); }),
        add(edit, tr("Paste"), {Qt::CTRL | Qt::Key_V}, [tab] { tab()->paste(false); }),
        add(edit, tr("Move Here"), keys({Qt::ALT | Qt::CTRL | Qt::Key_V}, {}),
            [tab] { tab()->paste(true); }),
    };
    edit->addSeparator();
    m_panelActions += {
        add(edit, tr("Copy Full Path"),
            keys({Qt::ALT | Qt::CTRL | Qt::Key_C}, {Qt::CTRL | Qt::SHIFT | Qt::Key_C}),
            [tab] { tab()->copyFullPath(); }),
        add(edit, tr("Put Name in Command Line"), enterKeys(PhysicalControl),
            [tab] { tab()->insertCurrentName(false); }),
        add(edit, tr("Put Full Path in Command Line"),
            enterKeys(PhysicalControl | Qt::ShiftModifier),
            [tab] { tab()->insertCurrentName(true); }),
    };
    edit->addSeparator();
    m_panelActions += add(edit, tr("Quick Search"), {controlKey(Qt::Key_S)},
                          [panel] { panel()->startQuickSearch(); });

    // Mark
    QMenu *mark = menuBar()->addMenu(tr("&Mark"));
    m_panelActions += {
        add(mark, tr("Mark by Mask…"), {Qt::Key_Plus}, [tab] { tab()->startMarkByMask(true); }),
        add(mark, tr("Unmark by Mask…"), {Qt::Key_Minus}, [tab] { tab()->startMarkByMask(false); }),
        add(mark, tr("Invert Marks"), {Qt::Key_Asterisk}, [tab] { tab()->invertMarks(); }),
    };
    mark->addSeparator();
    m_panelActions += {
        add(mark, tr("Mark All"), {Qt::CTRL | Qt::Key_A}, [tab] { tab()->markAll(true); }),
        add(mark, tr("Unmark All"),
            keys({Qt::ALT | Qt::CTRL | Qt::Key_A}, {Qt::CTRL | Qt::SHIFT | Qt::Key_A}),
            [tab] { tab()->markAll(false); }),
    };
    mark->addSeparator();
    m_panelActions += add(mark, tr("Compare Folders"), {Qt::SHIFT | Qt::Key_F2},
                          [tab] { tab()->compareFolders(); });

    // View
    QMenu *view = menuBar()->addMenu(tr("&View"));
    QAction *hidden = add(view, tr("Show Hidden Files"),
                          keys({Qt::CTRL | Qt::SHIFT | Qt::Key_Period},
                               {Qt::CTRL | Qt::Key_H, Qt::ALT | Qt::Key_Period}),
                          [] {
                              const bool show = !Workspace::showsHiddenFiles();
                              Workspace::setShowsHiddenFiles(show);
                              // A setting for all windows.
                              for (QWidget *widget : QApplication::topLevelWidgets()) {
                                  if (auto *window = qobject_cast<MainWindow *>(widget)) {
                                      for (int i = 0; i < window->workspaceCount(); ++i)
                                          window->workspace(i)->setShowHidden(show);
                                  }
                              }
                          });
    hidden->setCheckable(true);
    m_panelActions += hidden;
    QMenu *sort = view->addMenu(tr("Sort By"));
    auto *sortGroup = new QActionGroup(sort);
    using SortKey = DirectoryModel::SortKey;
    const std::pair<SortKey, QString> sortKeys[] = {
        {SortKey::Name, tr("Name")},
        {SortKey::Extension, tr("Extension")},
        {SortKey::Modified, tr("Date Modified")},
        {SortKey::Size, tr("Size")},
    };
    // Finder's numbers on macOS (1, 2, 5, 6), Ctrl+F3…F6 as in Total Commander.
    const int macKeys[] = {Qt::Key_1, Qt::Key_2, Qt::Key_5, Qt::Key_6};
    for (int i = 0; i < 4; ++i) {
        const SortKey key = sortKeys[i].first;
        QAction *action = add(sort, sortKeys[i].second,
                              keys({Qt::META | Qt::ALT | Qt::CTRL | Qt::Key(macKeys[i])},
                                   {Qt::CTRL | Qt::Key(Qt::Key_F3 + i)}),
                              [panel, key] { panel()->sortBy(key); });
        action->setCheckable(true);
        action->setData(int(key));
        sortGroup->addAction(action);
        m_panelActions += action;
    }
    connect(view, &QMenu::aboutToShow, this, [this, hidden, sortGroup] {
        hidden->setChecked(Workspace::showsHiddenFiles());
        const int key = int(currentWorkspace()->activePanel()->model()->sortKey());
        for (QAction *action : sortGroup->actions())
            action->setChecked(action->data().toInt() == key);
    });
    QMenu *theme = view->addMenu(tr("&Theme"));
    // The user's themes and the choice may change at any time.
    connect(theme, &QMenu::aboutToShow, this, [this, theme] { fillThemeMenu(theme); });
    // Now too: macOS hides empty menus.
    fillThemeMenu(theme);
    view->addSeparator();
    m_panelActions +=
        add(view, tr("Count Folder Sizes"), enterKeys(Qt::AltModifier | Qt::ShiftModifier),
            [tab] { tab()->countFolderSizes(); });
    // Ctrl+Space as in Midnight Commander; macOS uses it to change the
    // input language.
    m_panelActions += add(view, tr("Count Folder Under Cursor"),
                          keys(enterKeys(Qt::AltModifier), {Qt::CTRL | Qt::Key_Space}),
                          [tab] { tab()->countCurrentFolder(); });
    m_panelActions +=
        add(view, tr("Reload"), {Qt::CTRL | Qt::Key_R}, [panel] { panel()->model()->reload(); });

    // Go
    QMenu *go = menuBar()->addMenu(tr("&Go"));
    m_panelActions += {
        add(go, tr("Back"), keys({Qt::CTRL | Qt::Key_BracketLeft}, {Qt::ALT | Qt::Key_Left}),
            [panel] { panel()->goBack(); }),
        add(go, tr("Forward"), keys({Qt::CTRL | Qt::Key_BracketRight}, {Qt::ALT | Qt::Key_Right}),
            [panel] { panel()->goForward(); }),
        add(go, tr("Parent Folder"),
            keys({Qt::CTRL | Qt::Key_Up}, {Qt::CTRL | Qt::Key_PageUp, Qt::ALT | Qt::Key_Up}),
            [panel] { panel()->goToParent(); }),
    };
    go->addSeparator();
    m_panelActions += {
        add(go, tr("&Edit Path…"),
            keys({Qt::CTRL | Qt::Key_L, Qt::CTRL | Qt::SHIFT | Qt::Key_G}, {Qt::CTRL | Qt::Key_L}),
            [panel] { panel()->editPath(); }),
        add(go, tr("Go to &Local Disk"), {Qt::CTRL | Qt::SHIFT | Qt::Key_K},
            [panel] {
                panel()->goToLocalDisk();
                panel()->view()->setFocus();
            }),
        add(go, tr("&Connect to Server…"), {Qt::CTRL | Qt::Key_K},
            [tab] { tab()->showConnectDialog(); }),
    };
    go->addSeparator();
    m_panelActions += {
        add(go, tr("Open in Other Panel"), {Qt::ALT | Qt::Key_O},
            [tab] { tab()->openInOtherPanel(tab()->activePanel(), true); }),
        add(go, tr("Open This Folder in Other Panel"), {Qt::ALT | Qt::Key_I},
            [tab] { tab()->openInOtherPanel(tab()->activePanel(), false); }),
        add(go, tr("Swap Panels"), {controlKey(Qt::Key_U)}, [tab] { tab()->swapPanels(); }),
    };

    // Terminal
    QMenu *terminal = menuBar()->addMenu(tr("&Terminal"));
    const auto shell = [this] { return currentWorkspace()->terminal(); };
    m_noEditorActions = {
        add(terminal, tr("Show or Hide Terminal"), {controlKey(Qt::Key_O)},
            [tab] { tab()->toggleMode(); }),
        add(terminal, tr("Switch Between Panels and Terminal"), {controlKey(Qt::Key_QuoteLeft)},
            [tab] { tab()->toggleTerminalFocus(); }),
    };
    m_terminalFull = add(terminal, tr("Terminal in Whole Window"),
                         keys({Qt::CTRL | Qt::SHIFT | Qt::Key_Return},
                              enterKeys(Qt::ControlModifier | Qt::ShiftModifier)),
                         [tab] { tab()->setTerminalFull(!tab()->isTerminalFull()); });
    terminal->addSeparator();
    m_terminalActions = {
        add(terminal, tr("Copy"), keys({Qt::CTRL | Qt::Key_C}, {Qt::CTRL | Qt::SHIFT | Qt::Key_C}),
            [shell] { shell()->copy(); }),
        add(terminal, tr("Paste"),
            keys({Qt::CTRL | Qt::Key_V},
                 {Qt::CTRL | Qt::SHIFT | Qt::Key_V, Qt::SHIFT | Qt::Key_Insert}),
            [shell] { shell()->paste(); }),
        add(terminal, tr("Select All"),
            keys({Qt::CTRL | Qt::Key_A}, {Qt::CTRL | Qt::SHIFT | Qt::Key_A}),
            [shell] { shell()->selectAll(); }),
        add(terminal, tr("Clear"), keys({Qt::CTRL | Qt::Key_K}, {Qt::CTRL | Qt::SHIFT | Qt::Key_K}),
            [shell] { shell()->clear(); }),
    };
    terminal->addSeparator();
    m_terminalActions += {
        add(terminal, tr("Scroll to Top"),
            keys({Qt::CTRL | Qt::Key_Home}, {Qt::CTRL | Qt::SHIFT | Qt::Key_Home}),
            [shell] { shell()->scrollToTop(); }),
        add(terminal, tr("Scroll to Bottom"),
            keys({Qt::CTRL | Qt::Key_End}, {Qt::CTRL | Qt::SHIFT | Qt::Key_End}),
            [shell] { shell()->scrollToBottom(); }),
        add(terminal, tr("Previous Command"),
            keys({Qt::CTRL | Qt::Key_Up}, {Qt::CTRL | Qt::Key_Up}),
            [shell] { shell()->jumpToPrompt(true); }),
        add(terminal, tr("Next Command"),
            keys({Qt::CTRL | Qt::Key_Down}, {Qt::CTRL | Qt::Key_Down}),
            [shell] { shell()->jumpToPrompt(false); }),
    };

    // Editor: the viewer and the editor.
    QMenu *editorMenu = menuBar()->addMenu(tr("E&ditor"));
    const auto editor = [this] { return currentWorkspace()->editorView(); };
    m_editingActions = {
        add(editorMenu, tr("Save"), {Qt::Key_F2, Qt::CTRL | Qt::Key_S},
            [editor] { editor()->save(); }),
        add(editorMenu, tr("Save As…"), {Qt::SHIFT | Qt::Key_F2, Qt::CTRL | Qt::SHIFT | Qt::Key_S},
            [editor] { editor()->saveAs(); }),
    };
    m_editorActions = {
        add(editorMenu, tr("Reload from Disk"), {Qt::CTRL | Qt::Key_R},
            [editor] { editor()->reload(); }),
    };
    m_viewerActions = {
        add(editorMenu, tr("Edit File"), {Qt::Key_F4}, [editor] { editor()->startEditing(); }),
    };
    QAction *close = add(editorMenu, tr("Close"), {}, [editor] { editor()->closeFindOrView(); });
    m_contextKeys.append({close,
                          {Qt::Key_F3, Qt::Key_Escape, Qt::Key_F10, Qt::Key_Q},
                          {Qt::Key_Escape, Qt::Key_F10}});
    editorMenu->addSeparator();
    QAction *find = add(editorMenu, tr("Find…"), {}, [editor] { editor()->showFind(); });
    m_contextKeys.append({find,
                          {Qt::Key_F7, Qt::CTRL | Qt::Key_F, Qt::Key_Slash},
                          {Qt::Key_F7, Qt::CTRL | Qt::Key_F}});
    // F3 closes the viewer, as in Midnight Commander: there n and Shift+N
    // find, as in less.
    QAction *findNext = add(editorMenu, tr("Find Next"), {}, [editor] {
        if (editor()->findField()->text().isEmpty())
            editor()->showFind();
        else
            editor()->findNext(true);
    });
    m_contextKeys.append({findNext, keys({Qt::CTRL | Qt::Key_G, Qt::Key_N}, {Qt::Key_N}),
                          keys({Qt::Key_F3, Qt::CTRL | Qt::Key_G}, {Qt::Key_F3})});
    QAction *findPrevious = add(editorMenu, tr("Find Previous"), {}, [editor] {
        if (editor()->findField()->text().isEmpty())
            editor()->showFind();
        else
            editor()->findNext(false);
    });
    m_contextKeys.append(
        {findPrevious,
         keys({Qt::CTRL | Qt::SHIFT | Qt::Key_G, Qt::SHIFT | Qt::Key_N}, {Qt::SHIFT | Qt::Key_N}),
         keys({Qt::SHIFT | Qt::Key_F3, Qt::CTRL | Qt::SHIFT | Qt::Key_G},
              {Qt::SHIFT | Qt::Key_F3})});
    m_editingActions +=
        add(editorMenu, tr("Replace…"),
            keys({Qt::Key_F4, Qt::ALT | Qt::CTRL | Qt::Key_F}, {Qt::Key_F4, Qt::CTRL | Qt::Key_H}),
            [editor] { editor()->showFind(true); });
    m_editorActions += add(editorMenu, tr("Go to Line…"), {controlKey(Qt::Key_G)},
                           [editor] { editor()->goToLine(); });
    editorMenu->addSeparator();
    m_editingActions += {
        add(editorMenu, tr("Toggle Comment"), {Qt::CTRL | Qt::Key_Slash},
            [editor] { editor()->toggleComment(); }),
        add(editorMenu, tr("Select Next Match"), {Qt::CTRL | Qt::Key_D},
            [editor] { editor()->selectNextMatch(); }),
    };
    m_editorActions += add(editorMenu, tr("Select Line"), {Qt::CTRL | Qt::Key_L},
                           [editor] { editor()->selectLines(); });
    m_editingActions += {
        add(editorMenu, tr("Duplicate Line"), {Qt::CTRL | Qt::SHIFT | Qt::Key_D},
            [editor] { editor()->duplicateLines(); }),
        add(editorMenu, tr("Delete Line"), {Qt::CTRL | Qt::SHIFT | Qt::Key_K},
            [editor] { editor()->deleteLines(); }),
        add(editorMenu, tr("Move Line Up"),
            keys({Qt::META | Qt::CTRL | Qt::Key_Up}, {Qt::CTRL | Qt::SHIFT | Qt::Key_Up}),
            [editor] { editor()->moveLines(true); }),
        add(editorMenu, tr("Move Line Down"),
            keys({Qt::META | Qt::CTRL | Qt::Key_Down}, {Qt::CTRL | Qt::SHIFT | Qt::Key_Down}),
            [editor] { editor()->moveLines(false); }),
        add(editorMenu, tr("Indent"), {Qt::CTRL | Qt::Key_BracketRight},
            [editor] { editor()->indentLines(true); }),
        add(editorMenu, tr("Outdent"), {Qt::CTRL | Qt::Key_BracketLeft},
            [editor] { editor()->indentLines(false); }),
    };
    m_editorActions += add(editorMenu, tr("Go to Matching Bracket"), {controlKey(Qt::Key_M)},
                           [editor] { editor()->goToMatchingBracket(); });
    editorMenu->addSeparator();
    QAction *wrap = add(editorMenu, tr("Line Wrap"), {}, [editor] { editor()->toggleWrap(); });
    m_contextKeys.append({wrap, {Qt::Key_F2, Qt::ALT | Qt::Key_Z}, {Qt::ALT | Qt::Key_Z}});
    m_editorActions += {close,
                        find,
                        findNext,
                        findPrevious,
                        wrap,
                        add(editorMenu, tr("Encoding…"), {Qt::SHIFT | Qt::Key_F8},
                            [editor] { editor()->chooseEncoding(); })};
    editorMenu->addSeparator();
    m_viewerActions += {
        add(editorMenu, tr("Page Down"), {Qt::Key_Space}, [editor] { editor()->movePage(true); }),
        add(editorMenu, tr("Page Up"), {Qt::SHIFT | Qt::Key_Space},
            [editor] { editor()->movePage(false); }),
        add(editorMenu, tr("Start of File"), {Qt::Key_G}, [editor] { editor()->goToEdge(false); }),
        add(editorMenu, tr("End of File"), {Qt::SHIFT | Qt::Key_G},
            [editor] { editor()->goToEdge(true); }),
        add(editorMenu, tr("Next File"),
            keys({Qt::ALT | Qt::CTRL | Qt::Key_Right}, {Qt::CTRL | Qt::Key_PageDown}),
            [tab] { tab()->viewSiblingFile(1); }),
        add(editorMenu, tr("Previous File"),
            keys({Qt::ALT | Qt::CTRL | Qt::Key_Left}, {Qt::CTRL | Qt::Key_PageUp}),
            [tab] { tab()->viewSiblingFile(-1); }),
    };

    // Window
    QMenu *window = menuBar()->addMenu(tr("&Window"));
    // Cmd+Shift+[ and ] on macOS, as in other apps. One sequence for each
    // key: if two sequences of an action matched the same keys, Qt would
    // find them ambiguous and do nothing.
    QList<QKeySequence> previousKeys{QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_BracketLeft)};
    QList<QKeySequence> nextKeys{QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_BracketRight)};
#ifndef Q_OS_MACOS
    // Not Ctrl+Shift+Backtab: on Windows, Shift+Tab does not give that.
    previousKeys.append(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Tab));
    nextKeys.append(QKeySequence(Qt::CTRL | Qt::Key_Tab));
#endif
    m_tabActions = {
        add(window, tr("Show &Previous Tab"), previousKeys, [this] { showPreviousTab(); }),
        add(window, tr("Show Ne&xt Tab"), nextKeys, [this] { showNextTab(); }),
    };
    QMenu *showTab = window->addMenu(tr("Show Tab"));
    for (int i = 0; i < 9; ++i) {
        m_goToTabActions +=
            add(showTab, tr("Tab %1").arg(i + 1), {Qt::CTRL | Qt::Key(Qt::Key_1 + i)},
                [this, i] { m_tabs->setCurrentIndex(i); });
    }
    window->addSeparator();
    m_tabActions += add(window, tr("&Move Tab to New Window"), {},
                        [this] { moveTabToNewWindow(currentWorkspace()); });

    // Help
    QMenu *help = menuBar()->addMenu(tr("&Help"));
    add(help, tr("Check for &Updates…"), {}, [this] { checkForUpdates(); });
    QAction *automatic = add(help, tr("Check for Updates &Automatically"), {}, [](bool on) {
        UpdateChecker::instance()->setChecksAutomatically(on);
    });
    automatic->setCheckable(true);
    automatic->setChecked(UpdateChecker::checksAutomatically());
    // Another window or the update dialog changed the setting.
    connect(UpdateChecker::instance(), &UpdateChecker::checksAutomaticallyChanged, automatic,
            &QAction::setChecked);
    // Another running DirHatch may have changed it too.
    connect(help, &QMenu::aboutToShow, automatic,
            [automatic] { automatic->setChecked(UpdateChecker::checksAutomatically()); });
}

void MainWindow::updateActions()
{
    Workspace *workspace = currentWorkspace();
    EditorView *editor = workspace ? workspace->editorView() : nullptr;
    const bool editing = editor && editor->isEditing();
    // The widget that has (or last had) the keyboard in this tab: menus and
    // other windows do not change it.
    const bool inTerminal =
        workspace && !editor && qobject_cast<TerminalWidget *>(workspace->focusWidget());
    enableAll(m_panelActions, workspace && !editor && !inTerminal);
    enableAll(m_terminalActions, inTerminal);
    enableAll(m_noEditorActions, workspace && !editor);
    enableAll(m_editorActions, editor);
    enableAll(m_viewerActions, editor && !editing);
    enableAll(m_editingActions, editing);
    // Ctrl+Shift+Enter puts a path into the command line in the panels.
    m_terminalFull->setEnabled(workspace && !editor &&
                               workspace->mode() == Workspace::Mode::Terminal &&
                               (IsMac || inTerminal));
    for (const ContextKeys &context : std::as_const(m_contextKeys)) {
        const Keys &wanted = editing ? context.editing : context.viewer;
        if (context.action->shortcuts() != wanted)
            context.action->setShortcuts(wanted);
    }
    m_closeTab->setText(!editor   ? tr("Close T&ab")
                        : editing ? tr("Close Editor")
                                  : tr("Close Viewer"));
    enableAll(m_tabActions, m_tabs->count() > 1);
    for (int i = 0; i < m_goToTabActions.size(); ++i)
        m_goToTabActions[i]->setEnabled(i < m_tabs->count());
}

} // namespace dirhatch
