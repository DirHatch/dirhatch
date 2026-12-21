// SPDX-License-Identifier: MPL-2.0

#include "mainwindow.h"

#include "connectionmanager.h"
#include "filepanel.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QFontMetrics>
#include <QKeyEvent>
#include <QLabel>
#include <QMenuBar>
#include <QMessageBox>
#include <QMouseEvent>
#include <QProxyStyle>
#include <QPushButton>
#include <QSettings>
#include <QStatusBar>
#include <QStyleFactory>
#include <QStyleOption>
#include <QTabBar>
#include <QTabWidget>
#include <QTableView>

#include <utility>

namespace dirhatch {

namespace {

QString askBeforeClosingKey()
{
    return QStringLiteral("window/askBeforeClosing");
}

// Qt styles put both scroll buttons of a tab bar at its right end. This
// style puts the left one at the left end, with the "torn tab" indicator
// right of it, and QTabBar shows the tabs between the two buttons. Both get
// the width QTabBar gives the buttons, so no tab goes under them. For tabs
// on top, as in MainWindow.
class TabBarStyle : public QProxyStyle
{
public:
    using QProxyStyle::QProxyStyle;

    QRect subElementRect(SubElement element, const QStyleOption *option,
                         const QWidget *widget) const override
    {
        const QRect rect = QProxyStyle::subElementRect(element, option, widget);
        if (element != SE_TabBarScrollLeftButton && element != SE_TabBarScrollRightButton &&
            element != SE_TabBarTearIndicatorLeft)
            return rect;
        const int width = proxy()->pixelMetric(PM_TabBarScrollButtonWidth, option, widget);
        const QRect bar = option->rect;
        // In left-to-right terms; visualRect() mirrors right-to-left layouts.
        QRect logical = visualRect(option->direction, bar, rect);
        if (element == SE_TabBarScrollLeftButton)
            logical = QRect(bar.left(), bar.top(), width, bar.height());
        else if (element == SE_TabBarScrollRightButton)
            logical = QRect(bar.right() + 1 - width, bar.top(), width, bar.height());
        else if (!logical.isNull())
            logical.moveLeft(bar.left() + width);
        return visualRect(option->direction, bar, logical);
    }
};

} // namespace

MainWindow::MainWindow(CoreClient *core, const QList<Workspace::Locations> &tabs, int current)
    : m_core(core)
    , m_tabs(new QTabWidget(this))
{
    setUp();
    for (const Workspace::Locations &start : tabs)
        addWorkspace(start, -1);
    if (tabs.isEmpty())
        addWorkspace({}, -1);
    m_tabs->setCurrentIndex(qBound(0, current, m_tabs->count() - 1));
    onCurrentChanged();
}

MainWindow::MainWindow(CoreClient *core, Workspace *tab)
    : m_core(core)
    , m_tabs(new QTabWidget(this))
{
    setUp();
    insertWorkspace(tab, -1);
    onCurrentChanged();
}

void MainWindow::setUp()
{
    setWindowTitle(tr("DirHatch"));
    m_tabs->setDocumentMode(true);
    m_tabs->setTabsClosable(true);
    m_tabs->setMovable(true);
    m_tabs->setTabBarAutoHide(true);
    m_tabs->setUsesScrollButtons(true);
    // Titles are cut in updateTab(); tabs that still do not fit scroll.
    m_tabs->setElideMode(Qt::ElideNone);
    QTabBar *bar = m_tabs->tabBar();
    bar->setExpanding(false);
    // Clicking a tab leaves the keyboard in the panels.
    bar->setFocusPolicy(Qt::NoFocus);
    // The window owns the style: it must live longer than the tab bar.
    auto *style = new TabBarStyle(QStyleFactory::create(QApplication::style()->name()));
    style->setParent(this);
    bar->setStyle(style);
    bar->installEventFilter(this);
    setCentralWidget(m_tabs);
    createMenus();

    connect(m_tabs, &QTabWidget::tabCloseRequested, this, &MainWindow::closeTab);
    connect(m_tabs, &QTabWidget::currentChanged, this, &MainWindow::onCurrentChanged);
    // A dialog that opens, or another app, ends dragging a tab out: the
    // mouse release would not reach the tab bar.
    connect(qApp, &QGuiApplication::focusWindowChanged, this, [this](QWindow *focus) {
        if (m_dragOut && focus != windowHandle())
            finishTabDrag({}, true);
    });
}

MainWindow::~MainWindow()
{
    // The tabs are deleted after this part of the window: no more signals.
    disconnect(qApp, nullptr, this, nullptr);
    m_tabs->disconnect(this);
    for (int i = 0; i < m_tabs->count(); ++i)
        workspace(i)->disconnect(this);
}

Workspace *MainWindow::currentWorkspace() const
{
    return qobject_cast<Workspace *>(m_tabs->currentWidget());
}

Workspace *MainWindow::workspace(int index) const
{
    return qobject_cast<Workspace *>(m_tabs->widget(index));
}

int MainWindow::workspaceCount() const
{
    return m_tabs->count();
}

void MainWindow::createMenus()
{
    QMenu *file = menuBar()->addMenu(tr("&File"));
    QAction *newWindowAction = file->addAction(tr("&New Window"));
    newWindowAction->setShortcut(Qt::CTRL | Qt::Key_N);
    connect(newWindowAction, &QAction::triggered, this, &MainWindow::newWindow);
    QAction *newTabAction = file->addAction(tr("New &Tab"));
    newTabAction->setShortcut(Qt::CTRL | Qt::Key_T);
    connect(newTabAction, &QAction::triggered, this, &MainWindow::newTab);
    QAction *copyWindow = file->addAction(tr("New Window with Current Tabs"));
    copyWindow->setShortcut(Qt::CTRL | Qt::SHIFT | Qt::Key_N);
    connect(copyWindow, &QAction::triggered, this, &MainWindow::newWindowWithCurrentTabs);
    QAction *copyTab = file->addAction(tr("New Tab with Current Panels"));
    copyTab->setShortcut(Qt::CTRL | Qt::SHIFT | Qt::Key_T);
    connect(copyTab, &QAction::triggered, this, &MainWindow::newTabWithCurrentPanels);
    file->addSeparator();

    QAction *connectAction = file->addAction(tr("&Connect to Server…"));
    connectAction->setShortcut(Qt::CTRL | Qt::Key_K);
    connect(connectAction, &QAction::triggered, this,
            [this] { currentWorkspace()->showConnectDialog(); });
    QAction *editPath = file->addAction(tr("&Edit Path"));
    editPath->setShortcut(Qt::CTRL | Qt::Key_L);
    connect(editPath, &QAction::triggered, this,
            [this] { currentWorkspace()->activePanel()->editPath(); });
    QAction *local = file->addAction(tr("Go to &Local Disk"));
    local->setShortcut(Qt::CTRL | Qt::SHIFT | Qt::Key_K);
    connect(local, &QAction::triggered, this, [this] {
        FilePanel *panel = currentWorkspace()->activePanel();
        panel->goToLocalDisk();
        panel->view()->setFocus();
    });
    m_panelActions = {connectAction, editPath, local};
    file->addSeparator();

    QAction *forget = file->addAction(tr("Forget SSH Agent Forwarding Answers"));
    forget->setToolTip(tr("DirHatch asks again whether to forward your SSH agent to servers "
                          "that ~/.ssh/config says nothing about."));
    connect(forget, &QAction::triggered, this, [this] {
        ConnectionManager::forgetForwardAgentAnswers();
        currentWorkspace()->statusBar()->showMessage(
            tr("DirHatch will ask again about forwarding the SSH agent (from the next "
               "connection)."),
            8000);
    });
    QAction *ask = file->addAction(tr("Ask Before Closing Tabs and Windows"));
    ask->setCheckable(true);
    // Another window may have changed the setting.
    connect(file, &QMenu::aboutToShow, ask, [ask] { ask->setChecked(asksBeforeClosing()); });
    connect(ask, &QAction::triggered, this, &MainWindow::setAsksBeforeClosing);
    file->addSeparator();

    QAction *closeTabAction = file->addAction(tr("Close T&ab"));
    closeTabAction->setShortcut(Qt::CTRL | Qt::Key_W);
    connect(closeTabAction, &QAction::triggered, this,
            [this] { closeTab(m_tabs->currentIndex()); });
    QAction *closeWindowAction = file->addAction(tr("Close &Window"));
    closeWindowAction->setShortcut(Qt::CTRL | Qt::SHIFT | Qt::Key_W);
    connect(closeWindowAction, &QAction::triggered, this, &MainWindow::closeWindow);

    QMenu *window = menuBar()->addMenu(tr("&Window"));
    // Cmd+Shift+[ and ] on macOS, as in other apps. One sequence for each
    // key: if two sequences of an action matched the same keys, Qt would
    // find them ambiguous and do nothing.
    QAction *previous = window->addAction(tr("Show &Previous Tab"));
    QAction *next = window->addAction(tr("Show Ne&xt Tab"));
    QList<QKeySequence> previousKeys{QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_BracketLeft)};
    QList<QKeySequence> nextKeys{QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_BracketRight)};
