// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.app.UiAutomation
import android.graphics.Rect
import android.os.SystemClock
import android.util.Log
import android.view.Choreographer
import android.view.InputDevice
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import androidx.core.graphics.Insets
import androidx.test.core.app.ActivityScenario
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import androidx.test.runner.lifecycle.ActivityLifecycleCallback
import androidx.test.runner.lifecycle.ActivityLifecycleMonitorRegistry
import androidx.test.runner.lifecycle.Stage
import leakcanary.GcTrigger
import leakcanary.ObjectWatcher
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import kotlin.math.abs

/**
 * WI-A.400 (§10.11, §11.5.5): the HDR sibling follows the picture area and its window survives rotation and recreation
 * without a leaked reference. Command and record: docs/acceptance/wi/WI-A.400.md.
 *
 * AT2 "LeakCanary clean": LeakCanary's [ObjectWatcher] (its full install needs resources only the test APK has) watches
 * each destroyed MainActivity and its HdrSurfaceView; after each test, a relaunch (#1646) and a forced GC none may be
 * reachable. [SurfaceStats] covers the native ANativeWindow references, which LeakCanary cannot see.
 */
@RunWith(AndroidJUnit4::class)
class HdrSurfaceGeometryTest {
    private val watcher = ObjectWatcher(clock = { SystemClock.uptimeMillis() }, checkRetainedExecutor = { it.run() })
    private var activitiesWatched = 0 // destroyed MainActivity instances (UI thread)
    private var viewsWatched = 0 // their HdrSurfaceViews
    private val watchDestroyed =
        ActivityLifecycleCallback { activity, stage ->
            if (stage == Stage.DESTROYED && activity is MainActivity) {
                watcher.expectWeaklyReachable(activity, "destroyed MainActivity")
                ++activitiesWatched
                watcher.expectWeaklyReachable(activity.hdrSurfaceView, "its HdrSurfaceView")
                ++viewsWatched
            }
        }

    @Before
    fun watchDestroyedActivities() {
        FirstQtActivity.ensureClosed() // Qt's QtClipboardManager keeps the first Activity for good (#1622, #1647)
        ActivityLifecycleMonitorRegistry.getInstance().addLifecycleCallback(watchDestroyed)
    }

    @After
    fun noDestroyedActivityIsRetained() {
        ActivityLifecycleMonitorRegistry.getInstance().removeLifecycleCallback(watchDestroyed)
        // #1646: Qt frees the last closed Activity only once it runs again; check while a new, unwatched one is ready.
        ActivityScenario.launch(MainActivity::class.java).use { scenario ->
            val next = activityOf(scenario)
            waitUntil("a new shell is ready", SHELL_TIMEOUT_MS) { onMain { next.isShellReady && next.qtStarted } }
            // Qt drops its holders on its own thread, which a busy machine delays: GC until clear, LEAK_WAIT_MS at most.
            val deadline = SystemClock.uptimeMillis() + LEAK_WAIT_MS
            var rounds = 0
            while (watcher.retainedObjectCount > 0 && SystemClock.uptimeMillis() < deadline) GcTrigger.Default.runGc().also { ++rounds }
            val retained = watcher.retainedObjectCount
            Log.i("OVT", "OVT: leak check activities=$activitiesWatched views=$viewsWatched retained=$retained gc=$rounds")
            assertTrue("no MainActivity was watched: the check checked nothing", activitiesWatched > 0)
            assertTrue("no HdrSurfaceView was watched: the check checked nothing", viewsWatched > 0)
            assertEquals("still reachable after GC: ${watcher.retainedObjects}", 0, retained)
        }
    }

    private val instrumentation = InstrumentationRegistry.getInstrumentation()

