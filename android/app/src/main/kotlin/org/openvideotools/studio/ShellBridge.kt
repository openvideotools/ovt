// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

/**
 * Reads and writes properties of the QML root on the Qt thread. Use it in place of QtQuickView.getProperty and
 * setProperty.
 *
 * Qt 6.8's QtQuickView accesses the root object directly on the calling thread, which is the Android UI thread. The
 * Qt thread is evaluating the same QML at the same time, so those calls race it. One such race crashed the emulator
 * smoke test with a SIGSEGV under getProperty("productName"). The natives live in the Qt app library,
 * `app/src/platform/shell_bridge_android.cpp`. main() registers them before the QML root loads, so they can be called
 * once the root is READY.
 *
 * Writes are queued to the Qt thread in call order, and a write made after the view has gone does nothing.
 */
object ShellBridge {
    /** Receives the result of [readString] on the Qt thread: post to the UI thread before touching views. */
    fun interface StringCallback {
        fun onString(value: String?)
    }

    @JvmStatic
    external fun setDouble(
        name: String,
        value: Double,
    )

    @JvmStatic
    external fun setInt(
        name: String,
        value: Int,
    )

    @JvmStatic
    external fun setString(
        name: String,
        value: String,
    )

    /** Reads the root property [name] as a string on the Qt thread and calls [callback] there; null when it is missing. */
    @JvmStatic
    external fun readString(
        name: String,
        callback: StringCallback,
    )

    /**
     * Test hooks only: reads the numeric root property [name] on the Qt thread and waits up to [timeoutMs] for it.
     * NaN when the property is missing or the Qt thread did not answer in time.
     */
    @JvmStatic
    external fun readNumber(
        name: String,
        timeoutMs: Int,
    ): Double
}
