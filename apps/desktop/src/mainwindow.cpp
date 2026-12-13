// SPDX-License-Identifier: MPL-2.0

#include "mainwindow.h"

#include "coreclient.h"
#include "directorymodel.h"
#include "filepanel.h"
#include "terminalsession.h"
#include "terminalwidget.h"

#include <QApplication>
#include <QLabel>
#include <QPushButton>
#include <QShortcut>
#include <QSplitter>
#include <QStatusBar>
#include <QTableView>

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
    connect(qApp, &QApplication::focusChanged, this, [this](QWidget *, QWidget *now) {
        if (now == m_left->view())
            m_lastPanel = m_left;
        else if (now == m_right->view())
            m_lastPanel = m_right;
    });

    connect(m_left, &FilePanel::switchPanelRequested, m_right->view(),
            qOverload<>(&QWidget::setFocus));
    connect(m_right, &FilePanel::switchPanelRequested, m_left->view(),
            qOverload<>(&QWidget::setFocus));
    m_left->view()->setFocus();

    // Keep keyboard focus in the panels.
    m_restartCore->setFocusPolicy(Qt::NoFocus);

    statusBar()->addWidget(m_coreStatus, 1);
    statusBar()->addPermanentWidget(m_restartCore);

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
