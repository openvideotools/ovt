// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.app.Activity
import android.app.Instrumentation
import android.app.UiModeManager
import android.content.Context
import android.content.Intent
import android.os.Build
import android.os.SystemClock
import android.view.MotionEvent
import androidx.core.graphics.Insets
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import androidx.test.runner.lifecycle.ActivityLifecycleMonitorRegistry
import androidx.test.runner.lifecycle.Stage
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Assume.assumeTrue
import org.junit.Test
import org.junit.runner.RunWith

/**
 * Instrumentation test of the WI-A.451 tap fix, and of the system bar icons over the root's inset area (#1864): the Qt view covers the whole window from its origin and the QML root,
 * not the view's parent, pads the UI by the system-bar insets.
 *
 * Qt 6.8.3 maps a touch point with `QWindow::mapToGlobal(QPointF(x, y))` (androidjniinput.cpp touchAdd), adding the
 * window's position in device-independent pixels to a position in device pixels. #1182 moved the Qt view down by the
 * status-bar inset through the host's padding, so on the Pixel Fold (device pixel ratio 2.625) every tap landed 26 dp
 * above the finger. This test fails if the view is moved or padded again. Run from `android/` with
 * `./gradlew :app:connectedFossDebugAndroidTest -Pandroid.testInstrumentationRunnerArguments.class=org.openvideotools.studio.WindowInsetsTest`
 * on the x86_64 API 36 emulator (`-gpu host`) or a device; CI compiles it (compileFossDebugAndroidTestKotlin).
 */
@RunWith(AndroidJUnit4::class)
class WindowInsetsTest {
    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val context: Context = instrumentation.targetContext