    // AT1: during a splitter drag the surface equals the reported area within 1 px on every frame; per #849 a frame may
    // show the area reported one frame earlier (Qt renders on its own thread), and the last frame the final area.
    @Test
    fun surfaceFollowsThePanelOnEveryFrameDuringASplitterDrag() {
        ActivityScenario.launch(MainActivity::class.java).use { scenario ->
            val activity = activityOf(scenario)
            val start = waitForVisibleSibling(activity)
            val frames = mutableListOf<Frame>()
            val recorder = FrameRecorder(activity, frames)
            onMain { Choreographer.getInstance().postFrameCallback(recorder) }
            try {
                if (!dragSplitter(activity, start, frames)) {
                    // #862: injected drags do not move the SplitView on the emulator (they do on the desktop), or, on a
                    // phone, move it once to its limit; the Qt view then narrows one step per frame, as free-form
                    // resizing does (§11.5.3), for the per-frame check.
                    Log.w(TAG, "the splitter gave fewer than $MIN_AREAS areas; resizing the Qt view per frame instead")
                    resizeQtViewPerFrame(activity)
                }
                SystemClock.sleep(SETTLE_MS)
            } finally {
                onMain { recorder.stop() }
            }

            val reports = frames.mapNotNull { it.report }.distinct()
            assertTrue("the drag resized the picture area (${reports.size} distinct areas)", reports.size >= MIN_AREAS)
            for (i in LATENCY_FRAMES until frames.size) {
                val frame = frames[i]
                if (!frame.laidOut) continue
                val allowed = (i - LATENCY_FRAMES until i).mapNotNull { frames[it].report }
                assertTrue(
                    "frame $i: surface ${frame.bounds} matches none of the areas $allowed reported before it",
                    allowed.any { near(frame.bounds, it.toRect()) },
                )
            }
            val last = frames.last()
            assertTrue(
                "final surface ${last.bounds} vs final area ${last.report}",
                last.report != null && near(last.bounds, last.report.toRect()),
            )
        }
    }

    // AT2, rotation (handled by the Activity, so the Surface may only resize): one window reference, a ready surface and
    // no failed initialisation (per #849).
    @Test
    fun rotationKeepsExactlyOneWindowAndAReadySurface() {
        ActivityScenario.launch(MainActivity::class.java).use { scenario ->
            val activity = activityOf(scenario)
            waitForVisibleSibling(activity)
            waitUntil("the native surface is ready") { stats().ready }
            val before = stats()
            val orientation = onMain { activity.resources.configuration.orientation }
            val rotation = onMain { activity.hdrSurfaceView.display.rotation }
            try {
                // The display itself: API 36 ignores requestedOrientation on large screens.
                assertTrue("rotate the display", instrumentation.uiAutomation.setRotation((rotation + 1) % 4))
                waitUntil("the configuration change completed") {
                    onMain { activity.resources.configuration.orientation } != orientation
                }
                val turned = waitForStableReport(activity)
                if (turned.visible) {
                    waitUntil("the surface was resized or recreated and is ready") {
                        val now = stats()
                        now.ready && (now.resizes > before.resizes || now.inits > before.inits)
                    }
                    assertOneWindow(stats(), before)
                    assertSurfaceMatchesReport(activity)
                } else { // a GONE sibling has no surface to resize: its window is checked after rotating back
                    // TODO(#1616): drop this branch once a phone in landscape gives the Picture panel room.
                    val sw = onMain { activity.resources.configuration.smallestScreenWidthDp }
                    assertTrue("hidden only on a phone (sw $sw dp)", sw < 600)
                    assertTrue("hidden", onMain { activity.hdrSurfaceView.run { !pictureVisible && visibility == View.GONE } })
                    assertTrue("hidden natively", !stats().visible)
                    assertTrue("hidden for want of room: $turned", turned.width == 0 || turned.height == 0)
                    stats().let { assertTrue("at most one window, balanced: $it", it.held <= 1 && it.acquired - it.released == it.held) }
                    assertEquals("no failed initialisation", before.failures, stats().failures)
                }
                assertTrue("still the same Activity (no recreation)", resumedMainActivity() === activity)
                assertTrue("rotate back", instrumentation.uiAutomation.setRotation(rotation))
                waitUntil("the configuration change back completed") {
                    onMain { activity.resources.configuration.orientation } == orientation
                }
                waitForVisibleSibling(activity)
                waitUntil("the surface is ready again") { stats().ready }
                assertOneWindow(stats(), before)
                assertSurfaceMatchesReport(activity)
            } finally {
                instrumentation.uiAutomation.setRotation(UiAutomation.ROTATION_UNFREEZE)
            }
        }
        waitUntil("the window is released after the Activity finished") { stats().held == 0L }
        assertEquals(0L, stats().let { it.acquired - it.released })
    }

