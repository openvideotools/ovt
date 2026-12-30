// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.app.Activity
import android.app.Instrumentation
import android.content.Intent
import android.os.SystemClock
import android.view.KeyEvent
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import androidx.test.runner.lifecycle.ActivityLifecycleMonitorRegistry
import androidx.test.runner.lifecycle.Stage
import org.junit.Assert.assertEquals
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith

/**
 * Hardware-keyboard keys reach the Qt shell (#1366, WI-A.453c): Qt 6.8.3 forwards no key of a QtQuickView, so
 * MainActivity hands them over (OvtQtKeys). Keys are injected through [KeyInjector], modifier key events included, as
 * a hardware keyboard's reach the Activity, before any tap (Qt sets its focus window only from a touch). Run with
 * `./gradlew -p android :app:connectedFossDebugAndroidTest` on the API 36 emulator or a device.
 */
@RunWith(AndroidJUnit4::class)
class HardwareKeysTest {
    // The player hides the system bars: keep the one-time full-screen hint out of the way (restored afterwards).
    @get:Rule
    val immersiveHint = ImmersiveHintRule()

    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val keys = KeyInjector(instrumentation)

    @Test
    fun keymapShortcutsEscapeAndCtrlOReachQt() = keymapShortcutsReachQt(TestLaunch.PANELS)

    /**
     * The same in the player layout (§11.5.8 item 7, WI-A.460) with a file listed and the player's controls hidden:
     * the keys still reach the shell's window shortcuts, though no control of the player has the focus.
     */
    @Test
    fun keymapShortcutsReachQtInThePlayerWithTheControlsHidden() = keymapShortcutsReachQt(TestLaunch.PLAYER)

    private fun keymapShortcutsReachQt(layout: String) {
        val picker = PickerMonitor().also { instrumentation.addMonitor(it) }
        try {
            keys.wakeScreen()
            TestLaunch.scenario(layout).use { scenario ->
                var activity: MainActivity? = null
                scenario.onActivity { activity = it }
                val main = activity!!
                waitUntil("Qt has started") { main.qtStarted }
                waitUntil("the shell is ready") { main.shellValue("dialogOpen") == false }
                if (layout == TestLaunch.PLAYER && main.resources.configuration.screenWidthDp < TestLaunch.PLAYER_MAX_DP) {
                    waitUntil("the player layout") { main.shellValue("playerActive") == true }
                    // Any document name: the Project lists it whether or not it opens, and then the controls hide.
                    instrumentation.runOnMainSync {
                        main.writeShellForTest(
                            "openedDocument",
                            "{\"uri\": \"file:///nonexistent/keys.mp4\", \"name\": \"keys.mp4\", \"seq\": 1}",
                        )
                    }
                    waitUntil("the player's controls are hidden") { main.shellValue("playerControlsVisible") == false }
                    waitUntil("no dialog over the player") { main.shellValue("dialogOpen") == false }
                }
                keys.awaitFocus(main)

                // "?" (Shift+/) is help.keyboardMap: the Keyboard map opens.
                keys.type(KeyEvent.KEYCODE_SLASH, KeyEvent.KEYCODE_SHIFT_LEFT, SHIFT)
                waitUntil("the Keyboard map is open") { main.shellValue("dialogOpen") == true }
                keys.type(KeyEvent.KEYCODE_ESCAPE)
                waitUntil("the Keyboard map is closed") { main.shellValue("dialogOpen") == false }

                // The same "?" as a bare event of device 0, which has no character map (OvtQtKeys falls back to the
                // virtual keyboard's): only the meta state says Shift.
                val now = SystemClock.uptimeMillis()
                for (action in intArrayOf(KeyEvent.ACTION_DOWN, KeyEvent.ACTION_UP)) {
                    keys.inject(KeyEvent(now, now, action, KeyEvent.KEYCODE_SLASH, 0, SHIFT))
                }
                waitUntil("the Keyboard map is open again") { main.shellValue("dialogOpen") == true }

                // Ctrl+O waits while a modal dialog is open (ShortcutLayer.blocked); the Kotlin handler did not.
                keys.type(KeyEvent.KEYCODE_O, KeyEvent.KEYCODE_CTRL_LEFT, CTRL)
                SystemClock.sleep(SETTLE_MS)
                assertEquals("no picker over the Keyboard map", 0, picker.started)

                // Escape closes it.
                keys.type(KeyEvent.KEYCODE_ESCAPE)
                waitUntil("the Keyboard map is closed") { main.shellValue("dialogOpen") == false }

                // Ctrl+O is file.open: openRequested runs the document picker.
                keys.type(KeyEvent.KEYCODE_O, KeyEvent.KEYCODE_CTRL_LEFT, CTRL)
                waitUntil("the document picker was started") { picker.started == 1 }
            }
        } finally {
            instrumentation.removeMonitor(picker)
        }
    }

