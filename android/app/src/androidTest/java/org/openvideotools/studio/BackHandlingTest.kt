// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.os.SystemClock
import android.view.KeyCharacterMap
import android.view.KeyEvent
import androidx.lifecycle.Lifecycle
import androidx.test.core.app.ActivityScenario
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Test
import org.junit.runner.RunWith

/**
 * WI-A.453d (§11.5.1 Back, #1252): Back closes what the shell has open, and with nothing open moves the task to the
 * background without finishing the Activity. Back goes through the OnBackPressedDispatcher, as the system's gesture
 * and KEYCODE_BACK do from targetSdk 36. The Keyboard map ("?") stands for an open popup: AndroidShell.backConsumable
 * counts every visible item of Overlay.overlay alike (the menu case is the QML test tst_android_shell). Run with
 * `./gradlew -p android :app:connectedFossDebugAndroidTest`.
 */
@RunWith(AndroidJUnit4::class)
class BackHandlingTest {
    private val instrumentation = InstrumentationRegistry.getInstrumentation()

    @Test
    fun backClosesTheOpenDialogThenBackgroundsWithoutFinishing() {
        ActivityScenario.launch(MainActivity::class.java).use { scenario ->
            var activity: MainActivity? = null
            scenario.onActivity { activity = it }
            val main = activity!!
            waitUntil("Qt has started") { main.qtStarted }
            waitUntil("the shell is ready") { main.shellValue("dialogOpen") == false }

            // AT1: with a popup open, Back closes it and the Activity stays in the foreground.
            typeQuestionMark()
            waitUntil("the Keyboard map is open") { main.shellValue("dialogOpen") == true }
            waitUntil("Back goes to the shell") { main.backGoesToShell }
            onMain { main.onBackPressedDispatcher.onBackPressed() }
            waitUntil("the Keyboard map is closed") { main.shellValue("dialogOpen") == false }
            assertFalse(onMain { main.isFinishing })
            assertEquals(Lifecycle.State.RESUMED, scenario.state) // ActivityScenario.getState: not on the main thread

            // AT2: with nothing open, Back moves the task to the background and does not finish the Activity.
            waitUntil("Back no longer goes to the shell") { !main.backGoesToShell }
            onMain { main.onBackPressedDispatcher.onBackPressed() }
            waitUntilState(scenario, Lifecycle.State.CREATED)
            assertFalse(onMain { main.isFinishing })
        }
    }

    private fun typeQuestionMark() {
        val shift = KeyEvent.META_SHIFT_ON or KeyEvent.META_SHIFT_LEFT_ON
        val down = SystemClock.uptimeMillis()
        for ((action, code, meta) in listOf(
            Triple(KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_SHIFT_LEFT, shift),
            Triple(KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_SLASH, shift),
            Triple(KeyEvent.ACTION_UP, KeyEvent.KEYCODE_SLASH, shift),
            Triple(KeyEvent.ACTION_UP, KeyEvent.KEYCODE_SHIFT_LEFT, 0),
        )) {
            instrumentation.sendKeySync(
                KeyEvent(down, SystemClock.uptimeMillis(), action, code, 0, meta, KeyCharacterMap.VIRTUAL_KEYBOARD, 0),
            )
        }
    }

    private fun waitUntilState(
        scenario: ActivityScenario<MainActivity>,
        state: Lifecycle.State,
    ) {
        val deadline = System.nanoTime() + TIMEOUT_NS
        while (scenario.state != state) {
            check(System.nanoTime() < deadline) { "timed out waiting for $state, the Activity is ${scenario.state}" }
            Thread.sleep(POLL_MS)
        }
    }

    private fun <T> onMain(block: () -> T): T {
        var result: Result<T>? = null
        instrumentation.runOnMainSync { result = runCatching(block) }
        return result!!.getOrThrow()
    }

    private fun waitUntil(
        what: String,
        condition: () -> Boolean,
    ) {
        val deadline = System.nanoTime() + TIMEOUT_NS
        while (!onMain(condition)) {
            check(System.nanoTime() < deadline) { "timed out waiting until $what" }
            Thread.sleep(POLL_MS)
        }
    }

    private companion object {
        const val TIMEOUT_NS = 10_000_000_000L
        const val POLL_MS = 50L
    }
}