#ifndef Q_OS_MACOS
    // Not Ctrl+Shift+Backtab: on Windows, Shift+Tab does not give that.
    previousKeys.append(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Tab));
    nextKeys.append(QKeySequence(Qt::CTRL | Qt::Key_Tab));
#endif
    previous->setShortcuts(previousKeys);
    next->setShortcuts(nextKeys);
    connect(previous, &QAction::triggered, this, &MainWindow::showPreviousTab);
    connect(next, &QAction::triggered, this, &MainWindow::showNextTab);
    window->addSeparator();
    QAction *moveToNewWindow = window->addAction(tr("&Move Tab to New Window"));
    connect(moveToNewWindow, &QAction::triggered, this,
            [this] { moveTabToNewWindow(currentWorkspace()); });
    m_tabActions = {previous, next, moveToNewWindow};
}

Workspace *MainWindow::addWorkspace(const Workspace::Locations &start, int index)
{
    auto *workspace = new Workspace(m_core, start);
    insertWorkspace(workspace, index);
    return workspace;
}

void MainWindow::insertWorkspace(Workspace *workspace, int index)
{
    connect(workspace, &Workspace::titleChanged, this, [this, workspace] { updateTab(workspace); });
    connect(workspace, &Workspace::editorChanged, this, [this, workspace] {
        if (workspace == currentWorkspace())
            updateActions();
    });
    connect(workspace, &Workspace::readyToClose, this, [this, workspace] {
        if (m_closing)
            close();
        else
            removeWorkspace(workspace);
    });
    connect(workspace, &Workspace::closeCancelled, this, [this] { m_closing = false; });
    m_tabs->insertTab(index, workspace, QString());
    updateTab(workspace);
    updateActions();
}

