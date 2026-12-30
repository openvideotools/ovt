// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.content.Context
import android.content.Intent
import android.os.SystemClock
import android.util.Log
import android.view.KeyEvent
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import androidx.test.runner.lifecycle.ActivityLifecycleCallback
import androidx.test.runner.lifecycle.ActivityLifecycleMonitorRegistry
import androidx.test.runner.lifecycle.Stage
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Rule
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
    // The player hides the system bars: keep the one-time full-screen hint out of the way (restored afterwards).
    @get:Rule
    val immersiveHint = ImmersiveHintRule()

    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val keys = KeyInjector(instrumentation)
    private val context: Context = instrumentation.targetContext

    @Test
    fun backClosesTheOpenDialogThenBackgroundsWithoutFinishing() = backClosesThenBackgrounds(TestLaunch.PANELS)

    /**
     * The same in the player layout (§11.5.8 item 5, WI-A.460): the dialog opens over the full-window picture and the
     * keys reach the shell with the player's controls hidden; Back closes the dialog, then backgrounds the task (hiding
     * the controls is not a Back step). The player's sheets come with WI-A.461 to WI-A.463, and their Back case with them.
     */
    @Test
    fun backInThePlayerLayout() = backClosesThenBackgrounds(TestLaunch.PLAYER)

    private fun backClosesThenBackgrounds(layout: String) {
        // Each lifecycle stage of every Activity, with the time: shows who stops or destroys the Activity, and when.
        val stages =
            ActivityLifecycleCallback { activity, stage ->
                Log.i(TAG, "OVT-TEST: $stage ${activity.javaClass.simpleName}@${System.identityHashCode(activity)}")
            }
        ActivityLifecycleMonitorRegistry.getInstance().addLifecycleCallback(stages)
        keys.wakeScreen()
        val main = launchFromLauncher(layout)
        try {
            waitUntil("Qt has started") { main.qtStarted }
            waitUntil("the shell is ready") { main.shellValue("dialogOpen") == false }
            val player = layout == TestLaunch.PLAYER && main.resources.configuration.screenWidthDp < TestLaunch.PLAYER_MAX_DP
            waitUntil("the shell is in the $layout layout") { main.shellValue("playerActive") == player }
            // #1392: the callback is always enabled, so the system never handles (and finishes on) Back.
            assertTrue("Back callback enabled with nothing open", onMain { main.backCallbackEnabled })

            // AT1: with a popup open, Back closes it and the Activity stays in the foreground.
            keys.awaitFocus(main)
            keys.type(KeyEvent.KEYCODE_SLASH, KeyEvent.KEYCODE_SHIFT_LEFT, KeyInjector.SHIFT)
            waitUntil("the Keyboard map is open") { main.shellValue("dialogOpen") == true }
            waitUntil("Back goes to the shell") { main.backGoesToShell }
            assertTrue("Back callback enabled with a popup open", onMain { main.backCallbackEnabled })
            onMain { main.onBackPressedDispatcher.onBackPressed() }
            waitUntil("the Keyboard map is closed") { main.shellValue("dialogOpen") == false }
            assertEquals(Stage.RESUMED, onMain { stageOf(main) })

            // AT2: with nothing open, Back moves the task to the background: the Activity stops and is neither
            // finishing nor destroyed (a destroyed one is what this must catch).
            waitUntil("Back no longer goes to the shell") { !main.backGoesToShell }
            assertTrue("Back callback enabled after the popup closed", onMain { main.backCallbackEnabled })
            onMain { main.onBackPressedDispatcher.onBackPressed() }
            waitUntil("the Activity is stopped") { stageOf(main) != Stage.RESUMED && stageOf(main) != Stage.PAUSED }
            SystemClock.sleep(SETTLE_MS) // a finish would follow the stop
            assertEquals(Stage.STOPPED, onMain { stageOf(main) })
            assertFalse(onMain { main.isFinishing || main.isDestroyed })
        } finally {
            Log.i(TAG, "OVT-TEST: teardown finishes the Activity")
            onMain { if (!main.isDestroyed) main.finish() }
            ActivityLifecycleMonitorRegistry.getInstance().removeLifecycleCallback(stages)
        }
    }

    /**
     * Starts the app with the launcher's intent (ACTION_MAIN, CATEGORY_LAUNCHER, a new task). The system still finishes
     * a task root on Back unless the home app itself launched it (Fold run v10, 2026-12-23), so this is the case the
     * Activity's own Back callback has to handle: only a test or another app can launch it this way.
     */
    private fun launchFromLauncher(layout: String): MainActivity {
        val intent =
            context.packageManager
                .getLaunchIntentForPackage(context.packageName)!!
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_RESET_TASK_IF_NEEDED)
        context.startActivity(TestLaunch.pin(intent, layout))
        var launched: MainActivity? = null
        waitUntil("MainActivity is resumed") {
            launched =
                ActivityLifecycleMonitorRegistry
                    .getInstance()
                    .getActivitiesInStage(Stage.RESUMED)
                    .filterIsInstance<MainActivity>()
                    .firstOrNull()
            launched != null
        }
        return launched!!
    }

    private fun stageOf(activity: MainActivity): Stage = ActivityLifecycleMonitorRegistry.getInstance().getLifecycleStageOf(activity)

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
        const val TAG = "OVT"
        const val TIMEOUT_NS = 10_000_000_000L
        const val POLL_MS = 50L
        const val SETTLE_MS = 1_000L
    }
}
