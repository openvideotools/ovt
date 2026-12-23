// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.app.Instrumentation
import android.os.ParcelFileDescriptor
import android.os.SystemClock
import android.view.InputDevice
import android.view.KeyCharacterMap
import android.view.KeyEvent

/**
 * Types keys into [MainActivity] the way a hardware keyboard does (#1366), for HardwareKeysTest and BackHandlingTest.
 *
 * On the Pixel Fold, Instrumentation.sendKeySync's events never reached the Activity while `adb shell input` did:
 * sendKeySync ignores UiAutomation.injectInputEvent's result, and the system refuses an injection into a window the
 * test does not own, such as the keyguard of a screen that went off during the run, or a window that has not taken
 * the input focus yet. [wakeScreen] wakes the screen and dismisses the keyguard before the launch, [awaitFocus] waits
 * until the Activity's window has the focus; [inject] fails the test when the system refuses an event, naming the window that had the focus.
 */
internal class KeyInjector(
    private val instrumentation: Instrumentation,
) {
    /** Before ActivityScenario.launch: with the display off the Activity never shows, and Qt never attaches. */
    fun wakeScreen() {
        shell("input keyevent KEYCODE_WAKEUP")
        shell("wm dismiss-keyguard")
    }

    /** After the launch: waits until the Activity's window has the input focus. */
    fun awaitFocus(activity: MainActivity) {
        val deadline = System.nanoTime() + FOCUS_TIMEOUT_NS
        while (true) {
            var focused = false
            instrumentation.runOnMainSync { focused = activity.hasWindowFocus() }
            if (focused) return
            check(System.nanoTime() < deadline) { "the Activity's window never got the input focus (${focusedWindow()})" }
            Thread.sleep(POLL_MS)
        }
    }

    fun inject(event: KeyEvent) {
        check(instrumentation.uiAutomation.injectInputEvent(event, true)) {
            "the system refused the injected $event (${focusedWindow()})"
        }
    }

    /** [keyCode] with an optional [modifier] key held: modifier down, key down and up, modifier up. */
    fun type(
        keyCode: Int,
        modifier: Int = KeyEvent.KEYCODE_UNKNOWN,
        meta: Int = 0,
    ) {
        val down = SystemClock.uptimeMillis()

        fun send(
            action: Int,
            code: Int,
            state: Int,
        ) = inject(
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

    private fun shell(command: String): String {
        val output = instrumentation.uiAutomation.executeShellCommand(command)
        return ParcelFileDescriptor.AutoCloseInputStream(output).use { it.readBytes().toString(Charsets.UTF_8) }
    }

    private fun focusedWindow(): String =
        shell("dumpsys window").lineSequence().map { it.trim() }.firstOrNull { it.startsWith("mCurrentFocus") }
            ?: "focused window unknown"

    companion object {
        const val SHIFT = KeyEvent.META_SHIFT_ON or KeyEvent.META_SHIFT_LEFT_ON
        const val CTRL = KeyEvent.META_CTRL_ON or KeyEvent.META_CTRL_LEFT_ON
        private const val FOCUS_TIMEOUT_NS = 10_000_000_000L
        private const val POLL_MS = 50L
    }
}