    // Acceptance test 2, recreation ("Don't keep activities", unhandled configurations): the surface is recreated,
    // init() succeeds on the new window and the previous window's reference has been released.
    @Test
    fun recreationReleasesThePreviousWindowAndInitialisesTheNewOne() {
        ActivityScenario.launch(MainActivity::class.java).use { scenario ->
            val first = activityOf(scenario)
            waitForVisibleSibling(first)
            waitUntil("the native surface is ready") { stats().ready }
            val before = stats()
            scenario.recreate()
            var second: MainActivity? = null
            waitUntil("a new MainActivity is resumed", SHELL_TIMEOUT_MS) {
                second = resumedMainActivity()
                second != null && second !== first
            }
            waitForVisibleSibling(second!!)
            waitUntil("the new surface is initialised") { stats().let { it.ready && it.inits > before.inits } }
            val after = stats()
            assertOneWindow(after, before)
            assertTrue("the old window was released (${before.released} -> ${after.released})", after.released > before.released)
            assertTrue("a new window was taken (${before.acquired} -> ${after.acquired})", after.acquired > before.acquired)
            assertSurfaceMatchesReport(second!!)
            assertTrue("the new owner's picture is visible to native code (#854 review)", after.visible)
        }
        waitUntil("the window is released after the Activity finished") { stats().held == 0L }
        assertEquals(0L, stats().let { it.acquired - it.released })
    }

    // #1713: a window that never dispatches insets still shows the picture, after MainActivity.INSETS_FALLBACK_MS.
    @Test
    fun aWindowWithoutInsetsStillShowsThePicture() {
        MainActivity.dropInsetsForTest = true
        try {
            ActivityScenario.launch(MainActivity::class.java).use { scenario ->
                val activity = activityOf(scenario)
                waitUntil("the QML root is READY", SHELL_TIMEOUT_MS) { activity.isShellReady }
                waitUntil("the picture is shown without insets", SHELL_TIMEOUT_MS) {
                    activity.reportedPictureGeometry?.visible == true
                }
                assertEquals("no insets reached the root", Insets.NONE, onMain { activity.shellGeometryForTest().shellInsets })
                assertSurfaceMatchesReport(activity)
            }
        } finally {
            MainActivity.dropInsetsForTest = false
        }
    }

    // #1626 re-attaches the sibling with its layout params when the display's HDR capability changes (MainActivity
    // reevaluateDisplay): the re-attached surface keeps the picture area and is ready again.
    @Test
    fun reattachingTheSiblingKeepsItsPictureArea() {
        ActivityScenario.launch(MainActivity::class.java).use { scenario ->
            val activity = activityOf(scenario)
            waitForVisibleSibling(activity)
            val report = waitForStableReport(activity) // the restored layout may still be settling (Mini, tablet)
            assertSurfaceMatchesReport(activity)
            val view = activity.hdrSurfaceView
            val (area, params) = onMain { Rect(view.appliedRect) to view.layoutParams }
            val before = stats()
            onMain {
                val host = view.parent as ViewGroup
                host.removeView(view)
                host.addView(view, 0, params)
            }
            waitUntil("the re-attached surface is ready") { stats().ready }
            assertEquals("the settled report is unchanged", report, waitForStableReport(activity)) // CI: Qt relays out
            assertSurfaceMatchesReport(activity)
            assertEquals("the applied area (report ${activity.reportedPictureGeometry})", area, onMain { Rect(view.appliedRect) })
            assertTrue("the same layout params", onMain { view.layoutParams === params })
            assertOneWindow(stats(), before)
        }
    }

    // ---- helpers ------------------------------------------------------------------------------------------------

    /** One Choreographer frame: the area reported by then and the surface's bounds as laid out (window pixels). */
    private data class Frame(
        val report: PictureGeometry?,
        val bounds: Rect,
        val laidOut: Boolean,
    )

