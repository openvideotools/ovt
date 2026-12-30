// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.StrictMode
import android.util.Log
import android.view.SurfaceView
import android.view.TextureView
import android.view.View
import android.view.ViewGroup
import androidx.lifecycle.Lifecycle
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import androidx.test.runner.lifecycle.ActivityLifecycleMonitorRegistry
import androidx.test.runner.lifecycle.Stage
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.qtproject.qt.android.OvtQtResume
import org.qtproject.qt.android.OvtQtSurface
import java.io.File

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

    // Issue #1673: with -e ovt.stallHoldMs N (instrumented.sh --stall-dumps, also in CI) a stall is held N ms before
    // the test fails, so that the stacks of every thread of the live process can be taken.
    private val stallHoldMs = InstrumentationRegistry.getArguments().getString("ovt.stallHoldMs")?.toLong() ?: 0L

    @After
    fun finishTheLast() =
        onMain {
            MainActivity.holdNextQtExposesForTest = false
            resumedActivity()?.finish() ?: Unit
        }

    @Test
    fun everyRecreationReachesAReadyQmlRoot() {
        context.startActivity(
            TestLaunch
                .mainActivity(context)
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
            TestLaunch
                .mainActivity(context)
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
            TestLaunch
                .mainActivity(context)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK),
        )
        waitForReady("the MainActivity after one closed before its first surface") {
            System.identityHashCode(it) != firstId
        }
        val standIns = onMain { OvtQtSurface.standInCount() } - standInsBefore
        assertTrue("the closed Activity's Qt window got no stand-in surface", standIns >= 1)
    }

    /**
     * Issue #1739: in a quick recreation the old Activity goes away about 120 ms after its Qt window's QtTextureView
     * delivered a surface, before the window's first frame. When Qt dropped that delivery (the #1386 race), the detach
     * cancels the #1386 check and no #1650 stand-in came (the view had delivered), so Qt's render thread waited for good
     * and the Qt thread behind it (main's emulator smoke, recreation 3). The seam drops the recreated Activity's first
     * delivered surface; that Activity is recreated straight away, and the next one must still reach a ready, drawn
     * root, through a stand-in OvtQtSurface.UNDRAWN_DETACH_CHECK_MS after the detach. Without the late check the
     * next Activity never gets ready and this fails at READY_TIMEOUT_MS (Qt then stays wedged in this process).
     */
    @Test
    fun aRecreationRightAfterADroppedSurfaceDoesNotWedgeQt() {
        context.startActivity(
            TestLaunch
                .mainActivity(context)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK),
        )
        waitForReady("the first MainActivity") { true }
        val dropsBefore = onMain { OvtQtSurface.droppedDeliveredSurfacesForTest() }
        val lateBefore = onMain { OvtQtSurface.undrawnDetachStandIns() }
        val firstId =
            onMain {
                OvtQtSurface.dropNextDeliveredSurfaceForTest = true
                System.identityHashCode(resumedActivity()!!.also { it.recreate() })
            }
        // The recreated Activity's window delivers its surface, which the seam takes; recreate it again at once, before
        // the #1386 check (OvtQtSurface.RECOVERY_DELAY_MS) could hand the surface over again.
        val deadline = System.nanoTime() + READY_TIMEOUT_MS * 1_000_000L
        while (onMain { OvtQtSurface.droppedDeliveredSurfacesForTest() } == dropsBefore) {
            check(System.nanoTime() < deadline) { "timed out waiting until the recreated Activity's window delivers a surface" }
            Thread.sleep(5L)
        }
        val secondId =
            onMain {
                val second = resumedActivity()!!
                check(System.identityHashCode(second) != firstId) { "the dropped surface was not the recreated Activity's" }
                second.recreate()
                System.identityHashCode(second)
            }
        waitForReady("the MainActivity after one whose delivered surface Qt dropped") {
            System.identityHashCode(it) != secondId
        }
        onMain {
            assertTrue("the seam did not drop a delivered surface", !OvtQtSurface.dropNextDeliveredSurfaceForTest)
            val late = OvtQtSurface.undrawnDetachStandIns() - lateBefore
            assertEquals("late stand-ins for an undrawn detached window (#1739)", 1, late)
        }
    }

    /**
     * Issue #1725: Qt 6.8.3 drops a surface handed over before its window's m_surfaceCreated flag is set
     * (QAndroidPlatformWindow::setSurface), and its render thread then waits for good; in CI a stand-in handed over
     * from inside Qt's own createSurface runnable was dropped so, and the Qt thread went silent. The seam drops the
     * closing Activity's first stand-in surface the same way; the window must get a new one after
     * OvtQtSurface.STAND_IN_RETRY_MS (a retry), and the next MainActivity must still reach a ready, drawn root. On a
     * build without the retry the next Activity never gets ready and this fails at READY_TIMEOUT_MS.
     */
    @Test
    fun aDroppedStandInSurfaceIsHandedOverAgain() {
        context.startActivity(
            TestLaunch
                .mainActivity(context)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK)
                .putExtra(QtSurfaceSwitches.EXTRA_DROP_FIRST_SURFACE, true)
                .putExtra(QtSurfaceSwitches.EXTRA_NO_SURFACE_RECOVERY, true),
        )
        val deadline = System.nanoTime() + READY_TIMEOUT_MS * 1_000_000L
        while (!onMain { resumedActivity()?.let { it.qtStarted && it.hasQtView } ?: false }) {
            check(System.nanoTime() < deadline) { "timed out waiting until the first MainActivity started Qt" }
            Thread.sleep(20L)
        }
        Thread.sleep(WITHHELD_MS)
        val standInsBefore = onMain { OvtQtSurface.standInCount() }
        val retriesBefore = onMain { OvtQtSurface.standInRetries() }
        val first =
            onMain {
                OvtQtSurface.dropNextStandInForTest = true
                resumedActivity()!!.also { it.finish() }
            }
        val firstId = System.identityHashCode(first)
        context.startActivity(
            TestLaunch
                .mainActivity(context)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK),
        )
        waitForReady("the MainActivity after one whose stand-in surface Qt dropped") {
            System.identityHashCode(it) != firstId
        }
        onMain {
            assertTrue("the seam did not drop a stand-in surface", !OvtQtSurface.dropNextStandInForTest)
            assertTrue("no stand-in surface after the dropped one", OvtQtSurface.standInCount() - standInsBefore >= 2)
            // One retry is enough for a dropped stand-in; a slow first frame may take a second one.
            val retries = OvtQtSurface.standInRetries() - retriesBefore
            assertTrue("stand-in retries $retries (#1725)", retries in 1..2)
        }
    }

    /**
     * Issue #1652: Home during the launch, before the Qt window's first frame. The test seam holds the window's
     * exposes back until onStop, queues one there while Qt still runs (flagged exposed) and has the Qt thread process
     * it only after super.onStop, so its render thread asks for its first surface with Qt stopped, which Qt 6.8.3
     * refuses: the window can never create its scene graph, and on main Qt aborts ("Failed to initialize graphics
     * backend for OpenGL"). The Activity must rebuild itself instead, once, reach a ready, drawn root, and keep the
     * file it was opened with, opened exactly once.
     */
    @Test
    fun homeBeforeTheFirstFrameRebuildsTheWindow() {
        val vmPolicy = StrictMode.getVmPolicy()
        StrictMode.setVmPolicy(StrictMode.VmPolicy.Builder().build()) // the test's file:// URI
        try {
            onMain { OvtSession.close() }
            val file = File(context.cacheDir, "home_during_launch.y4m").apply { writeBytes(Y4M_ONE_FRAME) }
            val opensBefore = onMain { OvtSession.openCount }
            val rebuildsBefore = MainActivity.sceneGraphRebuilds
            val forcedBefore = MainActivity.forcedSceneGraphLosses
            onMain { MainActivity.holdNextQtExposesForTest = true } // this launch's Qt view only, not its rebuild
            context.startActivity(
                Intent(Intent.ACTION_VIEW)
                    .setClass(context, MainActivity::class.java)
                    .also { TestLaunch.pin(it) }
                    .setDataAndType(Uri.fromFile(file), "application/octet-stream")
                    .addFlags(
                        Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK or
                            Intent.FLAG_GRANT_READ_URI_PERMISSION,
                    ),
            )
            // The QML root is ready and its held window is shown (exposable); the window has drawn nothing (its
            // exposes are held). A state, not a time: a slow machine loads the QML for seconds.
            val deadline = System.nanoTime() + READY_TIMEOUT_MS * 1_000_000L
            while (!onMain { resumedActivity()?.let { it.qtStarted && it.isShellReady } ?: false } ||
                !ShellBridgeNative.heldWindowReadyForTest()
            ) {
                check(System.nanoTime() < deadline) { "timed out waiting until the launched MainActivity was ready" }
                Thread.sleep(20L)
            }
            val first = onMain { resumedActivity()!! }
            val firstId = System.identityHashCode(first)
            context.startActivity(
                Intent(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_HOME).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK),
            )
            // Home pauses at once but stops only once the launcher is drawn, which can take seconds on an emulator: the
            // seam releases the expose from onStop, so the Activity must really be stopped before it is brought back.
            waitUntilStopped(first)
            Thread.sleep(BACKGROUND_MS)
            // The seam must have done what it is for: the expose queued flagged exposed while Qt ran, processed only
            // after super.onStop. 2 = the 5 s cap released the Qt thread (Qt may still have run), 3 = queued not
            // flagged exposed, 4 = no held window or not armed, 5 = Qt not Suspended after super.onStop, 6 = not
            // processed within 2 s, 7 = the window was not shown within 3 s of onStop: each means the test tested
            // nothing.
            assertEquals(
                "the test seam's held expose (see shell_bridge_android.cpp HeldExposeOutcome)",
                ShellBridgeNative.HELD_EXPOSE_AFTER_STOP,
                ShellBridgeNative.heldExposeOutcomeForTest(),
            )
            context.startActivity(TestLaunch.mainActivity(context).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
            waitForReady("the MainActivity rebuilt after Home during its launch") {
                System.identityHashCode(it) != firstId
            }
            assertEquals("rebuilds for a lost scene graph", rebuildsBefore + 1, MainActivity.sceneGraphRebuilds)
            assertEquals(
                "rebuilds asked by the Activity whose expose the seam replayed",
                forcedBefore + 1,
                MainActivity.forcedSceneGraphLosses,
            )
            Thread.sleep(SETTLE_MS) // a second open, if any, would land by now
            onMain {
                assertEquals("the launch file was not opened exactly once", opensBefore + 1, OvtSession.openCount)
                assertEquals("home_during_launch.y4m", OvtSession.current?.displayName)
            }
        } finally {
            onMain { OvtSession.close() }
            StrictMode.setVmPolicy(vmPolicy)
        }
    }

    /**
     * Issue #1652 on the Fold (#1561's relaunch run): a second MainActivity started with CLEAR_TASK attaches its Qt
     * window while the first one finishes. The first one's onStop suspends Qt, process-wide, until the #1464 restore
     * puts it back to Active; the second one's render thread, asking for its first surface in that moment, gets none,
     * and on main Qt aborts. The window that lost its scene graph belongs to an Activity that never stopped. The seam
     * holds the second window's exposes and replays one in the first Activity's onStop, before the restore; the second
     * Activity puts its first draw off until its window is shown, and Android stops the first one only after that draw
     * (MainActivity.gateFirstDrawForTest), so a slow QML load cannot make the stop come too early. The second
     * Activity must rebuild itself, once, reach a ready, drawn root, and keep the file the second launch opened,
     * opened exactly once.
     */
    @Test
    fun aRelaunchWhoseOldActivityStopsRebuildsTheNewWindow() {
        val vmPolicy = StrictMode.getVmPolicy()
        StrictMode.setVmPolicy(StrictMode.VmPolicy.Builder().build()) // the test's file:// URI
        try {
            onMain { OvtSession.close() }
            context.startActivity(
                TestLaunch
                    .mainActivity(context)
                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK),
            )
            waitForReady("the first MainActivity") { true }
            val first = onMain { resumedActivity()!! }
            val firstId = System.identityHashCode(first)
            val file = File(context.cacheDir, "relaunch_during_stop.y4m").apply { writeBytes(Y4M_ONE_FRAME) }
            val opensBefore = onMain { OvtSession.openCount }
            val rebuildsBefore = MainActivity.sceneGraphRebuilds
            val forcedBefore = MainActivity.forcedSceneGraphLosses
            // The second launch opens a file: the rebuilt Activity must keep it (opened once, by the second launch).
            onMain { MainActivity.holdNextQtExposesForTest = true } // the second Activity's Qt view only
            context.startActivity(
                Intent(Intent.ACTION_VIEW)
                    .setClass(context, MainActivity::class.java)
                    .also { TestLaunch.pin(it) }
                    .setDataAndType(Uri.fromFile(file), "application/octet-stream")
                    .addFlags(
                        Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK or
                            Intent.FLAG_GRANT_READ_URI_PERMISSION,
                    ),
            )
            val deadline = System.nanoTime() + READY_TIMEOUT_MS * 1_000_000L
            while (onMain { first.lifecycle.currentState != Lifecycle.State.DESTROYED }) {
                check(System.nanoTime() < deadline) { "timed out waiting until the first MainActivity was destroyed" }
                Thread.sleep(20L)
            }
            // The first Activity's onStop replayed the second one's expose with Qt stopped (see the Home test).
            assertEquals(
                "the test seam's held expose (see shell_bridge_android.cpp HeldExposeOutcome)",
                ShellBridgeNative.HELD_EXPOSE_AFTER_STOP,
                ShellBridgeNative.heldExposeOutcomeForTest(),
            )
            waitForReady("the second MainActivity, rebuilt") {
                System.identityHashCode(it) != firstId && MainActivity.sceneGraphRebuilds > rebuildsBefore
            }
            assertEquals("rebuilds for a lost scene graph", rebuildsBefore + 1, MainActivity.sceneGraphRebuilds)
            assertEquals(
                "rebuilds asked by the Activity whose expose the seam replayed",
                forcedBefore + 1,
                MainActivity.forcedSceneGraphLosses,
            )
            Thread.sleep(SETTLE_MS) // a second open, if any, would land by now
            onMain {
                assertEquals(
                    "the second launch's file was not opened exactly once",
                    opensBefore + 1,
                    OvtSession.openCount,
                )
                assertEquals("relaunch_during_stop.y4m", OvtSession.current?.displayName)
            }
        } finally {
            onMain { OvtSession.close() }
            StrictMode.setVmPolicy(vmPolicy)
        }
    }

    /**
     * Issue #1720 (CI run 51986287884): a new MainActivity's window asked for its first surface while Qt ran and no
     * Activity had stopped, but another thread held Qt's process-wide deadlock protector (the UI thread does during an
     * IME call that Qt forwards to its thread). Qt 6.8.3 then gives the window no surface, QRhi creation fails, and
     * the window can never draw; with nothing stopped the #1652 rule left it fatal ("Failed to initialize graphics
     * backend for OpenGL"). The seam holds the window's exposes, then replays one while it holds the protector. The
     * Activity must rebuild itself once, with no stop (MainActivity.unstoppedSceneGraphRebuilds), and reach a ready,
     * drawn root.
     */
    @Test
    fun aWindowThatGetsNoFirstSurfaceWithNothingStoppedRebuildsOnce() {
        onMain { OvtSession.close() }
        waitUntilNoMainActivity() // an older Activity stopping after this view exists would make it the #1652 case
        val rebuildsBefore = MainActivity.sceneGraphRebuilds
        val unstoppedBefore = MainActivity.unstoppedSceneGraphRebuilds
        onMain { MainActivity.holdNextQtExposesForTest = true } // this launch's Qt view only, not its rebuild
        context.startActivity(TestLaunch.mainActivity(context).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
        val deadline = System.nanoTime() + READY_TIMEOUT_MS * 1_000_000L
        while (!onMain { resumedActivity()?.let { it.qtStarted && it.isShellReady } ?: false } ||
            !ShellBridgeNative.heldWindowReadyForTest()
        ) {
            check(System.nanoTime() < deadline) { "timed out waiting until the launched MainActivity was ready" }
            Thread.sleep(20L)
        }
        val firstId = System.identityHashCode(onMain { resumedActivity()!! })
        assertTrue(
            "the seam's replayed expose did not lose its first surface (no scene graph error within 3 s)",
            ShellBridgeNative.replayHeldExposeWithoutSurfaceForTest(),
        )
        waitForReady("the MainActivity rebuilt after its window got no first surface") {
            System.identityHashCode(it) != firstId
        }
        assertEquals("rebuilds for a lost scene graph", rebuildsBefore + 1, MainActivity.sceneGraphRebuilds)
        assertEquals(
            "rebuilds with no Activity stopped (#1720)",
            unstoppedBefore + 1,
            MainActivity.unstoppedSceneGraphRebuilds,
        )
    }

    private fun waitUntilNoMainActivity() {
        val deadline = System.nanoTime() + READY_TIMEOUT_MS * 1_000_000L
        val live = Stage.values().filter { it != Stage.DESTROYED }
        while (onMain {
                live.any { stage ->
                    ActivityLifecycleMonitorRegistry
                        .getInstance()
                        .getActivitiesInStage(stage)
                        .any { it is MainActivity }
                }
            }
        ) {
            check(System.nanoTime() < deadline) { "timed out waiting until no MainActivity was left" }
            Thread.sleep(20L)
        }
    }

    private fun waitUntilStopped(activity: MainActivity) {
        val deadline = System.nanoTime() + READY_TIMEOUT_MS * 1_000_000L
        while (onMain { activity.lifecycle.currentState != Lifecycle.State.CREATED }) {
            check(System.nanoTime() < deadline) {
                "timed out waiting until Home stopped MainActivity (${onMain { activity.lifecycle.currentState }})"
            }
            Thread.sleep(20L)
        }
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
                if (stallHoldMs > 0) {
                    Log.e(TAG, "OVT: stall: holding $stallHoldMs ms for a thread dump (#1673)")
                    Thread.sleep(stallHoldMs)
                }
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
        const val BACKGROUND_MS = 1_000L // in the background, as a user who pressed Home
        const val SETTLE_MS = 2_000L

        /** A one-frame 16×16 4:2:0 Y4M stream (as SessionTest's), enough for the container sniffer to open. */
        val Y4M_ONE_FRAME: ByteArray =
            "YUV4MPEG2 W16 H16 F25:1 Ip A1:1 C420jpeg\nFRAME\n".toByteArray(Charsets.US_ASCII) +
                ByteArray(16 * 16 * 3 / 2)
    }
}