    @Test
    fun qtViewIsFullWindowAndTheShellPadsByTheInsets() {
        context.startActivity(
            TestLaunch
                .mainActivity(context)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK),
        )
        var activity: MainActivity? = null
        waitUntil("the QML root is READY", SHELL_TIMEOUT_NS) {
            activity = resumedMainActivity()
            activity?.isShellReady == true
        }
        try {
            // The insets reach the root after READY (applyInsets); wait until the root has them.
            var geometry: MainActivity.ShellGeometry? = null
            waitUntil("the QML root has the window insets") {
                geometry = activity!!.shellGeometryForTest()
                geometry!!.windowInsets != Insets.NONE && geometry!!.shellInsets == geometry!!.windowInsets
            }
            val g = geometry!!
            assertEquals("Qt view left in the window", 0, g.viewLeft)
            assertEquals("Qt view top in the window", 0, g.viewTop)
            assertEquals("Qt view width", g.windowWidth, g.viewWidth)
            assertEquals("Qt view height", g.windowHeight, g.viewHeight)
            assertEquals("padding of the Qt view's parent", Insets.NONE, g.hostPadding)
            assertTrue("a status bar inset (edge-to-edge, targetSdk 36): ${g.windowInsets}", g.windowInsets.top > 0)
            assertEquals("QML root insets (px)", g.windowInsets, g.shellInsets)
        } finally {
            activity?.let { a ->
                instrumentation.runOnMainSync { a.finish() }
                waitUntil("the Activity finishes") { a.isDestroyed }
            }
        }
    }

    /**
     * WI-A.460 (§11.5.8 items 1 and 3): the player layout runs under the system bars and the cutout, but its top bar
     * keeps clear of them, and a tap on the top bar's Open button lands on it (the #1182 mapping, in the player).
     */
    @Test
    fun playerTopBarKeepsClearOfTheInsetsAndTakesTaps() {
        val picker = OpenDocumentMonitor().also { instrumentation.addMonitor(it) }
        context.startActivity(
            TestLaunch
                .mainActivity(context, TestLaunch.PLAYER)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK),
        )
        var activity: MainActivity? = null
        waitUntil("the QML root is READY", SHELL_TIMEOUT_NS) {
            activity = resumedMainActivity()
            activity?.isShellReady == true
        }
        val a = activity!!
        try {
            val widthDp = a.resources.configuration.screenWidthDp
            assumeTrue("the player layout applies below 1200 dp (window $widthDp dp)", widthDp < TestLaunch.PLAYER_MAX_DP)
            var geometry: MainActivity.ShellGeometry? = null
            waitUntil("the QML root has the window insets") {
                geometry = a.shellGeometryForTest()
                geometry!!.windowInsets != Insets.NONE && geometry!!.shellInsets == geometry!!.windowInsets
            }
            var rect = ""
            waitUntil("the player shows its top bar (no file)") {
                rect = a.shellValue("playerOpenRectForTest") as? String ?: ""
                a.shellValue("playerActive") == true && rect.isNotEmpty()
            }
            val (x, y, w, h) = rect.split(",").map { it.toFloat() }
            val density = a.resources.displayMetrics.density
            val insets = geometry!!.windowInsets
            val g = geometry!!
            assertTrue("Open below the status bar and cutout: y=$y dp, inset ${insets.top / density} dp", y >= insets.top / density - 0.5f)
            assertTrue("Open right of the left inset: x=$x dp", x >= insets.left / density - 0.5f)
            assertTrue(
                "Open left of the right inset: ${x + w} dp",
                x + w <= (g.windowWidth - insets.right) / density + 0.5f,
            )
            assertTrue("48 dp target: ${w}x$h", w >= 48f && h >= 48f)

            // A tap at the button's centre, in screen pixels: the document picker starts.
            val origin = IntArray(2)
            instrumentation.runOnMainSync { a.window.decorView.getLocationOnScreen(origin) }
            val px = origin[0] + (x + w / 2) * density
            val py = origin[1] + (y + h / 2) * density
            val down = SystemClock.uptimeMillis()
            instrumentation.sendPointerSync(MotionEvent.obtain(down, down, MotionEvent.ACTION_DOWN, px, py, 0))
            instrumentation.sendPointerSync(MotionEvent.obtain(down, down + TAP_MS, MotionEvent.ACTION_UP, px, py, 0))
            waitUntil("the tap on Open started the document picker") { picker.started > 0 }
        } finally {
            instrumentation.removeMonitor(picker)
            instrumentation.runOnMainSync { a.finish() }
            waitUntil("the Activity finishes") { a.isDestroyed }
        }
    }

    /** Answers the document picker's intent at once, counting it. */
    private class OpenDocumentMonitor : Instrumentation.ActivityMonitor() {
        @Volatile var started = 0

        override fun onStartActivity(intent: Intent): Instrumentation.ActivityResult? {
            if (intent.action != Intent.ACTION_OPEN_DOCUMENT) return null
            started += 1
            return Instrumentation.ActivityResult(Activity.RESULT_CANCELED, null)
        }
    }

    /**
     * #1864: the system bars are drawn over the QML root's inset area, which is light grey in the light theme, so their
     * icons follow the app's theme: dark icons in the light theme, light icons in the dark theme, also after a switch.
     */
    @Test
    fun systemBarIconsFollowTheAppTheme() {
        context.startActivity(
            TestLaunch
                .mainActivity(context)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK),
        )
        var activity: MainActivity? = null
        waitUntil("the QML root is READY", SHELL_TIMEOUT_NS) {
            activity = resumedMainActivity()
            activity?.isShellReady == true
        }
        val a = activity!!
        try {
            for ((theme, dark) in listOf("light" to false, "dark" to true, "light" to false)) {
                instrumentation.runOnMainSync { a.setThemeForTest(theme) }
                waitUntil("the root reads the $theme theme") { a.shellValue("darkTheme") == dark }
                waitUntil("the system bar icons follow the $theme theme (dark icons = ${!dark})") {
                    a.systemBarIconsDarkForTest() == (!dark to !dark)
                }
            }
        } finally {
            instrumentation.runOnMainSync { a.setThemeForTest("system") } // the default (Settings "theme")
            instrumentation.runOnMainSync { a.finish() }
            waitUntil("the Activity finishes") { a.isDestroyed }
        }
    }

    /**
     * #1567: the debug overlay of a debuggable build starts as one "Debug" handle, so that it covers no shell content;
     * a tap shows its Open file… / Export info… / Details row and a second tap hides it again.
     */
    @Test
    fun debugOverlayStartsAsAHandle() {
        context.startActivity(
            TestLaunch
                .mainActivity(context)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK),
        )
        var activity: MainActivity? = null
        waitUntil("the Activity resumes", SHELL_TIMEOUT_NS) {
            activity = resumedMainActivity()
            activity != null
        }
        val a = activity!!
        try {
            var overlay: DebugInfoOverlay? = null
            instrumentation.runOnMainSync { overlay = a.debugOverlayForTest }
            val o = overlay ?: return // a release build has no overlay
            instrumentation.runOnMainSync {
                assertFalse("collapsed at start", o.expanded)
                assertFalse("no button row at start", o.buttonsShownForTest)
                o.tapHandleForTest()
                assertTrue("a tap on the handle expands it", o.expanded && o.buttonsShownForTest)
                o.tapHandleForTest()
                assertFalse("a second tap collapses it", o.expanded || o.buttonsShownForTest)
            }
        } finally {
            instrumentation.runOnMainSync { a.finish() }
            waitUntil("the Activity finishes") { a.isDestroyed }
        }
    }

    /**
     * #1872: with the "System" theme the shell follows Android's night mode, at a live switch. Qt 6.8.3 reports the night
     * mode only for a QtActivity, so MainActivity hands it to the shell (`systemNight`). The switch here is
     * this app's own night mode (UiModeManager.setApplicationNightMode, API 31), which reaches onConfigurationChanged
     * like the system-wide one and leaves the device's setting alone.
     */
    @Test
    fun systemThemeFollowsNightMode() {
        assumeTrue("setApplicationNightMode needs API 31", Build.VERSION.SDK_INT >= Build.VERSION_CODES.S)
        val uiModes = context.getSystemService(UiModeManager::class.java)
        context.startActivity(
            TestLaunch
                .mainActivity(context)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK),
        )
        var activity: MainActivity? = null
        waitUntil("the QML root is READY", SHELL_TIMEOUT_NS) {
            activity = resumedMainActivity()
            activity?.isShellReady == true
        }
        val a = activity!!
        try {
            instrumentation.runOnMainSync { a.setThemeForTest("system") }
            for ((mode, dark) in listOf(
                UiModeManager.MODE_NIGHT_NO to false,
                UiModeManager.MODE_NIGHT_YES to true,
                UiModeManager.MODE_NIGHT_NO to false,
            )) {
                uiModes.setApplicationNightMode(mode)
                waitUntil("the System theme reads dark = $dark") { a.shellValue("darkTheme") == dark }
                waitUntil("the system bar icons follow it (dark icons = ${!dark})") {
                    a.systemBarIconsDarkForTest() == (!dark to !dark)
                }
            }
        } finally {
            uiModes.setApplicationNightMode(UiModeManager.MODE_NIGHT_AUTO) // back to following the device
            instrumentation.runOnMainSync { a.finish() }
            waitUntil("the Activity finishes") { a.isDestroyed }
        }
    }

    private fun resumedMainActivity(): MainActivity? =
        ActivityLifecycleMonitorRegistry
            .getInstance()
            .getActivitiesInStage(Stage.RESUMED)
            .filterIsInstance<MainActivity>()
            .firstOrNull()

    private fun waitUntil(
        what: String,
        timeoutNs: Long = TIMEOUT_NS,
        condition: () -> Boolean,
    ) {
        val deadline = System.nanoTime() + timeoutNs
        while (true) {
            var result: Result<Boolean>? = null
            instrumentation.runOnMainSync { result = runCatching(condition) }
            if (result!!.getOrThrow()) return
            check(System.nanoTime() < deadline) { "timed out waiting until $what" }
            Thread.sleep(POLL_MS)
        }
    }

    private companion object {
        const val TIMEOUT_NS = 10_000_000_000L
        const val SHELL_TIMEOUT_NS = 60_000_000_000L // the first QML load on a cold emulator
        const val POLL_MS = 20L
        const val TAP_MS = 60L
    }
}