void MainWindow::takeWorkspace(Workspace *workspace)
{
    workspace->disconnect(this);
    m_tabs->removeTab(m_tabs->indexOf(workspace));
    updateActions();
}

void MainWindow::removeWorkspace(Workspace *workspace)
{
    if (m_tabs->count() == 1) {
        close();
        return;
    }
    takeWorkspace(workspace);
    workspace->deleteLater();
}

Workspace *MainWindow::newTab()
{
    Workspace *workspace = addWorkspace({}, -1);
    m_tabs->setCurrentWidget(workspace);
    return workspace;
}

Workspace *MainWindow::newTabWithCurrentPanels()
{
    Workspace *workspace =
        addWorkspace(currentWorkspace()->locations(), m_tabs->currentIndex() + 1);
    m_tabs->setCurrentWidget(workspace);
    return workspace;
}

MainWindow *MainWindow::newWindow()
{
    return openWindow({}, 0);
}

MainWindow *MainWindow::newWindowWithCurrentTabs()
{
    QList<Workspace::Locations> tabs;
    for (int i = 0; i < m_tabs->count(); ++i)
        tabs.append(workspace(i)->locations());
    return openWindow(tabs, m_tabs->currentIndex());
}

MainWindow *MainWindow::openWindow(const QList<Workspace::Locations> &tabs, int current)
{
    return showNewWindow(new MainWindow(m_core, tabs, current));
}