    private class FrameRecorder(
        private val activity: MainActivity,
        private val frames: MutableList<Frame>,
    ) : Choreographer.FrameCallback {
        private var running = true

        override fun doFrame(frameTimeNanos: Long) {
            if (!running) return
            val view = activity.hdrSurfaceView
            val origin = view.qtOrigin
            val bounds =
                Rect(view.left, view.top, view.right, view.bottom).apply {
                    offset(-(origin?.left ?: 0), -(origin?.top ?: 0))
                }
            frames.add(Frame(activity.reportedPictureGeometry, bounds, view.isLaidOut && view.pictureVisible))
            Choreographer.getInstance().postFrameCallback(this)
        }

        fun stop() {
            running = false
        }
    }

    private fun PictureGeometry.toRect() = Rect(x, y, x + width, y + height)

    private fun near(
        a: Rect,
        b: Rect,
    ) = abs(a.left - b.left) <= TOLERANCE_PX &&
        abs(a.top - b.top) <= TOLERANCE_PX &&
        abs(a.right - b.right) <= TOLERANCE_PX &&
        abs(a.bottom - b.bottom) <= TOLERANCE_PX

    /**
     * Drags the handle beside the picture area (right, left, else below) until [frames] hold [MIN_AREAS] areas: both
     * handle centres (a QML unit is a pixel or a dp, by Qt build), mouse then finger, one move per frame.
     */
    private fun dragSplitter(
        activity: MainActivity,
        area: PictureGeometry,
        frames: List<Frame>,
    ): Boolean {
        val density = activity.resources.displayMetrics.density
        val offsets = listOf(1 + HANDLE_UNITS / 2, (1 + HANDLE_UNITS / 2) * density.toInt()).distinct()
        for (source in listOf(InputDevice.SOURCE_MOUSE, InputDevice.SOURCE_TOUCHSCREEN)) {
            for (offset in offsets) {
                drag(activity, activity.reportedPictureGeometry ?: area, offset, source)
                SystemClock.sleep(SETTLE_MS)
                if (onMain { frames.mapNotNull { it.report }.distinct().size } >= MIN_AREAS) return true
            }
        }
        return false
    }

    /** Narrows the QtQuickView by [DRAG_PX] in [DRAG_STEPS] steps, one per report, then gives it its width back. */
    private fun resizeQtViewPerFrame(activity: MainActivity) {
        val view = onMain { activity.hdrSurfaceView.qtOrigin!! }
        val full = onMain { view.width }
        for (step in 1..DRAG_STEPS) {
            val before = activity.reportedPictureGeometry
            onMain { view.layoutParams = view.layoutParams.apply { width = full - DRAG_PX * step / DRAG_STEPS } }
            // The next step waits for this one's report, not for a fixed time: a loaded machine renders fewer frames.
            val deadline = SystemClock.uptimeMillis() + STEP_TIMEOUT_MS
            while (activity.reportedPictureGeometry == before && SystemClock.uptimeMillis() < deadline) SystemClock.sleep(POLL_MS)
        }
        SystemClock.sleep(SETTLE_MS)
        onMain { view.layoutParams = view.layoutParams.apply { width = ViewGroup.LayoutParams.MATCH_PARENT } }
    }

    private fun drag(
        activity: MainActivity,
        area: PictureGeometry,
        offset: Int,
        source: Int,
    ) {
        val (rootWidth, rootHeight, originX, originY) =
            onMain {
                val origin = activity.hdrSurfaceView.qtOrigin!!
                val location = IntArray(2)
                origin.getLocationOnScreen(location)
                listOf(origin.width, origin.height, location[0], location[1])
            }
        val midY = area.y + area.height / 2
        val (fromX, fromY, dx, dy) =
            when {
                area.x + area.width + 2 * offset < rootWidth -> listOf(area.x + area.width + offset, midY, -DRAG_PX, 0)
                area.x > 2 * offset -> listOf(area.x - offset, midY, DRAG_PX, 0)
                else -> listOf(area.x + area.width / 2, area.y + area.height + offset, 0, -DRAG_PX)
            }
        assertTrue("a splitter handle inside the window", fromX in 0 until rootWidth && fromY in 0 until rootHeight)
        Log.i(TAG, "drag from $fromX,$fromY by $dx,$dy (source $source) next to $area")
        val downTime = SystemClock.uptimeMillis()
        inject(downTime, MotionEvent.ACTION_DOWN, originX + fromX, originY + fromY, source)
        for (step in 1..DRAG_STEPS) {
            SystemClock.sleep(FRAME_MS)
            inject(
                downTime,
                MotionEvent.ACTION_MOVE,
                originX + fromX + dx * step / DRAG_STEPS,
                originY + fromY + dy * step / DRAG_STEPS,
                source,
            )
        }
        inject(downTime, MotionEvent.ACTION_UP, originX + fromX + dx, originY + fromY + dy, source)
    }