    /**
     * #1782: after an Activity recreation, or a relaunch whose old Activity goes away only after the new one started,
     * the keys still reach the shell without a tap. The new Activity's Qt window used to show while the old one still
     * held Qt's key focus (its hide is posted without waiting), so it never took the focus, and a window shortcut ("?",
     * like Ctrl+H for View > HDR output) did nothing until the first tap.
     */
    @Test
    fun shortcutsReachTheNewWindowAfterARelaunchAndARecreation() {
        keys.wakeScreen()
        val context = instrumentation.targetContext
        val relaunch =
            TestLaunch.mainActivity(context).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK)
        context.startActivity(relaunch)
        var activity = awaitNewShell("the first MainActivity", null)
        try {
            keymapOpensAndCloses(activity, "the first MainActivity")
            // CLEAR_TASK: the old Activity's onDestroy (and the hide of its Qt window) comes after the new one started.
            context.startActivity(relaunch)
            activity = awaitNewShell("the relaunched MainActivity", activity)
            keymapOpensAndCloses(activity, "the relaunched MainActivity")
            // A recreation, as a configuration change the Activity does not handle makes.
            val recreated = activity
            instrumentation.runOnMainSync { recreated.recreate() }
            activity = awaitNewShell("the recreated MainActivity", activity)
            keymapOpensAndCloses(activity, "the recreated MainActivity")
        } finally {
            val last = activity
            instrumentation.runOnMainSync { last.finish() }
        }
    }

    /**
     * The resumed MainActivity other than [old], once its shell is ready, its window has the input focus, [old] is
     * destroyed and Qt has given its window the key focus. Qt clears that focus when [old]'s Qt view goes and the app
     * gives it back some 40 ms later (#1782); a key typed in between is lost, so the test waits for the repair, with a
     * time limit: without it the focus never comes back, and the test fails here.
     */
    private fun awaitNewShell(
        what: String,
        old: MainActivity?,
    ): MainActivity {
        var found: MainActivity? = null
        waitUntil("$what is resumed with a ready shell") {
            found = resumedMainActivity()?.takeIf { it !== old && it.qtStarted && it.shellValue("dialogOpen") == false }
            found != null
        }
        val shown = found!!
        keys.awaitFocus(shown)
        if (old != null) {
            waitUntil("the previous MainActivity is destroyed") { old.isDestroyed }
            waitUntil("Qt's key focus is in $what's window after the previous one went (#1782: Qt cleared it)") {
                shown.shellValue("windowActive") == true
            }
        }
        return shown
    }

    /** "?" opens the Keyboard map and Escape closes it, with no tap since [activity] started. */
    private fun keymapOpensAndCloses(
        activity: MainActivity,
        what: String,
    ) {
        keys.type(KeyEvent.KEYCODE_SLASH, KeyEvent.KEYCODE_SHIFT_LEFT, SHIFT)
        waitUntil("the Keyboard map is open in $what (#1782: the key focus stayed with the old window)") {
            activity.shellValue("dialogOpen") == true
        }
        keys.type(KeyEvent.KEYCODE_ESCAPE)
        waitUntil("the Keyboard map is closed in $what") { activity.shellValue("dialogOpen") == false }
    }

    private fun resumedMainActivity(): MainActivity? =
        ActivityLifecycleMonitorRegistry
            .getInstance()
            .getActivitiesInStage(Stage.RESUMED)
            .filterIsInstance<MainActivity>()
            .firstOrNull()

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
        const val SHIFT = KeyInjector.SHIFT
        const val CTRL = KeyInjector.CTRL
    }
}
