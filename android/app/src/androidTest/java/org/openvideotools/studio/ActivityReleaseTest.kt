// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.content.Context
import android.content.Intent
import android.util.Log
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import androidx.test.runner.lifecycle.ActivityLifecycleCallback
import androidx.test.runner.lifecycle.ActivityLifecycleMonitorRegistry
import androidx.test.runner.lifecycle.Stage
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.qtproject.qt.android.OvtQtResume
import java.lang.ref.WeakReference

/**
 * Issue #1646: no destroyed MainActivity stays reachable. Qt 6.8.3 kept every one (its per-Activity delegate stayed
 * registered with QtNative, the delegate factory, the display manager and the Application's lifecycle callbacks),
 * one more per recreation, with no limit; OvtApplication and OvtQtResume.releaseDestroyed let go of them.
 *
 * One exception, bounded and accepted (#1622): the Activity Qt started with. Qt's QtClipboardManager is built once
 * from it and its clipboard listener keeps it for the life of the process. FirstQtActivity opens and closes that
 * Activity (it must reach a ready QML root first) before anything is watched; every MainActivity after it must be
 * collected, and a separate check requires that at most that one old Activity plus the current one is alive.
 *
 * Each test also checks that #614 stays fixed: after the recreations and after a finish, a new MainActivity in the
 * same process reaches a ready QML root. The check runs while that new Activity is shown, because Qt's event loop
 * is stopped while no Activity is started: the native view of the last finished Activity, and with it that
 * Activity, is deleted only once Qt runs again (so right after a finish, one instance may still be reachable).
 * Runs in the CI emulator job (tools/android/instrumented_classes.txt). Run alone from `android/` with
 * `./gradlew :app:connectedFossDebugAndroidTest
 * -Pandroid.testInstrumentationRunnerArguments.class=org.openvideotools.studio.ActivityReleaseTest`.
 * Instrumentation arguments: `ovt.recreations` (default 3; the Mini runs 20) and `ovt.release_steps`
 * (OvtQtResume.releaseSteps, default all), to find which release a hang or a retained instance comes from.
 */
@RunWith(AndroidJUnit4::class)
class ActivityReleaseTest {
    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val context: Context = instrumentation.targetContext
    private val arguments = InstrumentationRegistry.getArguments()
    private val recreations = arguments.getString("ovt.recreations")?.toInt() ?: RECREATIONS

    /** Every MainActivity destroyed during the test, held weakly only (UI thread). */
    private val destroyed = mutableListOf<WeakReference<MainActivity>>()
    private val watchDestroyed =
        ActivityLifecycleCallback { activity, stage ->
            if (stage == Stage.DESTROYED && activity is MainActivity && !FirstQtActivity.isFirst(activity)) {
                destroyed += WeakReference(activity)
            }
        }

    @Before
    fun watch() {
        arguments.getString("ovt.release_steps")?.let { OvtQtResume.releaseSteps = it.toInt() }
        Log.i(TAG, "OVT: release test recreations=$recreations steps=${OvtQtResume.releaseSteps}")
        FirstQtActivity.ensureClosed()
        onMain { ActivityLifecycleMonitorRegistry.getInstance().addLifecycleCallback(watchDestroyed) }
    }

    @After
    fun finishAndUnwatch() {
        onMain {
            ActivityLifecycleMonitorRegistry.getInstance().removeLifecycleCallback(watchDestroyed)
            resumedActivity()?.finish()
        }
    }

    @Test
    fun recreationsRetainNoDestroyedActivity() {
        startFresh()
        repeat(recreations) { n ->
            val before = onMain { System.identityHashCode(resumedActivity()) }
            onMain { resumedActivity()!!.recreate() }
            waitForReadyActivity("recreation ${n + 1}") { System.identityHashCode(it) != before }
        }
        // #614: relaunch after a finish, in the same process.
        onMain { resumedActivity()!!.finish() }
        waitUntil("the last recreated MainActivity was destroyed") { onMain { destroyed.size } == recreations + 1 }
        startFresh()
        assertNoneRetained(recreations + 1)
    }

