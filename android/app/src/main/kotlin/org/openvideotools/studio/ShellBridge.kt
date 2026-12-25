// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import java.util.concurrent.ConcurrentHashMap

/**
 * The QML root's properties, written and read on the Qt thread (WI-A.452b; issue #1255).
 *
 * Qt 6.8's QtQuickView.setProperty() and getProperty() run QMetaProperty::write/read on the calling thread
 * (qandroidquickviewembedding.cpp), which for [MainActivity] is the Android UI thread: the root's QML handlers and
 * bindings then ran JavaScript there while the Qt thread used the same engine, and the `openedDocument` handler
 * opened a file from the wrong thread (SIGSEGV in QV4 on a Pixel Fold). Every write here is queued to the Qt thread
 * in order (app/src/platform/shell_bridge.cpp); a read never blocks: its value comes back on the Qt thread.
 *
 * One instance per Activity. After [close] (onDestroy) nothing more is posted; writes already queued for a root that
 * is destroyed by then are dropped on the native side.
 */
internal class ShellBridge {
    @Volatile private var open = true

    /** The last value a [refresh] read for each property, for test hooks that poll. */
    private val lastRead = ConcurrentHashMap<String, Any>()

    /** `root.<name> = value` on the Qt thread; [value] is a String, Int, Double, Float or Boolean. */
    fun write(
        name: String,
        value: Any,
    ) {
        if (open) ShellBridgeNative.write(name, value)
    }

    /** Reads `root.<name>` on the Qt thread and hands the value (null when there is none) to [onValue] there. */
    fun read(
        name: String,
        onValue: (Any?) -> Unit,
    ) {
        if (open) ShellBridgeNative.read(name, ShellValueReader { onValue(it) })
    }

    /** Test hooks: the value of the last read of [name] (null before one completed), and a new read started. */
    fun refresh(name: String): Any? {
        read(name) { value -> if (value == null) lastRead.remove(name) else lastRead[name] = value }
        return lastRead[name]
    }

    fun close() {
        open = false
    }
}

/** Called on the Qt thread with a property value (shell_bridge_android.cpp). */
fun interface ShellValueReader {
    fun onValue(value: Any?)
}

/** Registered from libovt_studio's main() (shell_bridge_android.cpp), before the QtQuickView loads its root. */
object ShellBridgeNative {
    @JvmStatic
    external fun write(
        name: String,
        value: Any,
    )

    @JvmStatic
    external fun read(
        name: String,
        reader: ShellValueReader,
    )

    /**
     * Hides the Qt window [windowRef] (a QWindow pointer, OvtQtResume.windowReferenceOf) on the Qt thread and waits
     * up to [timeoutMs] for it; true when it was hidden in time (issue #1650).
     */
    @JvmStatic
    external fun hideWindow(
        windowRef: Long,
        timeoutMs: Int,
    ): Boolean
}
