// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.content.Context
import android.content.Intent
import android.view.SurfaceView
import android.view.TextureView
import android.view.View
import android.view.ViewGroup
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import androidx.test.runner.lifecycle.ActivityLifecycleCallback
import androidx.test.runner.lifecycle.ActivityLifecycleMonitorRegistry
import androidx.test.runner.lifecycle.Stage
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/**
 * Issue #1687: Qt 6.8.3's QtView.addQtWindow (Qt thread) stores its window and posts a UI runnable that shows it.
 * An Activity destroyed in between detaches its QtView first, which deletes the window, and the runnable's show then
 * reached a deleted window: SIGSEGV on the Qt thread (seen once in three SessionTest runs). A test seam
 * (qt_view_android.cpp, QtViewNative) holds the Qt thread just before addQtWindow; the Activity is finished, and its
 * onDestroy lets the Qt thread go and waits until addQtWindow has run, so the detach always comes before the runnable.
 * The process must survive, and the next MainActivity must reach a ready, drawn root.
 */
@RunWith(AndroidJUnit4::class)
class QtViewWindowRaceTest {
    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val context: Context = instrumentation.targetContext

    @After
    fun finishTheLast() {
        runCatching { QtViewNative.releaseWindowForTest() }
        onMain { resumedActivity()?.finish() ?: Unit }
    }

    @Test
    fun anActivityDestroyedBeforeAddQtWindowsRunnableDoesNotCrash() {
        startCleared()
        waitForReady("the first MainActivity") { true } // Qt and the seam's natives are loaded
        val firstId = onMain { System.identityHashCode(resumedActivity()) }
        QtViewNative.holdNextWindowForTest(QtViewNative.BEFORE_ADD_QT_WINDOW)
        startCleared()
        val deadline = System.nanoTime() + READY_TIMEOUT_MS * 1_000_000L
        while (QtViewNative.windowSeamStateForTest() != QtViewNative.HELD) {
            check(System.nanoTime() < deadline) {
                "the seam never held the Qt thread (state ${QtViewNative.windowSeamStateForTest()})"
            }
            Thread.sleep(POLL_MS)
        }
        var held: MainActivity? = null
        while (held == null) {
            held = onMain { resumedActivity()?.takeIf { System.identityHashCode(it) != firstId } }
            check(held != null || System.nanoTime() < deadline) { "the held window's Activity never resumed" }
            if (held == null) Thread.sleep(POLL_MS)
        }
        val heldActivity = held
        val destroyed = CountDownLatch(1)
        val callback =
            ActivityLifecycleCallback { activity, stage ->
                if (activity === heldActivity && stage == Stage.DESTROYED) destroyed.countDown()
            }
        onMain {
            ActivityLifecycleMonitorRegistry.getInstance().addLifecycleCallback(callback)
            heldActivity.finish()
        }
        val wasDestroyed = destroyed.await(DESTROY_TIMEOUT_MS, TimeUnit.MILLISECONDS)
        assertTrue("the held window's Activity was destroyed", wasDestroyed)
        onMain { ActivityLifecycleMonitorRegistry.getInstance().removeLifecycleCallback(callback) }
        // 3 = onDestroy let the Qt thread go (the race was replayed); 4 = the 5 s cap did (it was not).
        assertEquals("the seam's state", QtViewNative.RELEASED, QtViewNative.windowSeamStateForTest())
        Thread.sleep(SETTLE_MS) // the Qt thread finishes the window's QML, then runs the posted show
        startCleared()
        waitForReady("the MainActivity after one destroyed before addQtWindow's runnable") {
            it !== heldActivity && System.identityHashCode(it) != firstId
        }
    }

