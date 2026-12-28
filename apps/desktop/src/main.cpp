// SPDX-License-Identifier: MPL-2.0

#include "buildinfo.h"
#include "coreclient.h"
#include "mainwindow.h"
#include "updatechecker.h"

#include <QApplication>
#include <QIcon>

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("DirHatch"));
    QApplication::setOrganizationName(QStringLiteral("DirHatch"));
    QApplication::setApplicationVersion(QString::fromLatin1(dirhatch::buildinfo::Version));

#if !defined(Q_OS_MACOS) && !defined(Q_OS_WIN)
    // macOS and Windows use the icon built into the bundle / .exe.
    QIcon icon;
    for (int size : {16, 22, 24, 32, 48, 64, 128, 256, 512})
        icon.addFile(QStringLiteral(":/icons/hicolor/%1x%1/apps/dirhatch.png").arg(size),
                     QSize(size, size));
    QApplication::setWindowIcon(icon);
#endif

    dirhatch::CoreClient core(dirhatch::CoreClient::defaultProgram());
    // Windows delete themselves when closed; the File menu opens more.
    auto *window = new dirhatch::MainWindow(&core);
    window->setAttribute(Qt::WA_DeleteOnClose);
    window->resize(1100, 700);
    window->show();
    core.start();

    dirhatch::UpdateChecker *updates = dirhatch::UpdateChecker::instance();
    updates->setCore(&core);
    QObject::connect(updates, &dirhatch::UpdateChecker::found, &app,
                     &dirhatch::MainWindow::announceUpdate);
    updates->start();

    const int code = app.exec();
    // Windows closed when the app quits are not deleted yet: the event loop
    // has ended. Delete them while the core still runs.
    QList<dirhatch::MainWindow *> windows;
    for (QWidget *widget : QApplication::topLevelWidgets()) {
        if (auto *open = qobject_cast<dirhatch::MainWindow *>(widget))
            windows.append(open);
    }
    qDeleteAll(windows);
    return code;
}