MainWindow *MainWindow::showNewWindow(MainWindow *window)
{
    window->setAttribute(Qt::WA_DeleteOnClose);
    window->resize(size());
    window->move(pos() + QPoint(30, 30));
    window->show();
    window->raise();
    window->activateWindow();
    return window;
}

void MainWindow::closeTab(int index)
{
    Workspace *workspace = this->workspace(index);
    if (!workspace || !confirmClose(workspace))
        return;
    if (m_tabs->count() == 1) {
        close();
        return;
    }
    if (workspace->prepareClose())
        removeWorkspace(workspace);
    else
        m_tabs->setCurrentWidget(workspace); // its editor asks to save
}

void MainWindow::closeWindow()
{
    if (confirmClose(nullptr))
        close();
}

void MainWindow::showPreviousTab()
{
    showTab(-1);
}

void MainWindow::showNextTab()
{
    showTab(1);
}

void MainWindow::showTab(int step)
{
    const int count = m_tabs->count();
    if (count > 1)
        m_tabs->setCurrentIndex((m_tabs->currentIndex() + step + count) % count);
}

MainWindow *MainWindow::moveTabToNewWindow(Workspace *tab)
{
    if (m_tabs->count() < 2 || m_tabs->indexOf(tab) < 0)
        return nullptr;
    takeWorkspace(tab);
    return showNewWindow(new MainWindow(m_core, tab));
}

void MainWindow::moveTab(Workspace *tab, MainWindow *target, int index)
{
    if (!target || target == this || m_tabs->indexOf(tab) < 0)
        return;
    takeWorkspace(tab);
    target->insertWorkspace(tab, index);
    target->m_tabs->setCurrentWidget(tab);
    target->raise();
    target->activateWindow();
    if (m_tabs->count() == 0)
        close();
}

void MainWindow::dropTab(Workspace *tab, const QPoint &globalPos)
{
    QWidget *under = QApplication::topLevelAt(globalPos);
    if (!under) {
        // Outside the app's windows: the new window's tab bar is there.
        if (MainWindow *window = moveTabToNewWindow(tab))
            window->move(globalPos - QPoint(window->width() / 4, 10));
        return;
    }
    auto *target = qobject_cast<MainWindow *>(under);
    if (!target || target == this)
        return;
    QTabBar *bar = target->m_tabs->tabBar();
    const QPoint at = bar->mapFromGlobal(globalPos);
    int index = bar->isVisible() && bar->rect().contains(at) ? bar->tabAt(at) : -1;
    if (index >= 0 && at.x() > bar->tabRect(index).center().x())
        ++index;
    moveTab(tab, target, index);
}

bool MainWindow::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_tabs->tabBar() && !m_endingBarDrag) {
        switch (event->type()) {
        case QEvent::MouseButtonPress:
        case QEvent::MouseMove:
        case QEvent::MouseButtonRelease:
            if (dragTab(static_cast<QMouseEvent *>(event)))
                return true;
            break;
        case QEvent::ShortcutOverride:
            // No shortcuts while a tab is dragged out: their dialogs would
            // keep the mouse release from the tab bar.
            if (m_dragOut) {
                event->accept();
                return true;
            }
            break;
        case QEvent::KeyPress:
            // The tab bar has the keyboard while a tab is dragged out.
            if (m_dragOut) {
                if (static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape)
                    finishTabDrag({}, true);
                return true;
            }
            break;
        default:
            break;
        }
    }
    return QMainWindow::eventFilter(watched, event);
}