    // Reviewer C's case: an Activity destroyed after Qt's createRootWindow but before its embedded window exists. Its
    // QtView never had a window reference, so no delete is queued and nothing is marked doomed; the next launch must
    // still show and draw its own window (a root window at a reused address must not be passed over).
    @Test
    fun anActivityDestroyedBeforeItsEmbeddedWindowExistsLeavesTheNextLaunchDrawing() {
        startCleared()
        waitForReady("the first MainActivity") { true }
        val firstId = onMain { System.identityHashCode(resumedActivity()) }
        val heldActivity = destroyBeforeItsEmbeddedWindow(firstId) {}
        repeat(RELAUNCHES) { n ->
            val before = onMain { resumedActivity()?.let { System.identityHashCode(it) } ?: 0 }
            startCleared()
            waitForReady("relaunch ${n + 1} after an Activity destroyed before its embedded window existed") {
                it !== heldActivity && System.identityHashCode(it) != firstId && System.identityHashCode(it) != before
            }
        }
    }

    /**
     * Issue #1742: in a burst of quick finishes Qt's thread fell behind and made the shell window of an Activity that
     * was already destroyed; that window's render thread could not create its QRhi, and the scene graph error handler
     * (platform.cpp) found no going-away mark and no live owner, and aborted ("Failed to initialize graphics backend
     * for OpenGL", main's emulator smoke on bdd406d). The seam makes such a window's scene graph fail
     * (ShellBridgeNative.failNextSceneGraphForTest, the result of the failure, not its cause); the process must survive,
     * and the next MainActivity must reach a ready, drawn root. Without the live-owner rule the process aborts.
     */
    @Test
    fun aSceneGraphErrorOnTheWindowOfADestroyedActivityIsPassedOver() {
        startCleared()
        waitForReady("the first MainActivity") { true }
        val firstId = onMain { System.identityHashCode(resumedActivity()) }
        val survivedBefore = ShellBridgeNative.forcedSceneGraphErrorsSurvived
        val heldActivity = destroyBeforeItsEmbeddedWindow(firstId) { ShellBridgeNative.failNextSceneGraphForTest = true }
        assertTrue("the seam did not make a window's scene graph fail", !ShellBridgeNative.failNextSceneGraphForTest)
        // The forced error is handled on the Qt thread once it is back in its event loop: wait for it, bounded.
        val deadline = System.nanoTime() + READY_TIMEOUT_MS * 1_000_000L
        while (ShellBridgeNative.forcedSceneGraphErrorsSurvived == survivedBefore) {
            check(System.nanoTime() < deadline) { "the forced scene graph error was not handled" }
            Thread.sleep(POLL_MS)
        }
        assertEquals("forced scene graph errors survived", survivedBefore + 1, ShellBridgeNative.forcedSceneGraphErrorsSurvived)
        val before = onMain { resumedActivity()?.let { System.identityHashCode(it) } ?: 0 }
        startCleared()
        waitForReady("the MainActivity after a scene graph error on a destroyed Activity's window") {
            it !== heldActivity && System.identityHashCode(it) != firstId && System.identityHashCode(it) != before
        }
    }

    /**
     * Issue #1869: the window Qt made for an Activity that was already destroyed stays visible, and nothing hides it.
     * The key focus code took it for a live shell window: a released focus passed to it while the next launch's window
     * was not shown yet, and that window then left the focus to it, so hardware keys went to the orphan and no shortcut
     * fired (SiblingSurfaceTest's Ctrl+H on CI, after this class). With no live Activity, the focus must go to nobody,
     * and the next launch's window must take it without a tap.
     */
    @Test
    fun theWindowOfADestroyedActivityNeverTakesTheKeyFocus() {
        startCleared()
        waitForReady("the first MainActivity") { true }
        val firstId = onMain { System.identityHashCode(resumedActivity()) }
        val heldActivity = destroyBeforeItsEmbeddedWindow(firstId) {}
        // No live Activity now; the orphan is the only visible shell window. Without the #1869 rule it gets the focus.
        val passed = ShellBridgeNative.passKeyFocusForTest()
        assertEquals("a window got the key focus while no live Activity owns one (-1: not run)", 0, passed)
        startCleared()
        waitForReady("the MainActivity after an orphan window") {
            it !== heldActivity && System.identityHashCode(it) != firstId
        }
        val main = onMain { resumedActivity()!! }
        val deadline = System.nanoTime() + FOCUS_TIMEOUT_MS * 1_000_000L
        while (main.shellValueNow("windowActive") != true) {
            check(System.nanoTime() < deadline) { "the new MainActivity's window never got the key focus" }
            Thread.sleep(POLL_MS)
        }
    }

