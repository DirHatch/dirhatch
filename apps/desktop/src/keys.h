// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <QKeyEvent>
#include <QKeySequence>

namespace dirhatch {

// Terminal-style shortcuts (Ctrl+O, Ctrl+S, Ctrl+`) use the Control key on
// every system. On macOS Qt reports Cmd as Control and Control as Meta.
#ifdef Q_OS_MACOS
constexpr Qt::KeyboardModifier PhysicalControl = Qt::MetaModifier;
constexpr Qt::KeyboardModifier Command = Qt::ControlModifier;
#else
constexpr Qt::KeyboardModifier PhysicalControl = Qt::ControlModifier;
#endif

// True for Control plus key, without Shift, Alt, or Cmd.
inline bool isControlKey(const QKeyEvent *event, int key)
{
    const auto mods = event->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier |
                                            Qt::AltModifier | Qt::MetaModifier);
    return event->key() == key && mods == PhysicalControl;
}

inline QKeySequence controlKey(Qt::Key key)
{
    return QKeySequence(PhysicalControl | key);
}

} // namespace dirhatch
