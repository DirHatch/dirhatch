// SPDX-License-Identifier: MPL-2.0

#include "mainwindow.h"

#include "connectionmanager.h"
#include "coreclient.h"
#include "directorymodel.h"
#include "filepanel.h"
#include "terminalsession.h"
#include "terminalwidget.h"

#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenuBar>
#include <QPushButton>
#include <QShortcut>
#include <QSplitter>
#include <QStackedWidget>
#include <QStatusBar>
#include <QTableView>
#include <QTimer>

namespace dirhatch {

MainWindow::MainWindow(CoreClient *core, QWidget *parent)
    : QMainWindow(parent)
    , m_core(core)
    , m_connections(new ConnectionManager(core, this))
    , m_promptHandler(std::make_unique<DialogPromptHandler>(this))
    , m_left(new FilePanel(core, m_connections, this))
    , m_right(new FilePanel(core, m_connections, this))
    , m_terminals(new QStackedWidget(this))
    , m_lastPanel(m_left)
    , m_coreStatus(new QLabel(this))
    , m_restartCore(new QPushButton(tr("Restart core"), this))
    , m_syncStatus(new QLabel(this))
    , m_enableSync(new QPushButton(tr("Turn on panel sync in this shell"), this))
    , m_syncWaitTimer(new QTimer(this))
{
    setWindowTitle(tr("DirHatch"));
    m_connections->setPromptHandler(m_promptHandler.get());
    createMenus();

    auto *panels = new QSplitter(Qt::Horizontal, this);
    panels->setChildrenCollapsible(false);
    panels->addWidget(m_left);
    panels->addWidget(m_right);
    auto *main = new QSplitter(Qt::Vertical, this);
    main->setChildrenCollapsible(false);
    main->addWidget(panels);
    main->addWidget(m_terminals);
    m_terminalSession = sessionFor({});
    m_terminals->setCurrentWidget(m_terminalSession->widget());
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
    // The active panel is the one used last. When it changes (Tab or a
    // click), the terminal follows it: it shows the shell for the panel's
    // location and changes to the panel's folder.
    connect(qApp, &QApplication::focusChanged, this, [this](QWidget *, QWidget *now) {
        FilePanel *panel = now == m_left->view()    ? m_left
                           : now == m_right->view() ? m_right
                                                    : nullptr;
        if (!panel || panel == m_lastPanel)
            return;
        m_lastPanel = panel;
        showTerminalFor(panel);
        if (m_terminalSession->destination() == panel->model()->destination())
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
        terminal()->setFocus();
    });
    // Commands usually finish quickly: only say sync is waiting after a moment.
    m_syncWaitTimer->setSingleShot(true);
    m_syncWaitTimer->setInterval(1500);
    connect(m_syncWaitTimer, &QTimer::timeout, this, &MainWindow::updateSyncStatus);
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
            // The old shells are gone: start them again when shown.
            m_startedSessions.clear();
            showTerminalFor(m_lastPanel);
        }
    });
    updateCoreStatus();
}

TerminalWidget *MainWindow::terminal() const
{
    return m_terminalSession->widget();
}

TerminalSession *MainWindow::sessionFor(const QString &destination)
{
    if (TerminalSession *session = m_sessions.value(destination))
        return session;
    auto *widget = new TerminalWidget(m_terminals);
    m_terminals->addWidget(widget);
    auto *session = new TerminalSession(m_core, widget, m_connections, destination, this);
    m_sessions.insert(destination, session);

    connect(widget, &TerminalWidget::focusToggleRequested, this, &MainWindow::toggleTerminalFocus);
    connect(session, &TerminalSession::directoryChanged, this,
            [this, session](const QString &path) { followTerminal(session, path); });
    connect(session, &TerminalSession::syncStateChanged, this, [this, session] {
        if (session != m_terminalSession)
            return;
        if (session->syncState() == TerminalSession::SyncState::Waiting)
            m_syncWaitTimer->start();
        else
            m_syncWaitTimer->stop();
        updateSyncStatus();
    });
    return session;
}

void MainWindow::showTerminalFor(FilePanel *panel)
{
    TerminalSession *session = sessionFor(panel->model()->destination());
    if (session != m_terminalSession) {
        const bool hadFocus = terminal()->hasFocus();
        m_terminalSession = session;
        m_terminals->setCurrentWidget(session->widget());
        if (hadFocus)
            session->widget()->setFocus();
        m_syncWaitTimer->stop();
        updateSyncStatus();
    }
    // Start each shell the first time it is shown; a shell the user exited
    // is started again with Enter.
    if (m_core->state() == CoreClient::State::Ready && !session->isRunning() &&
        !m_startedSessions.contains(session)) {
        m_startedSessions.insert(session);
        session->start(panel->model()->path());
    }
}

void MainWindow::toggleTerminalFocus()
{
    if (terminal()->hasFocus())
        m_lastPanel->view()->setFocus(Qt::ShortcutFocusReason);
    else
        terminal()->setFocus(Qt::ShortcutFocusReason);
}

MainWindow::~MainWindow() = default;

void MainWindow::createMenus()
{
    QMenu *panel = menuBar()->addMenu(tr("&Panel"));
    QAction *connect = panel->addAction(tr("&Connect to Server…"));
    connect->setShortcut(Qt::CTRL | Qt::Key_K);
    QObject::connect(connect, &QAction::triggered, this, &MainWindow::showConnectDialog);
    QAction *editPath = panel->addAction(tr("&Edit Path"));
    editPath->setShortcut(Qt::CTRL | Qt::Key_L);
    QObject::connect(editPath, &QAction::triggered, this, [this] { m_lastPanel->editPath(); });
    QAction *local = panel->addAction(tr("Go to &Local Disk"));
    local->setShortcut(Qt::CTRL | Qt::SHIFT | Qt::Key_K);
    QObject::connect(local, &QAction::triggered, this, [this] {
        m_lastPanel->goToLocalDisk();
        m_lastPanel->view()->setFocus();
    });
}

void MainWindow::showConnectDialog()
{
    FilePanel *panel = m_lastPanel;
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Connect to Server"));
    auto *server = new QComboBox(&dialog);
    server->setEditable(true);
    server->setMinimumContentsLength(30);
    server->lineEdit()->setPlaceholderText(tr("host, user@host, or user@host:port"));
    m_connections->listHosts(&dialog, [server](const QStringList &hosts) {
        const QString typed = server->currentText();
        server->addItems(hosts);
        server->setEditText(typed);
    });
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("Connect"));
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("Server:"), server);
    form->addRow(new QLabel(tr("Hosts from ~/.ssh/config are listed. The panel opens the "
                               "server's home folder."),
                            &dialog));
    form->addRow(buttons);
    if (dialog.exec() != QDialog::Accepted || server->currentText().trimmed().isEmpty())
        return;
    panel->model()->openAt(server->currentText().trimmed(), {});
    panel->view()->setFocus();
}

void MainWindow::followTerminal(TerminalSession *session, const QString &path)
{
    // Only the terminal shown moves the active panel, and only if both are
    // in the same place.
    if (session != m_terminalSession ||
        m_lastPanel->model()->destination() != session->destination())
        return;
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
    if (panel != m_lastPanel)
        return;
    showTerminalFor(panel);
    if (m_terminalSession->destination() == panel->model()->destination())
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