    /**
     * Holds the Qt thread before the next launch's embedded window exists, finishes that Activity and waits until it
     * is destroyed, runs [beforeRelease] and lets the Qt thread go: Qt then makes the window of a destroyed Activity,
     * which never got the going-away mark (its QtView had no window yet). Returns the destroyed Activity.
     */
    private fun destroyBeforeItsEmbeddedWindow(
        firstId: Int,
        beforeRelease: () -> Unit,
    ): MainActivity {
        QtViewNative.holdNextWindowForTest(QtViewNative.BEFORE_CHILD)
        startCleared()
        val deadline = System.nanoTime() + READY_TIMEOUT_MS * 1_000_000L
        while (QtViewNative.windowSeamStateForTest() != QtViewNative.HELD_BEFORE_CHILD) {
            check(System.nanoTime() < deadline) {
                "the seam never held the Qt thread (state ${QtViewNative.windowSeamStateForTest()})"
            }
            Thread.sleep(POLL_MS)
        }
        var held: MainActivity? = null
        while (held == null) {
            held = onMain { resumedActivity()?.takeIf { System.identityHashCode(it) != firstId } }
            check(held != null || System.nanoTime() < deadline) { "the held window's Activity never resumed" }
            if (held == null) Thread.sleep(POLL_MS)
        }
        val heldActivity = held
        val destroyed = CountDownLatch(1)
        val callback =
            ActivityLifecycleCallback { activity, stage ->
                if (activity === heldActivity && stage == Stage.DESTROYED) destroyed.countDown()
            }
        onMain {
            ActivityLifecycleMonitorRegistry.getInstance().addLifecycleCallback(callback)
            heldActivity.finish()
        }
        val wasDestroyed = destroyed.await(DESTROY_TIMEOUT_MS, TimeUnit.MILLISECONDS)
        onMain { ActivityLifecycleMonitorRegistry.getInstance().removeLifecycleCallback(callback) }
        assertTrue("the held window's Activity was destroyed", wasDestroyed)
        Thread.sleep(DETACH_MS) // the destroyed Activity's views are detached
        beforeRelease()
        QtViewNative.releaseWindowForTest()
        assertEquals("the seam's state", QtViewNative.RELEASED, QtViewNative.windowSeamStateForTest())
        Thread.sleep(SETTLE_MS)
        return heldActivity
    }

    private fun startCleared() =
        context.startActivity(
            TestLaunch
                .mainActivity(context)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK),
        )

    private fun waitForReady(
        what: String,
        which: (MainActivity) -> Boolean,
    ) {
        val deadline = System.nanoTime() + READY_TIMEOUT_MS * 1_000_000L
        val ready = { resumedActivity()?.let { which(it) && it.isShellReady && it.qtStarted && drawn(it) } ?: false }
        while (!onMain(ready)) {
            check(System.nanoTime() < deadline) { "timed out waiting until $what has a ready, drawn QML root" }
            Thread.sleep(POLL_MS)
        }
    }

    /** Whether one of Qt's surface views in [activity] has its surface (UI thread). */
    private fun drawn(activity: MainActivity): Boolean = qtSurfacesIn(activity.window.decorView) > 0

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

    private fun <T> onMain(block: () -> T): T {
        var result: Result<T>? = null
        instrumentation.runOnMainSync { result = runCatching(block) }
        return result!!.getOrThrow()
    }

    private companion object {
        const val QT_SURFACE = "org.qtproject.qt.android.QtSurface"
        const val QT_TEXTURE_VIEW = "org.qtproject.qt.android.QtTextureView"
        const val READY_TIMEOUT_MS = 60_000L
        const val DESTROY_TIMEOUT_MS = 10_000L
        const val FOCUS_TIMEOUT_MS = 5_000L
        const val SETTLE_MS = 2_000L
        const val DETACH_MS = 200L
        const val RELAUNCHES = 3
        const val POLL_MS = 10L
    }
}
