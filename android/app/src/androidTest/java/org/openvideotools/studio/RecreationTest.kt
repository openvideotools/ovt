// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.content.Context
import android.content.Intent
import android.util.Log
import android.view.SurfaceView
import android.view.TextureView
import android.view.View
import android.view.ViewGroup
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import androidx.test.runner.lifecycle.ActivityLifecycleMonitorRegistry
import androidx.test.runner.lifecycle.Stage
import org.junit.After
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.qtproject.qt.android.OvtQtResume
import org.qtproject.qt.android.OvtQtSurface

/**
 * Issue #1650: every recreation of MainActivity reaches a ready QML root. Qt 6.8.3 suspends its event loop at onStop
 * and only deleteLater's the old Qt window at onDestroy; a window still visible then was exposed again when the new
 * Activity made Qt active, and its render thread waited for ever for a surface its detached QtWindow never got
 * (blank app), or Qt aborted with "Failed to initialize graphics backend for OpenGL". MainActivity now hides the
 * window before Qt suspends. On main the emulator stalled within the first two of 20 back-to-back recreations.
 * A ready root is not enough on its own (the accessibility tree can be there with nothing drawn), so each new
 * Activity must also hold a Qt surface view (QtSurface or QtTextureView) with a valid surface.
 * [aFinishBeforeTheFirstSurfaceDoesNotBlockTheNext] makes the case that stalled the emulator deterministic: the
 * Activity goes away while its Qt window still waits for its first surface (here withheld by the debug switch of
 * #1386), so Qt's main thread would wait for good; OvtQtSurface hands it a stand-in surface instead, and the test
 * requires that it did (OvtQtSurface.standInCount), so it cannot pass for another reason. It covers the "detached
 * before its first surface" branch; the "added to a detached window" branch (the one Mini run 5 caught) is covered only
 * by the Mini's 20-recreation runs of ActivityReleaseTest.
 * Runs in the CI emulator job (tools/android/instrumented_classes.txt); `ovt.recreations` sets the count (default 10).
 */
@RunWith(AndroidJUnit4::class)
class RecreationTest {
    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val context: Context = instrumentation.targetContext
    private val recreations =
        InstrumentationRegistry.getArguments().getString("ovt.recreations")?.toInt() ?: RECREATIONS

    @After
    fun finishTheLast() = onMain { resumedActivity()?.finish() ?: Unit }

    @Test
    fun everyRecreationReachesAReadyQmlRoot() {
        context.startActivity(
            Intent(context, MainActivity::class.java)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK),
        )
        waitForReady("the first MainActivity") { true }
        repeat(recreations) { n ->
            val before = onMain { System.identityHashCode(resumedActivity()) }
            onMain { resumedActivity()!!.recreate() }
            waitForReady("recreation ${n + 1} of $recreations") { System.identityHashCode(it) != before }
            Log.i(TAG, "OVT: recreation ${n + 1} of $recreations ready")
        }
    }

    @Test
    fun aFinishBeforeTheFirstSurfaceDoesNotBlockTheNext() {
        context.startActivity(
            Intent(context, MainActivity::class.java)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK)
                .putExtra(QtSurfaceSwitches.EXTRA_DROP_FIRST_SURFACE, true)
                .putExtra(QtSurfaceSwitches.EXTRA_NO_SURFACE_RECOVERY, true),
        )
        // Qt has started and created its window, which now waits for the surface that the switch withholds.
        val deadline = System.nanoTime() + READY_TIMEOUT_MS * 1_000_000L
        while (!onMain { resumedActivity()?.let { it.qtStarted && it.hasQtView } ?: false }) {
            check(System.nanoTime() < deadline) { "timed out waiting until the first MainActivity started Qt" }
            Thread.sleep(20L)
        }
        Thread.sleep(WITHHELD_MS)
        val standInsBefore = onMain { OvtQtSurface.standInCount() }
        val first = onMain { resumedActivity()!!.also { it.finish() } }
        val firstId = System.identityHashCode(first)
        // #614: a new MainActivity in the same process, with no switches, must still reach a ready, drawn root.
        context.startActivity(
            Intent(context, MainActivity::class.java)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK),
        )
        waitForReady("the MainActivity after one closed before its first surface") {
            System.identityHashCode(it) != firstId
        }
        val standIns = onMain { OvtQtSurface.standInCount() } - standInsBefore
        assertTrue("the closed Activity's Qt window got no stand-in surface", standIns >= 1)
    }

    private fun waitForReady(
        what: String,
        which: (MainActivity) -> Boolean,
    ) {
        val deadline = System.nanoTime() + READY_TIMEOUT_MS * 1_000_000L
        while (!onMain { resumedActivity()?.let { which(it) && it.isShellReady && it.qtStarted && qtSurfaces(it) > 0 } ?: false }) {
            if (System.nanoTime() >= deadline) {
                val state =
                    onMain {
                        resumedActivity()?.let {
                            "qtStarted=${it.qtStarted} shellReady=${it.isShellReady} qtSurfaces=${qtSurfaces(it)}"
                        } ?: "none resumed"
                    }
                Log.e(TAG, "OVT: recreation stalled: $what, $state ${OvtQtResume.describe()}")
                error("timed out waiting until $what has a ready QML root ($state)")
            }
            Thread.sleep(20L)
        }
    }

    /** Qt's own surface views in [activity] that have a surface to draw on (UI thread). */
    private fun qtSurfaces(activity: MainActivity): Int = qtSurfacesIn(activity.window.decorView)

    private fun qtSurfacesIn(view: View): Int {
        val own =
            when {
                view.javaClass.name != QT_SURFACE && view.javaClass.name != QT_TEXTURE_VIEW -> 0
                view is SurfaceView -> if (view.holder.surface?.isValid == true) 1 else 0
                view is TextureView -> if (view.isAvailable) 1 else 0
                else -> 0
            }
        return own + if (view is ViewGroup) (0 until view.childCount).sumOf { qtSurfacesIn(view.getChildAt(it)) } else 0
    }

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

    private companion object {
        const val TAG = "OVT"
        const val QT_SURFACE = "org.qtproject.qt.android.QtSurface"
        const val QT_TEXTURE_VIEW = "org.qtproject.qt.android.QtTextureView"
        const val RECREATIONS = 10
        const val WITHHELD_MS = 3_000L // past the window's first createSurface()
        const val READY_TIMEOUT_MS = 60_000L // the first QML load on a cold emulator
    }
}
