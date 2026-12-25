// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Android shell's root properties, written and read on the Qt thread (WI-A.452b; issue #1255). Qt 6.8's
// QtQuickView.setProperty()/getProperty() run QMetaProperty::write/read on the calling thread, the Android UI thread,
// so the QML handlers and bindings of the root ran JavaScript there while the Qt thread used the same engine, and
// a handler such as `onOpenedDocumentChanged` opened a file from the wrong thread (SIGSEGV in QV4 on a Pixel Fold).
// MainActivity goes through ShellBridge.kt instead, whose natives (shell_bridge_android.cpp) call post() and read().
// Portable, so that the offscreen tests run it.

#ifndef OVT_APP_PLATFORM_SHELL_BRIDGE_H
#define OVT_APP_PLATFORM_SHELL_BRIDGE_H

#include <QByteArray>
#include <QVariant>

#include <functional>

class QObject;

namespace ovt::app::shell_bridge {

// Qt thread: the root that receives the writes, or nullptr. AndroidShell.qml attaches itself on completion
// (Platform.attachShell). A destroyed root detaches itself (QPointer), and its pending writes are dropped.
void attach(QObject* object);

// Any thread: queues `root.<name> = value` on the Qt thread, after every write posted before it. Dropped when no
// root is attached by then, or the root has no such property (with a warning).
void post(const QByteArray& name, const QVariant& value);

// Any thread: reads `root.<name>` on the Qt thread and calls `done` there with the value (invalid when there is no
// root or no such property). Never blocks the caller.
void read(const QByteArray& name, std::function<void(const QVariant&)> done);

// True on the thread of the QGuiApplication (Platform.isGuiThread() for QML).
// Any thread: runs `call` on the Qt thread, in order with the writes and reads above. Dropped when no
// QCoreApplication exists.
void runOnQtThread(std::function<void()> call);

bool onGuiThread();

}  // namespace ovt::app::shell_bridge

#endif  // OVT_APP_PLATFORM_SHELL_BRIDGE_H
