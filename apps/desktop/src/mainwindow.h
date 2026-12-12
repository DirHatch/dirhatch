// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <QMainWindow>

class QLabel;
class QPushButton;

namespace dirhatch {

class CoreClient;
class FilePanel;
class TerminalSession;
class TerminalWidget;

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(CoreClient *core, QWidget *parent = nullptr);

    FilePanel *leftPanel() const { return m_left; }
    FilePanel *rightPanel() const { return m_right; }
    TerminalWidget *terminal() const { return m_terminal; }

private:
    void updateCoreStatus();
    void toggleTerminalFocus();

    CoreClient *m_core;
    FilePanel *m_left;
    FilePanel *m_right;
    TerminalWidget *m_terminal;
    TerminalSession *m_terminalSession;
    FilePanel *m_lastPanel;
    QLabel *m_coreStatus;
    QPushButton *m_restartCore;
};

} // namespace dirhatch