    @Test
    fun finishedActivitiesAreReleasedByTheNextStart() {
        repeat(FINISHES) { n ->
            startFresh()
            onMain { resumedActivity()!!.finish() }
            waitUntil("MainActivity ${n + 1} was destroyed") { onMain { destroyed.size } == n + 1 }
        }
        startFresh()
        assertNoneRetained(FINISHES)
    }

    /** Starts MainActivity in a new task (the CLEAR_TASK relaunch of #614) and waits until its QML root is ready. */
    private fun startFresh() {
        context.startActivity(
            TestLaunch
                .mainActivity(context)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK),
        )
        waitForReadyActivity("a started MainActivity") { true }
    }

    /** Waits until a resumed MainActivity that matches [which] has a ready QML root and has started Qt. */
    private fun waitForReadyActivity(
        what: String,
        which: (MainActivity) -> Boolean,
    ) {
        try {
            waitUntil("$what has a ready QML root", SHELL_TIMEOUT_MS) {
                onMain { resumedActivity()?.let { which(it) && it.isShellReady && it.qtStarted } ?: false }
            }
        } catch (e: IllegalStateException) {
            // Where the new Activity stalled: Qt started (qtStarted), the view attached, Qt's window inside it.
            val stall =
                onMain {
                    resumedActivity()?.let {
                        "resumed=${Integer.toHexString(System.identityHashCode(it))} qtStarted=${it.qtStarted} " +
                            "shellReady=${it.isShellReady} hasQtView=${it.hasQtView} ${OvtQtResume.describe()}"
                    } ?: "no resumed MainActivity ${OvtQtResume.describe()}"
                }
            Log.e(TAG, "OVT: release test stalled: $stall")
            throw e
        }
    }

    /**
     * Forces garbage collections until every destroyed MainActivity is gone or the rounds run out, then requires
     * that none is left. [expected] destroyed instances must have been seen: otherwise the check checked nothing.
     */
    private fun assertNoneRetained(expected: Int) {
        var retained = retainedNames()
        var round = 0
        while (retained.isNotEmpty() && round < GC_ROUNDS) {
            Runtime.getRuntime().gc()
            Thread.sleep(GC_PAUSE_MS) // lets the reference queue and the finalizers run, as LeakCanary's GcTrigger does
            System.runFinalization()
            retained = retainedNames()
            ++round
        }
        val watched = onMain { destroyed.size }
        val firstAlive = onMain { FirstQtActivity.activity != null }
        Log.i(TAG, "OVT: release check destroyed=$watched retained=${retained.size} firstAlive=$firstAlive rounds=$round")
        assertTrue("watched $watched destroyed MainActivity instances, expected at least $expected", watched >= expected)
        assertEquals("destroyed MainActivity instances still reachable after GC: $retained", 0, retained.size)
        // The bound itself: besides the current Activity, at most the one Qt started with (QtClipboardManager).
        val old = retained.size + (if (firstAlive) 1 else 0)
        assertTrue("$old old MainActivity instances alive besides the current one, at most 1 allowed", old <= 1)
    }

    /** Names, not references: the test thread must not hold one itself. */
    private fun retainedNames(): List<String> = onMain { destroyed.mapNotNull { it.get()?.toString() } }

    private fun resumedActivity(): MainActivity? =
        ActivityLifecycleMonitorRegistry
            .getInstance()
            .getActivitiesInStage(Stage.RESUMED)
            .filterIsInstance<MainActivity>()
            .firstOrNull()

    // The lifecycle monitor may only be queried on the main thread.
    private fun <T> onMain(block: () -> T): T {
        var result: Result<T>? = null
        instrumentation.runOnMainSync { result = runCatching(block) }
        return result!!.getOrThrow()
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
        const val TAG = "OVT"
        const val RECREATIONS = 3
        const val FINISHES = 2
        const val GC_ROUNDS = 10
        const val GC_PAUSE_MS = 200L
        const val SHELL_TIMEOUT_MS = 60_000L // the first QML load on a cold emulator
    }
}
