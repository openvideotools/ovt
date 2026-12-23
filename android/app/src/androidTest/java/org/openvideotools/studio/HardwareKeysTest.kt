// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.app.Activity
import android.app.Instrumentation
import android.content.Intent
import android.os.SystemClock
import android.view.InputDevice
import android.view.KeyCharacterMap
import android.view.KeyEvent
import androidx.test.core.app.ActivityScenario
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.Assert.assertEquals
import org.junit.Test
import org.junit.runner.RunWith

/**
 * Hardware-keyboard keys reach the Qt shell (#1366, WI-A.453c): Qt 6.8.3 forwards no key of a QtQuickView, so
 * MainActivity hands them over (OvtQtKeys). Keys are injected with [Instrumentation.sendKeySync], modifier key events
 * included, as a hardware keyboard's reach the Activity, before any tap (Qt sets its focus window only from a touch). Run with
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
                press(KeyEvent.KEYCODE_SLASH, KeyEvent.KEYCODE_SHIFT_LEFT, SHIFT)
                waitUntil("the Keyboard map is open") { main.shellValue("dialogOpen") == true }
                press(KeyEvent.KEYCODE_ESCAPE)
                waitUntil("the Keyboard map is closed") { main.shellValue("dialogOpen") == false }

                // The same "?" as a bare event of device 0, which has no character map (OvtQtKeys falls back to the
                // virtual keyboard's): only the meta state says Shift.
                val now = SystemClock.uptimeMillis()
                for (action in intArrayOf(KeyEvent.ACTION_DOWN, KeyEvent.ACTION_UP)) {
                    instrumentation.sendKeySync(KeyEvent(now, now, action, KeyEvent.KEYCODE_SLASH, 0, SHIFT))
                }
                waitUntil("the Keyboard map is open again") { main.shellValue("dialogOpen") == true }

                // Ctrl+O waits while a modal dialog is open (ShortcutLayer.blocked); the Kotlin handler did not.
                press(KeyEvent.KEYCODE_O, KeyEvent.KEYCODE_CTRL_LEFT, CTRL)
                SystemClock.sleep(SETTLE_MS)
                assertEquals("no picker over the Keyboard map", 0, picker.started)

                // Escape closes it.
                press(KeyEvent.KEYCODE_ESCAPE)
                waitUntil("the Keyboard map is closed") { main.shellValue("dialogOpen") == false }

                // Ctrl+O is file.open: openRequested runs the document picker.
                press(KeyEvent.KEYCODE_O, KeyEvent.KEYCODE_CTRL_LEFT, CTRL)
                waitUntil("the document picker was started") { picker.started == 1 }
            }
        } finally {
            instrumentation.removeMonitor(picker)
        }
    }

    /**
     * Types [keyCode] as a keyboard does: the [modifier] key down, the key down and up with the modifier's meta state,
     * the modifier up, all from the virtual keyboard device (whose character map gives Shift+/ its "?").
     */
    private fun press(
        keyCode: Int,
        modifier: Int = KeyEvent.KEYCODE_UNKNOWN,
        meta: Int = 0,
    ) {
        val down = SystemClock.uptimeMillis()
        fun send(
            action: Int,
            code: Int,
            state: Int,
        ) = instrumentation.sendKeySync(
            KeyEvent(
                down, SystemClock.uptimeMillis(), action, code, 0, state, KeyCharacterMap.VIRTUAL_KEYBOARD, 0, 0,
                InputDevice.SOURCE_KEYBOARD,
            ),
        )
        if (modifier != KeyEvent.KEYCODE_UNKNOWN) send(KeyEvent.ACTION_DOWN, modifier, meta)
        send(KeyEvent.ACTION_DOWN, keyCode, meta)
        send(KeyEvent.ACTION_UP, keyCode, meta)
        if (modifier != KeyEvent.KEYCODE_UNKNOWN) send(KeyEvent.ACTION_UP, modifier, 0)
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
        const val SHIFT = KeyEvent.META_SHIFT_ON or KeyEvent.META_SHIFT_LEFT_ON
        const val CTRL = KeyEvent.META_CTRL_ON or KeyEvent.META_CTRL_LEFT_ON
    }
}
