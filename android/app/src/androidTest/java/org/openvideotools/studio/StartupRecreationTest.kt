// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.content.Context
import android.content.Intent
import android.util.Log
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import androidx.test.runner.lifecycle.ActivityLifecycleMonitorRegistry
import androidx.test.runner.lifecycle.Stage
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.qtproject.qt.android.OvtQtResume

/**
 * Issue #1464 (and #1416): recreating MainActivity before Qt's start-up actions ran must not crash the process. Qt
 * 6.8.3 runs its display-metrics action on the Activity it started with, whose decor view is gone by then (null
 * insets, NullPointerException in QtDisplayManager.setApplicationDisplayMetrics). The crash takes the instrumentation
 * process down too; with the guard in MainActivity.onDestroy the second Activity reaches a ready QML root. On the
 * CI emulator this class also passed without the guard, so it checks the recreation path but is not evidence of the
 * crash; relaunch_race.sh is. Run alone from `android/` with `./gradlew :app:connectedFossDebugAndroidTest`.
 * Runs in the CI emulator job (tools/android/instrumented_classes.txt); it passed there (2 tests on c54e8c6).
 */
@RunWith(AndroidJUnit4::class)
class StartupRecreationTest {
    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val context: Context = instrumentation.targetContext

    @Test
    fun recreationBeforeQtStartedDoesNotCrash() {
        // Recreate in the same UI-thread turn that creates the first Activity's QtQuickView (and so Qt's delegate for
        // it), long before Qt's native plugin is ready. A poll from the test thread lost this race on a warm emulator.
        var first: MainActivity? = null
        MainActivity.afterQtViewCreatedForTest = { activity ->
            MainActivity.afterQtViewCreatedForTest = null
            first = activity
            Log.i(TAG, "event 1: the first QtQuickView was created")
            OvtQtResume.traceStartup(TAG)
            activity.recreate()
            Log.i(TAG, "event 2: recreate() called")
        }
        try {
            context.startActivity(
                TestLaunch
                    .mainActivity(context)
                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK),
            )
            waitUntil("the first MainActivity was recreated") { first != null }
        } finally {
            MainActivity.afterQtViewCreatedForTest = null
        }

        var second: MainActivity? = null
        waitUntil("a second MainActivity has a ready QML root", SHELL_TIMEOUT_MS) {
            second = activityIn(Stage.RESUMED)
            second != null && second !== first && second!!.isShellReady
        }
        Log.i(TAG, "event 3: the second MainActivity has a ready QML root")
        assertTrue("the second MainActivity started Qt", onMain { second!!.qtStarted })
        onMain { second!!.finish() }
    }

    // The lifecycle monitor may only be queried on the main thread.
    private fun <T> onMain(block: () -> T): T {
        var result: Result<T>? = null
        instrumentation.runOnMainSync { result = runCatching(block) }
        return result!!.getOrThrow()
    }

    private fun activityIn(vararg stages: Stage): MainActivity? =
        onMain {
            stages.firstNotNullOfOrNull { stage ->
                ActivityLifecycleMonitorRegistry
                    .getInstance()
                    .getActivitiesInStage(stage)
                    .filterIsInstance<MainActivity>()
                    .firstOrNull()
            }
        }

    private fun waitUntil(
        what: String,
        timeoutMs: Long = 10_000L,
        condition: () -> Boolean,
    ) {
        val deadline = System.nanoTime() + timeoutMs * 1_000_000L
        while (!condition()) {
            check(System.nanoTime() < deadline) { "timed out waiting until $what" }
            Thread.sleep(20L)
        }
    }

    private companion object {
        /** The job log shows the lines with this tag, pass or fail (tools/android/instrumented.sh). */
        const val TAG = "OVT_STARTUP_TEST"
        const val SHELL_TIMEOUT_MS = 60_000L // the first QML load on a cold emulator
    }
}