    /** One pointer event; a mouse carries the primary button while it is down. */
    private fun inject(
        downTime: Long,
        action: Int,
        x: Int,
        y: Int,
        source: Int,
    ) {
        val mouse = source == InputDevice.SOURCE_MOUSE
        val properties =
            MotionEvent.PointerProperties().apply {
                id = 0
                toolType = if (mouse) MotionEvent.TOOL_TYPE_MOUSE else MotionEvent.TOOL_TYPE_FINGER
            }
        val coords =
            MotionEvent.PointerCoords().apply {
                this.x = x.toFloat()
                this.y = y.toFloat()
                pressure = 1f
                size = 1f
            }
        val buttons = if (mouse && action != MotionEvent.ACTION_UP) MotionEvent.BUTTON_PRIMARY else 0
        val event =
            MotionEvent.obtain(
                downTime,
                SystemClock.uptimeMillis(),
                action,
                1,
                arrayOf(properties),
                arrayOf(coords),
                0,
                buttons,
                1f,
                1f,
                0,
                0,
                source,
                0,
            )
        try {
            assertTrue("inject $action at $x,$y", instrumentation.uiAutomation.injectInputEvent(event, true))
        } finally {
            event.recycle()
        }
    }

    // WI-A.401b part 2, Reviewer D's C2: surfaceDestroyed while the NATIVE path holds the window (forced HDR10 types,
    // so the SDR emulator takes it too) lets go of everything before the window reference goes: no EGL surface, no
    // VideoSurface, and every acquired reference released.
    @Test
    fun destroyingTheActivityWithANativeSurfaceReleasesEverything() {
        onMain { OvtNativeTest.forceHdrTypes(intArrayOf(DisplayCaps.HDR_TYPE_HDR10)) }
        try {
            ActivityScenario.launch(MainActivity::class.java).use { scenario ->
                val activity = activityOf(scenario)
                waitForVisibleSibling(activity)
                waitUntil("the native surface is ready") { stats().ready }
                val state = HdrSurfaceState.read()
                assertEquals("the NATIVE producer holds the window: $state", "native", state.producer)
                assertTrue("a VideoSurface draws: $state", state.video)
            }
            val end = stats()
            assertEquals("no window held after destroy: $end", 0L, end.held)
            assertEquals("acquired - released: $end", 0L, end.acquired - end.released)
            HdrSurfaceState.read().let {
                assertEquals("no producer: $it", "none", it.producer)
                assertTrue("no EGL surface and no VideoSurface: $it", !it.eglSurface && !it.video)
            }
        } finally {
            onMain {
                OvtNativeTest.forceHdrTypes(null)
                OvtNativeTest.resetHdr()
            }
        }
    }

    private fun waitForVisibleSibling(activity: MainActivity): PictureGeometry {
        waitUntil("the QML root is READY", SHELL_TIMEOUT_MS) { activity.isShellReady }
        // The insets written at READY reach the root late on a slow emulator and then move the picture area (#1713).
        waitUntil("the QML root has the window's insets", SHELL_TIMEOUT_MS) {
            onMain { activity.shellGeometryForTest().let { it.shellInsets == it.windowInsets } }
        }
        // Inside the Qt view: a relaunch first lays the root out in pixels until Qt fits it (#1272); a drag aimed at that
        // layout lands on other controls. A fit that never comes still fails here.
        waitUntil("the QML root reports a visible picture area inside its window", SHELL_TIMEOUT_MS) {
            val g = activity.reportedPictureGeometry
            g?.visible == true &&
                onMain {
                    val qt = activity.hdrSurfaceView.qtOrigin
                    val window = Rect(0, 0, (qt?.width ?: 0) + TOLERANCE_PX, (qt?.height ?: 0) + TOLERANCE_PX)
                    activity.hdrSurfaceView.pictureVisible && window.contains(g.toRect())
                }
        }
        return activity.reportedPictureGeometry!!
    }

