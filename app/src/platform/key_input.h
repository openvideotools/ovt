// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef OVT_APP_PLATFORM_KEY_INPUT_H
#define OVT_APP_PLATFORM_KEY_INPUT_H

#include <qnamespace.h>
#include <QtGlobal>

namespace ovt::app {

// Delivers a typed symbol (a character the keyboard makes with Shift, such as "?" from Shift+/) to Qt's focus window
// as the key of that character, without Shift, queued as a platform plugin would. Qt's Android plugin reports
// Shift+/ as Shift+Key_Slash and offers no other key combinations for shortcut matching (it has no possibleKeys()), so
// the Keymap's "?" (help.keyboardMap) never matched; desktop platforms also offer Key_Question (#1366). Shift
// is dropped from `modifiers`.
void deliverSymbolKey(bool press, char16_t symbol, Qt::KeyboardModifiers modifiers, bool auto_repeat);

#if defined(__ANDROID__)
// Registers OvtQtKeys.symbolKey (android/.../org/qtproject/qt/android/OvtQtKeys.java). Call from main().
bool registerKeyNatives();
#endif

}  // namespace ovt::app

#endif  // OVT_APP_PLATFORM_KEY_INPUT_H
