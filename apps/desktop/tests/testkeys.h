// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <QTest>
#include <QWidget>

// Presses a key in widget. The window's menu shortcuts work only while it
// is active, and a dialog that just closed may still be giving the
// activation back: this waits for it.
inline void press(QWidget *widget, Qt::Key key, Qt::KeyboardModifiers modifiers = {},
                  int delay = -1)
{
    QWidget *window = widget->window();
    if (!window->isActiveWindow()) {
        window->raise();
        window->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(window));
    }
    QTest::keyClick(widget, key, modifiers, delay);
}
