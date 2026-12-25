// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "platform/key_input.h"

#include <qpa/qwindowsysteminterface.h>
#include <QChar>
#include <QEvent>
#include <QGuiApplication>
#include <QLoggingCategory>
#include <QString>
#include <QtGlobal>

#if defined(__ANDROID__)
#include <jni.h>
#include <QJniEnvironment>

#include <array>

#include "platform/qt_android_pin.h"

#if !OVT_QT_ANDROID_VERIFIED
#error \
    "Qt is no longer 6.8.x: re-verify #1366 before moving Qt. Check that QtInputDelegate.keyDown/keyUp still take (keyCode, unicode, metaState, autoRepeat) and that Qt still forwards no keys for an embedded QtQuickView (if it does, OvtQtKeys.java would deliver every key twice: drop it), and that the Android plugin still lacks possibleKeys (symbolKey); then widen OVT_QT_ANDROID_VERIFIED in platform/qt_android_pin.h and the note in third_party/VERSIONS.md"
#endif
#endif

namespace ovt::app {

namespace {
#if defined(NDEBUG)
Q_LOGGING_CATEGORY(lcSymbols, "ovt.keys.symbols", QtWarningMsg)
#else
Q_LOGGING_CATEGORY(lcSymbols, "ovt.keys.symbols", QtInfoMsg)
#endif
}  // namespace

void deliverSymbolKey(bool press, char16_t symbol, Qt::KeyboardModifiers modifiers, bool auto_repeat) {
  const QChar character(symbol);
  const auto key = static_cast<int>(character.toUpper().unicode());
  const Qt::KeyboardModifiers mods = modifiers & ~Qt::ShiftModifier;
  // Never the character itself, not even in a debug build: that would log typed text (Reviewer D).
  qCInfo(lcSymbols, "OVT: shifted symbol %s", press ? "down" : "up");
#if defined(Q_OS_MACOS)
  // Off macOS Qt matches shortcuts while it processes the key event; on macOS it leaves that to the platform plugin,
  // which asks first (QCocoa calls handleShortcutEvent before the key event), so do the same. Production delivers
  // symbols only on Android; this keeps the function, and its test, the same on the macOS runner.
  if (press && QWindowSystemInterface::handleShortcutEvent(QGuiApplication::focusWindow(), 0, key, mods, 0, 0, 0,
                                                           QString(character), auto_repeat)) {
    return;
  }
#endif
  QWindowSystemInterface::handleKeyEvent(nullptr, press ? QEvent::KeyPress : QEvent::KeyRelease, key, mods,
                                         QString(character), auto_repeat);
}

#if defined(__ANDROID__)

namespace {

// android.view.KeyEvent meta-state bits (META_CTRL_ON, META_ALT_ON, META_META_ON), as Qt's mapAndroidModifiers reads
// them; Shift is dropped anyway.
constexpr int kMetaAltOn = 0x02;
constexpr int kMetaCtrlOn = 0x1000;
constexpr int kMetaMetaOn = 0x10000;

void nativeSymbolKey(JNIEnv* /*env*/, jclass /*clazz*/, jboolean press, jint symbol, jint meta, jboolean auto_repeat) {
  Qt::KeyboardModifiers modifiers = Qt::NoModifier;
  if ((meta & kMetaAltOn) != 0) {
    modifiers |= Qt::AltModifier;
  }
  if ((meta & kMetaCtrlOn) != 0) {
    modifiers |= Qt::ControlModifier;
  }
  if ((meta & kMetaMetaOn) != 0) {
    modifiers |= Qt::MetaModifier;
  }
  deliverSymbolKey(press == JNI_TRUE, static_cast<char16_t>(symbol), modifiers, auto_repeat == JNI_TRUE);
}

}  // namespace

bool registerKeyNatives() {
  const std::array<JNINativeMethod, 1> methods{{
      {"symbolKey", "(ZIIZ)V",
       reinterpret_cast<void*>(&nativeSymbolKey)},  // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
  }};
  QJniEnvironment env;
  const bool ok =
      env.registerNativeMethods("org/qtproject/qt/android/OvtQtKeys", methods.data(), static_cast<int>(methods.size()));
  if (!ok) {
    workaroundNotInstalled(
        "OVT: OvtQtKeys natives not registered; shifted symbols such as ? reach Qt as Shift+key (#1366)");
  }
  return ok;
}

#endif  // defined(__ANDROID__)

}  // namespace ovt::app
