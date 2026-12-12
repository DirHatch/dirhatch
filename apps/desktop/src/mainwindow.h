// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <QMainWindow>

class QLabel;
class QPushButton;

namespace dirhatch {

class CoreClient;

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(CoreClient *core, QWidget *parent = nullptr);

private:
    void updateCoreStatus();

    CoreClient *m_core;
    QLabel *m_coreStatus;
    QPushButton *m_restartCore;
};

} // namespace dirhatch
