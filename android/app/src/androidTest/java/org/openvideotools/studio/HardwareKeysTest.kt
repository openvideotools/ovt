// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.app.Activity
import android.app.Instrumentation
import android.content.Intent
import android.os.SystemClock
import android.view.KeyEvent
import androidx.test.core.app.ActivityScenario
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.Assert.assertEquals
import org.junit.Test
import org.junit.runner.RunWith

/**
 * Hardware-keyboard keys reach the Qt shell (#1366, WI-A.453c): Qt 6.8.3 forwards no key of a QtQuickView, so
 * MainActivity hands them over (OvtQtKeys). Keys are injected with [Instrumentation.sendKeySync], as a hardware
 * keyboard's reach the Activity, before any tap (Qt sets its focus window only from a touch). Run with
 * `./gradlew -p android :app:connectedFossDebugAndroidTest` on the API 36 emulator or a device.
 */
@RunWith(AndroidJUnit4::class)
class HardwareKeysTest {
    private val instrumentation = InstrumentationRegistry.getInstrumentation()

    @Test
    fun keymapShortcutsEscapeAndCtrlOReachQt() {
        val picker = PickerMonitor().also { instrumentation.addMonitor(it) }
        try {
            ActivityScenario.launch(MainActivity::class.java).use { scenario ->
                var activity: MainActivity? = null
                scenario.onActivity { activity = it }
                val main = activity!!
                waitUntil("Qt has started") { main.qtStarted }
                waitUntil("the shell is ready") { main.shellValue("dialogOpen") == false }

                // "?" (Shift+/) is help.keyboardMap: the Keyboard map opens.
                press(KeyEvent.KEYCODE_SLASH, KeyEvent.META_SHIFT_ON or KeyEvent.META_SHIFT_LEFT_ON)
                waitUntil("the Keyboard map is open") { main.shellValue("dialogOpen") == true }

                // Ctrl+O waits while a modal dialog is open (ShortcutLayer.blocked); the Kotlin handler did not.
                press(KeyEvent.KEYCODE_O, KeyEvent.META_CTRL_ON or KeyEvent.META_CTRL_LEFT_ON)
                SystemClock.sleep(SETTLE_MS)
                assertEquals("no picker over the Keyboard map", 0, picker.started)

                // Escape closes it.
                press(KeyEvent.KEYCODE_ESCAPE, 0)
                waitUntil("the Keyboard map is closed") { main.shellValue("dialogOpen") == false }

                // Ctrl+O is file.open: openRequested runs the document picker.
                press(KeyEvent.KEYCODE_O, KeyEvent.META_CTRL_ON or KeyEvent.META_CTRL_LEFT_ON)
                waitUntil("the document picker was started") { picker.started == 1 }
            }
        } finally {
            instrumentation.removeMonitor(picker)
        }
    }

    private fun press(
        keyCode: Int,
        meta: Int,
    ) {
        val now = SystemClock.uptimeMillis()
        instrumentation.sendKeySync(KeyEvent(now, now, KeyEvent.ACTION_DOWN, keyCode, 0, meta))
        instrumentation.sendKeySync(KeyEvent(now, SystemClock.uptimeMillis(), KeyEvent.ACTION_UP, keyCode, 0, meta))
    }

    /** Stops ACTION_OPEN_DOCUMENT and counts it (matched by action, as in SafFlowsTest). */
    private class PickerMonitor : Instrumentation.ActivityMonitor() {
        @Volatile var started = 0

        override fun onStartActivity(intent: Intent): Instrumentation.ActivityResult? {
            if (intent.action != Intent.ACTION_OPEN_DOCUMENT) return null
            started += 1
            return Instrumentation.ActivityResult(Activity.RESULT_CANCELED, null)
        }
    }

    private fun waitUntil(
        what: String,
        condition: () -> Boolean,
    ) {
        val deadline = System.nanoTime() + TIMEOUT_NS
        while (true) {
            var met = false
            instrumentation.runOnMainSync { met = condition() }
            if (met) return
            check(System.nanoTime() < deadline) { "timed out waiting until $what" }
            Thread.sleep(POLL_MS)
        }
    }

    private companion object {
        const val TIMEOUT_NS = 10_000_000_000L
        const val POLL_MS = 50L
        const val SETTLE_MS = 500L
    }
}
