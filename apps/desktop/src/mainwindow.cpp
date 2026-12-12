// SPDX-License-Identifier: MPL-2.0

#include "mainwindow.h"

#include "coreclient.h"
#include "directorymodel.h"
#include "filepanel.h"

#include <QLabel>
#include <QPushButton>
#include <QSplitter>
#include <QStatusBar>
#include <QTableView>

namespace dirhatch {

MainWindow::MainWindow(CoreClient *core, QWidget *parent)
    : QMainWindow(parent)
    , m_core(core)
    , m_left(new FilePanel(core, this))
    , m_right(new FilePanel(core, this))
    , m_coreStatus(new QLabel(this))
    , m_restartCore(new QPushButton(tr("Restart core"), this))
{
    setWindowTitle(tr("DirHatch"));

    auto *splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setChildrenCollapsible(false);
    splitter->addWidget(m_left);
    splitter->addWidget(m_right);
    setCentralWidget(splitter);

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
        }
    });
    updateCoreStatus();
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
