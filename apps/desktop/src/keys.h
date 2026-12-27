// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <QKeyEvent>
#include <QKeySequence>

namespace dirhatch {

// Terminal-style shortcuts (Ctrl+O, Ctrl+S, Ctrl+`) use the Control key on
// every system. On macOS Qt reports Cmd as Control and Control as Meta.
#ifdef Q_OS_MACOS
constexpr bool IsMac = true;
constexpr Qt::KeyboardModifier PhysicalControl = Qt::MetaModifier;
constexpr Qt::KeyboardModifier Command = Qt::ControlModifier;
#else
constexpr bool IsMac = false;
constexpr Qt::KeyboardModifier PhysicalControl = Qt::ControlModifier;
#endif

// True for Control plus key, without Shift, Alt, or Cmd.
inline bool isControlKey(const QKeyEvent *event, int key)
{
    const auto mods = event->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier |
                                            Qt::AltModifier | Qt::MetaModifier);
    return event->key() == key && mods == PhysicalControl;
}

// True for Alt (Option on macOS) plus a letter key, without Shift, Control,
// or Cmd. On macOS Option+O types "ø", and other keyboard layouts (for
// example Ukrainian) give other letters, so the physical key counts too.
inline bool isAltLetter(const QKeyEvent *event, Qt::Key key)
{
    const auto mods = event->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier |
                                            Qt::AltModifier | Qt::MetaModifier);
    if (mods != Qt::AltModifier || key < Qt::Key_A || key > Qt::Key_Z)
        return false;
    if (event->key() == key)
        return true;
#if defined(Q_OS_MACOS)
    // kVK_ANSI_* virtual key codes, by letter.
    static constexpr quint32 macKeys[] = {0x00, 0x0B, 0x08, 0x02, 0x0E, 0x03, 0x05, 0x04, 0x22,
                                          0x26, 0x28, 0x25, 0x2E, 0x2D, 0x1F, 0x23, 0x0C, 0x0F,
                                          0x01, 0x11, 0x20, 0x09, 0x0D, 0x07, 0x10, 0x06};
    return event->nativeVirtualKey() == macKeys[key - Qt::Key_A];
#elif defined(Q_OS_WIN)
    // Windows virtual key codes for letters are 'A'..'Z' on every layout.
    return event->nativeVirtualKey() == quint32(key);
#else
    return false;
#endif
}

inline QKeySequence controlKey(Qt::Key key)
{
    return QKeySequence(PhysicalControl | key);
}

} // namespace dirhatch