bool MainWindow::dragTab(QMouseEvent *event)
{
    QTabBar *bar = m_tabs->tabBar();
    const QPoint pos = event->position().toPoint();
    switch (event->type()) {
    case QEvent::MouseButtonPress:
        if (m_dragOut)
            finishTabDrag({}, true);
        m_draggedTab = event->button() == Qt::LeftButton ? workspace(bar->tabAt(pos)) : nullptr;
        return false;
    case QEvent::MouseMove:
        if (!(event->buttons() & Qt::LeftButton)) {
            // The release went elsewhere.
            if (m_dragOut)
                finishTabDrag({}, true);
            return false;
        }
        if (!m_draggedTab)
            return false;
        if (!m_dragOut) {
            // The tab leaves the bar once the mouse is a bar's height away.
            const int margin = bar->height();
            if (bar->rect().adjusted(-margin, -margin, margin, margin).contains(pos))
                return false;
            m_dragOut = true;
            // QTabBar stops moving the tab within the bar.
            QMouseEvent release(QEvent::MouseButtonRelease, event->position(),
                                event->globalPosition(), Qt::LeftButton, Qt::NoButton,
                                event->modifiers());
            m_endingBarDrag = true;
            QCoreApplication::sendEvent(bar, &release);
            m_endingBarDrag = false;
            m_dragPreview = std::make_unique<QLabel>();
            m_dragPreview->setWindowFlags(Qt::ToolTip | Qt::FramelessWindowHint);
            m_dragPreview->setAttribute(Qt::WA_TransparentForMouseEvents);
            m_dragPreview->setAttribute(Qt::WA_ShowWithoutActivating);
            m_dragPreview->setTextFormat(Qt::PlainText);
            m_dragPreview->setText(m_draggedTab->title());
            m_dragPreview->setFrameShape(QFrame::StyledPanel);
            m_dragPreview->setAutoFillBackground(true);
            m_dragPreview->setMargin(6);
            m_dragPreview->setWindowOpacity(0.9);
            m_dragPreview->adjustSize();
            m_dragPreview->show();
            // For Esc.
            bar->grabKeyboard();
        }
        m_dragPreview->move(event->globalPosition().toPoint() -
                            QPoint(m_dragPreview->width() / 2, m_dragPreview->height() / 2));
        return true;
    case QEvent::MouseButtonRelease:
        if (!m_dragOut) {
            m_draggedTab = nullptr;
            return false;
        }
        if (event->button() == Qt::LeftButton)
            finishTabDrag(event->globalPosition().toPoint(), false);
        return true;
    default:
        return false;
    }
}

void MainWindow::finishTabDrag(const QPoint &globalPos, bool cancelled)
{
    const QPointer<Workspace> tab = std::exchange(m_draggedTab, nullptr);
    m_dragOut = false;
    // Before dropping: the preview is a window under the mouse too.
    m_dragPreview.reset();
    m_tabs->tabBar()->releaseKeyboard();
    if (!cancelled && tab)
        dropTab(tab, globalPos);
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (event->spontaneous() && !confirmClose(nullptr)) {
        event->ignore();
        return;
    }
    for (int i = 0; i < m_tabs->count(); ++i) {
        Workspace *workspace = this->workspace(i);
        if (!workspace->prepareClose()) {
            // Its editor asks to save; readyToClose() closes again.
            m_closing = true;
            m_tabs->setCurrentWidget(workspace);
            event->ignore();
            return;
        }
    }
    m_closing = false;
    QMainWindow::closeEvent(event);
}