    /** The surface's laid-out bounds equal the last reported area within 1 px (the frame after the report). */
    private fun assertSurfaceMatchesReport(activity: MainActivity) {
        var last = ""
        waitUntil("the surface bounds equal the reported area", detail = { last }) {
            onMain {
                val view = activity.hdrSurfaceView
                val origin = view.qtOrigin
                val report = activity.reportedPictureGeometry ?: return@onMain false
                val bounds =
                    Rect(view.left, view.top, view.right, view.bottom).apply {
                        offset(-(origin?.left ?: 0), -(origin?.top ?: 0))
                    }
                last = "surface $bounds, report $report, Qt view ${origin?.width}x${origin?.height}"
                view.isLaidOut && near(bounds, report.toRect())
            }
        }
    }

    /** Waits until the report has not changed for [SETTLE_MS] and returns it. */
    private fun waitForStableReport(activity: MainActivity): PictureGeometry {
        var seen = activity.reportedPictureGeometry
        val start = SystemClock.uptimeMillis()
        var since = start
        Log.i("OVT", "OVT: stable-report wait: $seen at 0 ms")
        waitUntil("the reported area is stable", SHELL_TIMEOUT_MS) {
            val now = activity.reportedPictureGeometry
            if (now != seen) {
                seen = now
                since = SystemClock.uptimeMillis()
                Log.i("OVT", "OVT: stable-report wait: $now at ${since - start} ms")
            }
            SystemClock.uptimeMillis() - since >= SETTLE_MS
        }
        return seen!!
    }

    private fun assertOneWindow(
        now: SurfaceStats,
        before: SurfaceStats,
    ) {
        assertEquals("window references held: $now", 1L, now.held)
        assertEquals("acquired - released: $now", 1L, now.acquired - now.released)
        assertEquals("no failed initialisation: $now", before.failures, now.failures)
        assertTrue("ready: $now", now.ready)
    }

    private fun stats(): SurfaceStats = SurfaceStats.read() ?: throw AssertionError("surfaceStats() returned null")

    private fun activityOf(scenario: ActivityScenario<MainActivity>): MainActivity {
        var activity: MainActivity? = null
        scenario.onActivity { activity = it }
        return activity!!
    }

    private fun resumedMainActivity(): MainActivity? =
        onMain {
            ActivityLifecycleMonitorRegistry
                .getInstance()
                .getActivitiesInStage(Stage.RESUMED)
                .filterIsInstance<MainActivity>()
                .firstOrNull()
        }

    private fun <T> onMain(block: () -> T): T {
        var result: Result<T>? = null
        instrumentation.runOnMainSync { result = runCatching(block) }
        return result!!.getOrThrow()
    }

    private fun waitUntil(
        what: String,
        timeoutMs: Long = TIMEOUT_MS,
        detail: () -> String = { "" },
        condition: () -> Boolean,
    ) {
        val deadline = SystemClock.uptimeMillis() + timeoutMs
        while (!condition()) {
            if (SystemClock.uptimeMillis() > deadline) throw AssertionError("timed out waiting until $what ${detail()}")
            SystemClock.sleep(POLL_MS)
        }
    }

    private companion object {
        const val TIMEOUT_MS = 10_000L
        const val LEAK_WAIT_MS = 10_000L // LeakCanary waits 5 s before it calls an object retained
        const val SHELL_TIMEOUT_MS = 60_000L // the first QML load on a cold emulator
        const val POLL_MS = 20L
        const val SETTLE_MS = 500L
        const val FRAME_MS = 16L
        const val STEP_TIMEOUT_MS = 2_000L // one resize step's report
        const val DRAG_STEPS = 40
        const val DRAG_PX = 240
        const val HANDLE_UNITS = 12 // DockWorkspace.handleSize on Android (§11.2.2: 12 dip touch area)
        const val TAG = "OVT"
        const val TOLERANCE_PX = 1 // acceptance test 1
        const val LATENCY_FRAMES = 2 // the frame of the report and the frame after it
        const val MIN_AREAS = 5
    }
}
