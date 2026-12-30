// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.content.Context
import android.content.Intent
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import androidx.test.runner.lifecycle.ActivityLifecycleCallback
import androidx.test.runner.lifecycle.ActivityLifecycleMonitorRegistry
import androidx.test.runner.lifecycle.Stage
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.qtproject.qt.android.QtQmlStatus
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit

/**
 * Issue #1712: a MainActivity that is finishing, or being recreated, writes nothing to the QML shell root. After a
 * CLEAR_TASK relaunch the old Activity's root can turn READY after the new Activity was created, and its READY handler
 * (and a width, inset or recent-list change) writes through the process's one shell root, the new Activity's. Each test
 * first checks that a live Activity's pushes write (the control), then asks the going-away Activity for the same pushes
 * right after its onPause (a lifecycle callback runs on the UI thread as onPause returns, before onStop and onDestroy)
 * and expects no write. Without the fix they write and the tests fail. Run with
 * `./gradlew -p android :app:connectedFossDebugAndroidTest`.
 */
@RunWith(AndroidJUnit4::class)
class FinishingShellStatusTest {
    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val context: Context = instrumentation.targetContext

    @Test
    fun aFinishingActivityWritesNothingAfterItsRootTurnsReadyOrItsStateChanges() {
        val main = launchReady()
        val written = writesAfterPause(main) { main.finish() }
        assertEquals("a finishing Activity must not write to the shell root", listOf(0, 0), written)
    }

    @Test
    fun anActivityBeingRecreatedWritesNothingAfterItsRootTurnsReadyOrItsStateChanges() {
        val main = launchReady()
        val written = writesAfterPause(main) { main.recreate() }
        assertEquals("a recreated Activity's old instance must not write to the shell root", listOf(0, 0), written)
    }

    /**
     * Starts [leave] on the live [main], and when it has paused returns the writes of a READY delivery and of a push of
     * width, insets and recent list, in that order. The control first: both write on the live Activity.
     */
    private fun writesAfterPause(
        main: MainActivity,
        leave: () -> Unit,
    ): List<Int> {
        val live =
            onMain {
                listOf(
                    writesOf(main) { main.deliverShellStatusForTest(QtQmlStatus.READY) },
                    writesOf(main) { main.pushShellStateForTest() },
                )
            }
        assertTrue("the control: a live Activity's READY and pushes write, wrote $live", live.all { it > 0 })
        val paused = LinkedBlockingQueue<List<Int>>()
        val callback =
            ActivityLifecycleCallback { activity, stage ->
                if (activity === main && stage == Stage.PAUSED) {
                    paused.add(
                        listOf(
                            writesOf(main) { main.deliverShellStatusForTest(QtQmlStatus.READY) },
                            writesOf(main) { main.pushShellStateForTest() },
                        ),
                    )
                }
            }
        ActivityLifecycleMonitorRegistry.getInstance().addLifecycleCallback(callback)
        try {
            onMain { leave() }
            return paused.poll(TIMEOUT_NS, TimeUnit.NANOSECONDS) ?: error("the Activity never paused")
        } finally {
            ActivityLifecycleMonitorRegistry.getInstance().removeLifecycleCallback(callback)
            onMain {
                for (activity in ActivityLifecycleMonitorRegistry.getInstance().getActivitiesInStage(Stage.RESUMED)) {
                    if (!activity.isFinishing) activity.finish()
                }
            }
        }
    }

    private fun writesOf(
        main: MainActivity,
        action: () -> Unit,
    ): Int {
        val before = main.shellWritesForTest
        action()
        return main.shellWritesForTest - before
    }

    private fun launchReady(): MainActivity {
        val main = launch()
        waitUntil("Qt has started and the shell is ready") { main.qtStarted && main.isShellReady }
        return main
    }

    private fun launch(): MainActivity {
        val intent =
            context.packageManager
                .getLaunchIntentForPackage(context.packageName)!!
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK)
        context.startActivity(TestLaunch.pin(intent))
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
        const val TIMEOUT_NS = 20_000_000_000L
        const val POLL_MS = 50L
    }
}
