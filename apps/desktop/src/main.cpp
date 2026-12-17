// SPDX-License-Identifier: MPL-2.0

#include "buildinfo.h"
#include "coreclient.h"
#include "mainwindow.h"

#include <QApplication>

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("DirHatch"));
    QApplication::setOrganizationName(QStringLiteral("DirHatch"));
    QApplication::setApplicationVersion(QString::fromLatin1(dirhatch::buildinfo::Version));

    dirhatch::CoreClient core(dirhatch::CoreClient::defaultProgram());
    dirhatch::MainWindow window(&core);
    window.resize(1100, 700);
    window.show();
    core.start();

    return app.exec();
}
