// SPDX-License-Identifier: MPL-2.0

#include "mainwindow.h"

#include "connectionmanager.h"
#include "filepanel.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QFontMetrics>
#include <QMenuBar>
#include <QMessageBox>
#include <QPointer>
#include <QProxyStyle>
#include <QPushButton>
#include <QSettings>
#include <QStatusBar>
#include <QStyleFactory>
#include <QStyleOption>
#include <QTabBar>
#include <QTabWidget>
#include <QTableView>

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
    setCentralWidget(m_tabs);
    createMenus();

    connect(m_tabs, &QTabWidget::tabCloseRequested, this, &MainWindow::closeTab);
    connect(m_tabs, &QTabWidget::currentChanged, this, &MainWindow::onCurrentChanged);
    for (const Workspace::Locations &start : tabs)
        addWorkspace(start, -1);
    if (tabs.isEmpty())
        addWorkspace({}, -1);
    m_tabs->setCurrentIndex(qBound(0, current, m_tabs->count() - 1));
    onCurrentChanged();
}

MainWindow::~MainWindow()
{
    // The tabs are deleted after this part of the window: no more signals.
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
}

Workspace *MainWindow::addWorkspace(const Workspace::Locations &start, int index)
{
    auto *workspace = new Workspace(m_core, start);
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
    return workspace;
}

void MainWindow::removeWorkspace(Workspace *workspace)
{
    if (m_tabs->count() == 1) {
        close();
        return;
    }
    workspace->disconnect(this);
    m_tabs->removeTab(m_tabs->indexOf(workspace));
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
    auto *window = new MainWindow(m_core, tabs, current);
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
    const QFontMetrics metrics(m_tabs->tabBar()->font());
    QString title =
        metrics.elidedText(workspace->title(), Qt::ElideRight, metrics.averageCharWidth() * 30);
    // A tab's text uses & for keyboard shortcuts.
    m_tabs->setTabText(index, title.replace(u'&', QStringLiteral("&&")));
    m_tabs->setTabToolTip(index, workspace->description());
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
}

} // namespace dirhatch