bool MainWindow::confirmClose(Workspace *tab)
{
    if (!asksBeforeClosing())
        return true;
    qsizetype copies = 0;
    for (int i = 0; i < m_tabs->count(); ++i) {
        if (!tab || workspace(i) == tab)
            copies += workspace(i)->copyJobs().size();
    }
    QString info = tab || m_tabs->count() == 1
                       ? tr("Its terminals close.")
                       : tr("Its %n tabs close, with their terminals.", nullptr, m_tabs->count());
    if (copies > 0)
        info += u' ' + tr("Copies that still run stop.");

    // While the question is open, a tab whose editor was saving can close,
    // and so can this window: the box goes with it.
    const QPointer<Workspace> asked = tab;
    const QPointer<QMessageBox> box = new QMessageBox(
        QMessageBox::Question, tab ? tr("Close Tab") : tr("Close Window"),
        tab ? tr("Close the tab “%1”?").arg(tab->title()) : tr("Close this window?"),
        QMessageBox::NoButton, this);
    // Folder names are not rich text.
    box->setTextFormat(Qt::PlainText);
    box->setInformativeText(info);
    box->setOptions(QMessageBox::Option::DontUseNativeDialog);
    QPushButton *yes =
        box->addButton(tab ? tr("Close Tab") : tr("Close Window"), QMessageBox::AcceptRole);
    box->addButton(QMessageBox::Cancel);
    box->setDefaultButton(yes);
    box->setEscapeButton(QMessageBox::Cancel);
    auto *dontAsk = new QCheckBox(tr("Don't ask again"), box);
    box->setCheckBox(dontAsk);
    box->exec();
    if (!box)
        return false;
    const bool accepted = box->clickedButton() == yes && (!tab || asked);
    if (accepted && dontAsk->isChecked())
        setAsksBeforeClosing(false);
    delete box;
    return accepted;
}

bool MainWindow::asksBeforeClosing()
{
    return QSettings().value(askBeforeClosingKey(), true).toBool();
}

void MainWindow::setAsksBeforeClosing(bool ask)
{
    QSettings().setValue(askBeforeClosingKey(), ask);
}

void MainWindow::updateTab(Workspace *workspace)
{
    const int index = m_tabs->indexOf(workspace);
    if (index < 0)
        return;
    QTabBar *bar = m_tabs->tabBar();
    const QFontMetrics metrics(bar->font());
    // Cut in the middle: user@host at the start, the folder at the end.
    QString title =
        metrics.elidedText(workspace->title(), Qt::ElideMiddle, metrics.averageCharWidth() * 30);
    // A tab's text uses & for keyboard shortcuts.
    m_tabs->setTabText(index, title.replace(u'&', QStringLiteral("&&")));
    m_tabs->setTabToolTip(index, workspace->description());
    // Root in red, as in the status bar; lighter on a dark theme.
    QColor color;
    if (workspace->runsAsRoot())
        color = palette().color(QPalette::Window).lightness() < 128 ? QColor(0xef, 0x53, 0x50)
                                                                    : QColor(0xc6, 0x28, 0x28);
    bar->setTabTextColor(index, color);
}

void MainWindow::changeEvent(QEvent *event)
{
    QMainWindow::changeEvent(event);
    // A light or dark theme: the red of root tabs.
    if (event->type() == QEvent::PaletteChange) {
        for (int i = 0; i < m_tabs->count(); ++i)
            updateTab(workspace(i));
    }
}

void MainWindow::onCurrentChanged()
{
    updateActions();
    if (Workspace *workspace = currentWorkspace())
        workspace->restoreFocus();
}

void MainWindow::updateActions()
{
    const Workspace *workspace = currentWorkspace();
    const bool editing = workspace && workspace->editorView();
    for (QAction *action : std::as_const(m_panelActions))
        action->setEnabled(!editing);
    for (QAction *action : std::as_const(m_tabActions))
        action->setEnabled(m_tabs->count() > 1);
}

} // namespace dirhatch
