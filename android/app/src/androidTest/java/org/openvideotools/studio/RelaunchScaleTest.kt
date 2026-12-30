// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.content.Intent
import android.util.Log
import android.view.View
import android.view.ViewGroup
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import androidx.test.runner.lifecycle.ActivityLifecycleMonitorRegistry
import androidx.test.runner.lifecycle.Stage
import org.junit.After
import org.junit.Test
import org.junit.runner.RunWith
import org.qtproject.qt.android.OvtQtResume
import org.qtproject.qt.android.QtQuickView
import kotlin.math.abs

/**
 * Guard for #1272 on a relaunch: Qt 6.8.3 takes the Android view's size in pixels as dp, which OVT corrects
 * (qt_view_android.cpp's QtView natives, display_density.cpp's fitToParent). At a cold start the density arrives
 * late and hides the bug; a MainActivity started again in the same process (after Back) is where it showed, with
 * the QML laid out in pixels at a ratio of 2. Each of three Activities in one process, the first included, must lay
 * the QML root out at the Qt view's width in dp: the view's width in pixels over the display density, within 1 dp.
 * The view rather than Configuration.screenWidthDp, which can leave out the system bars the edge-to-edge view spans.
 * On a relaunch (Qt already running) the root's window must also never have been wider than the view
 * (AndroidShell.qml's widestLayout): on main it was laid out at the pixel size first, and display_density.cpp's fit
 * repaired it only later, or not in time. With this check the test fails on main at every relaunch (launches 2, 3).
 */
@RunWith(AndroidJUnit4::class)
class RelaunchScaleTest {
    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val context = instrumentation.targetContext

    @After
    fun finishTheLast() = onMain { resumedActivity()?.finish() ?: Unit }

    @Test
    fun everyLaunchInTheProcessLaysTheRootOutInDp() {
        var previous = 0
        // Every launch is checked and reported, so a failing build shows each relaunch's measure, not only the first.
        val failures = mutableListOf<String>()
        repeat(LAUNCHES) { n ->
            // A cold start lays the root out at ratio 1 until the density arrives (display_density.cpp rescales it):
            // only an Activity that finds Qt running already must never be laid out wider than its view.
            val relaunch = OvtQtResume.isQtStarted()
            context.startActivity(
                TestLaunch
                    .mainActivity(context)
                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK),
            )
            val activity =
                waitFor("launch ${n + 1} is ready") {
                    resumedActivity()?.takeIf {
                        System.identityHashCode(it) != previous &&
                            it.isShellReady &&
                            it.qtStarted &&
                            viewWidthDp(it) > 0.0
                    }
                }
            previous = System.identityHashCode(activity)
            // The root takes its size on the Qt thread: poll until it agrees or time runs out.
            var root = Double.NaN
            var view = 0.0
            val deadline = System.nanoTime() + FIT_TIMEOUT_NS
            while (System.nanoTime() < deadline) {
                view = onMain { viewWidthDp(activity) }
                root = readRoot("width")
                if (abs(root - view) <= 1.0) break
                Thread.sleep(POLL_MS)
            }
            // Negated comparisons: a read that timed out gives NaN, which must fail, not pass.
            if (!(abs(root - view) <= 1.0)) {
                failures += "launch ${n + 1}: the QML root is $root wide, the Qt view $view dp " +
                    "(a ratio of ${root / view})"
            }
            // A late fit is not enough: the root must never have been laid out wider than the view (#1272: 2560 dp
            // first, fitted to 1280 only later, on every relaunch).
            val widest = readRoot("widestLayout")
            // The measure itself must have seen the window (Window.width reads 0 until the root is in one): a widest
            // window below the final size would let a wrong layout pass unseen.
            Log.i(TAG, "OVT: relaunch scale launch ${n + 1} relaunch=$relaunch root=$root view=$view widest=$widest")
            if (!(widest >= view - 1.0)) {
                failures += "launch ${n + 1}: widestLayout $widest never reached the $view dp view"
            }
            if (relaunch && !(widest <= view + 1.0)) {
                failures += "launch ${n + 1}: the QML root's window was $widest wide before it fitted the " +
                    "$view dp view (a ratio of ${widest / view})"
            }
            onMain { activity.finish() }
            waitFor<MainActivity>("launch ${n + 1} is destroyed") { if (activity.isDestroyed) activity else null }
        }
        check(failures.isEmpty()) { failures.joinToString("; ") }
    }

    /** A number property of the QML root (in its own units: dp when the ratio is right), read on the Qt thread. */
    private fun readRoot(name: String): Double {
        val result = java.util.concurrent.ArrayBlockingQueue<Any>(1)
        ShellBridgeNative.read(name) { value -> result.offer(value ?: Double.NaN) }
        val value = result.poll(FIT_TIMEOUT_NS, java.util.concurrent.TimeUnit.NANOSECONDS)
        return (value as? Number)?.toDouble() ?: Double.NaN
    }

    /** The Qt view's width in dp (UI thread), 0 while there is none. */
    private fun viewWidthDp(activity: MainActivity): Double {
        val view = qtViewIn(activity.window.decorView) ?: return 0.0
        return view.width /
            activity.resources.displayMetrics.density
                .toDouble()
    }

    private fun qtViewIn(view: View): View? {
        if (view is QtQuickView) return view
        if (view is ViewGroup) {
            for (i in 0 until view.childCount) qtViewIn(view.getChildAt(i))?.let { return it }
        }
        return null
    }

    private fun <T : Any> waitFor(
        what: String,
        probe: () -> T?,
    ): T {
        val deadline = System.nanoTime() + READY_TIMEOUT_NS
        while (true) {
            onMain(probe)?.let { return it }
            check(System.nanoTime() < deadline) { "timed out waiting until $what" }
            Thread.sleep(POLL_MS)
        }
    }

    private fun resumedActivity(): MainActivity? =
        ActivityLifecycleMonitorRegistry
            .getInstance()
            .getActivitiesInStage(Stage.RESUMED)
            .filterIsInstance<MainActivity>()
            .firstOrNull()

    private fun <T> onMain(block: () -> T): T {
        var result: Result<T>? = null
        instrumentation.runOnMainSync { result = runCatching(block) }
        return result!!.getOrThrow()
    }

    private companion object {
        const val TAG = "OVT"
        const val LAUNCHES = 3
        const val POLL_MS = 50L
        const val FIT_TIMEOUT_NS = 10_000_000_000L
        const val READY_TIMEOUT_NS = 60_000_000_000L // the first QML load on a cold emulator
    }
}
