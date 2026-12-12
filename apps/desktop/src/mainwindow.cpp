// SPDX-License-Identifier: MPL-2.0

#include "mainwindow.h"

#include "coreclient.h"

#include <QLabel>
#include <QPushButton>
#include <QStatusBar>

namespace dirhatch {

MainWindow::MainWindow(CoreClient *core, QWidget *parent)
    : QMainWindow(parent)
    , m_core(core)
    , m_coreStatus(new QLabel(this))
    , m_restartCore(new QPushButton(tr("Restart core"), this))
{
    setWindowTitle(tr("DirHatch"));

    auto *placeholder = new QLabel(tr("File panels will appear here."), this);
    placeholder->setAlignment(Qt::AlignCenter);
    setCentralWidget(placeholder);

    statusBar()->addWidget(m_coreStatus, 1);
    statusBar()->addPermanentWidget(m_restartCore);

    connect(m_restartCore, &QPushButton::clicked, m_core, &CoreClient::restart);
    connect(m_core, &CoreClient::stateChanged, this, &MainWindow::updateCoreStatus);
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
