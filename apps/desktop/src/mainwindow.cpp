// SPDX-License-Identifier: MPL-2.0

#include "mainwindow.h"

#include "coreclient.h"
#include "directorymodel.h"
#include "filepanel.h"
#include "terminalsession.h"
#include "terminalwidget.h"

#include <QApplication>
#include <QDir>
#include <QLabel>
#include <QPushButton>
#include <QShortcut>
#include <QSplitter>
#include <QStatusBar>
#include <QTableView>
#include <QTimer>

namespace dirhatch {

MainWindow::MainWindow(CoreClient *core, QWidget *parent)
    : QMainWindow(parent)
    , m_core(core)
    , m_left(new FilePanel(core, this))
    , m_right(new FilePanel(core, this))
    , m_terminal(new TerminalWidget(this))
    , m_terminalSession(new TerminalSession(core, m_terminal, this))
    , m_lastPanel(m_left)
    , m_coreStatus(new QLabel(this))
    , m_restartCore(new QPushButton(tr("Restart core"), this))
    , m_syncStatus(new QLabel(this))
    , m_enableSync(new QPushButton(tr("Turn on panel sync in this shell"), this))
    , m_syncWaitTimer(new QTimer(this))
{
    setWindowTitle(tr("DirHatch"));

    auto *panels = new QSplitter(Qt::Horizontal, this);
    panels->setChildrenCollapsible(false);
    panels->addWidget(m_left);
    panels->addWidget(m_right);
    auto *main = new QSplitter(Qt::Vertical, this);
    main->setChildrenCollapsible(false);
    main->addWidget(panels);
    main->addWidget(m_terminal);
    main->setStretchFactor(0, 3);
    main->setStretchFactor(1, 2);
    setCentralWidget(main);

    // Ctrl+` moves between the terminal and the last used panel. On macOS
    // this is the Control key, not Cmd.
#ifdef Q_OS_MACOS
    const QKeySequence toggleKey(Qt::META | Qt::Key_QuoteLeft);
#else
    const QKeySequence toggleKey(Qt::CTRL | Qt::Key_QuoteLeft);
#endif
    auto *toggle = new QShortcut(toggleKey, this);
    connect(toggle, &QShortcut::activated, this, &MainWindow::toggleTerminalFocus);
    connect(m_terminal, &TerminalWidget::focusToggleRequested, this,
            &MainWindow::toggleTerminalFocus);
    // The active panel is the one used last. When it changes (Tab or a
    // click), the terminal follows it.
    connect(qApp, &QApplication::focusChanged, this, [this](QWidget *, QWidget *now) {
        FilePanel *panel = now == m_left->view()    ? m_left
                           : now == m_right->view() ? m_right
                                                    : nullptr;
        if (!panel || panel == m_lastPanel)
            return;
        m_lastPanel = panel;
        m_terminalSession->followPanel(panel->model()->path());
    });

    connect(m_left, &FilePanel::switchPanelRequested, m_right->view(),
            qOverload<>(&QWidget::setFocus));
    connect(m_right, &FilePanel::switchPanelRequested, m_left->view(),
            qOverload<>(&QWidget::setFocus));
    m_left->view()->setFocus();

    // Keep keyboard focus in the panels.
    m_restartCore->setFocusPolicy(Qt::NoFocus);

    statusBar()->addWidget(m_coreStatus, 1);
    statusBar()->addPermanentWidget(m_syncStatus);
    statusBar()->addPermanentWidget(m_enableSync);
    statusBar()->addPermanentWidget(m_restartCore);

    // Panel sync: the active panel follows `cd` in the terminal, and the
    // terminal follows the active panel while it waits at an empty prompt.
    m_enableSync->setFocusPolicy(Qt::NoFocus);
    m_enableSync->setToolTip(
        tr("Use this after starting another shell in the terminal, for example with sudo -s. "
           "It types a command that loads the DirHatch hooks into that shell."));
    connect(m_enableSync, &QPushButton::clicked, this, [this] {
        m_terminalSession->enableSyncInShell();
        m_terminal->setFocus();
    });
    // Commands usually finish quickly: only say sync is waiting after a moment.
    m_syncWaitTimer->setSingleShot(true);
    m_syncWaitTimer->setInterval(1500);
    connect(m_syncWaitTimer, &QTimer::timeout, this, &MainWindow::updateSyncStatus);
    connect(m_terminalSession, &TerminalSession::syncStateChanged, this, [this] {
        if (m_terminalSession->syncState() == TerminalSession::SyncState::Waiting)
            m_syncWaitTimer->start();
        else
            m_syncWaitTimer->stop();
        updateSyncStatus();
    });
    connect(m_terminalSession, &TerminalSession::directoryChanged, this,
            &MainWindow::followTerminal);
    for (FilePanel *panel : {m_left, m_right}) {
        connect(panel->model(), &DirectoryModel::folderOpened, this,
                [this, panel] { onPanelFolderOpened(panel); });
    }
    updateSyncStatus();

    connect(m_restartCore, &QPushButton::clicked, m_core, &CoreClient::restart);
    connect(m_core, &CoreClient::stateChanged, this, &MainWindow::updateCoreStatus);
    // Load both panels when the core starts, and again after a restart: what
    // was on screen may be out of date.
    connect(m_core, &CoreClient::stateChanged, this, [this](CoreClient::State state) {
        if (state == CoreClient::State::Ready) {
            m_left->model()->reload();
            m_right->model()->reload();
            m_terminalSession->start(m_left->model()->path());
        }
    });
    updateCoreStatus();
}

void MainWindow::toggleTerminalFocus()
{
    if (m_terminal->hasFocus())
        m_lastPanel->view()->setFocus(Qt::ShortcutFocusReason);
    else
        m_terminal->setFocus(Qt::ShortcutFocusReason);
}

void MainWindow::followTerminal(const QString &path)
{
    if (QDir::cleanPath(m_lastPanel->model()->path()) == QDir::cleanPath(path))
        return;
    m_followingTerminalTo = path;
    m_lastPanel->model()->open(path);
}

void MainWindow::onPanelFolderOpened(FilePanel *panel)
{
    const QString path = panel->model()->path();
    if (!m_followingTerminalTo.isEmpty()) {
        const bool fromTerminal = QDir::cleanPath(path) == QDir::cleanPath(m_followingTerminalTo);
        m_followingTerminalTo.clear();
        if (fromTerminal)
            return;
    }
    if (panel == m_lastPanel)
        m_terminalSession->followPanel(path);
}

void MainWindow::updateSyncStatus()
{
    bool canEnable = false;
    switch (m_terminalSession->syncState()) {
    case TerminalSession::SyncState::Off:
        m_syncStatus->setText(m_terminalSession->isRunning()
                                  ? tr("Panel sync: not available for this shell")
                                  : QString());
        break;
    case TerminalSession::SyncState::Ready:
        m_syncStatus->setText(tr("Panel sync: on"));
        break;
    case TerminalSession::SyncState::Waiting:
        if (m_syncWaitTimer->isActive()) {
            m_syncStatus->setText(tr("Panel sync: on"));
        } else {
            m_syncStatus->setText(tr("Panel sync: waiting for the shell prompt"));
            canEnable = !m_terminalSession->integrationScript().isEmpty();
        }
        break;
    }
    m_syncStatus->setVisible(!m_syncStatus->text().isEmpty());
    m_enableSync->setVisible(canEnable);
}

void MainWindow::updateCoreStatus()
{
    bool canRestart = false;
    switch (m_core->state()) {
    case CoreClient::State::Stopped:
        m_coreStatus->setText(tr("Core stopped"));
        break;
    case CoreClient::State::Starting:
        m_coreStatus->setText(tr("Starting core…"));
        break;
    case CoreClient::State::Ready:
        m_coreStatus->setText(tr("Core %1 ready").arg(m_core->coreVersion()));
        break;
    case CoreClient::State::Unresponsive:
        m_coreStatus->setText(tr("The core does not respond."));
        canRestart = true;
        break;
    case CoreClient::State::Failed:
        m_coreStatus->setText(m_core->errorString());
        canRestart = true;
        break;
    }
    m_restartCore->setVisible(canRestart);
}

} // namespace dirhatch
