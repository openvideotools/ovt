// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.os.ParcelFileDescriptor
import android.os.SystemClock
import android.view.InputDevice
import android.view.MotionEvent
import androidx.test.core.app.ActivityScenario
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.Assert.assertEquals
import org.junit.Assert.assertSame
import org.junit.Test
import org.junit.runner.RunWith

/**
 * WI-0.054 (chapter 13 §13.4.7) on the emulator: a window resize and a mouse or touchpad reach the app the way a
 * Googlebook or Chromebook delivers them. The resize is a change of the display size (`wm size`), which arrives as the
 * same configuration change (screenSize, smallestScreenSize, screenLayout) as a free-form resize; the free-form run
 * itself is tools/android/freeform_resize.sh (acceptance tests 1 and 3, docs/acceptance/wi/WI-0.054.md). Run with
 * `./gradlew -p android :app:connectedFossDebugAndroidTest` on the API 36 emulator or a device.
 */
@RunWith(AndroidJUnit4::class)
class WindowResizeTest {
    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val keys = KeyInjector(instrumentation)

    @Test
    fun resizeKeepsTheActivityAndReachesTheShell() {
        keys.wakeScreen()
        try {
            TestLaunch.scenario().use { scenario ->
                val main = startedActivity(scenario)
                val created = onMain { MainActivity.createCount }
                val before = onMain { main.resources.configuration.screenWidthDp }
                waitUntil("the shell has the window width") { (main.shellValue(WIDTH) as? Number)?.toInt() == before }

                // A different shape: landscape when the display is portrait, and the other way round.
                val size =
                    shell("wm size")
                        .trim()
                        .lines()
                        .last()
                        .substringAfterLast(":")
                        .trim()
                val (w, h) = size.split("x").map { it.trim().toInt() }
                shell("wm size ${h}x$w")
                waitUntil("the configuration has the new width") {
                    main.resources.configuration.screenWidthDp != before
                }
                val after = onMain { main.resources.configuration.screenWidthDp }
                waitUntil("the shell has the new width") { (main.shellValue(WIDTH) as? Number)?.toInt() == after }

                assertEquals("no Activity recreation (onCreate count)", created, onMain { MainActivity.createCount })
                scenario.onActivity { assertSame("the same Activity instance", main, it) }
            }
        } finally {
            shell("wm size reset")
        }
    }

    /**
     * WI-A.460 (§11.5.2, §11.5.8): a resize across 1200 dp switches between the player layout and the three-pane one,
     * and back, without recreating the Activity. The display is sized in pixels for 900 and 1300 dp at its density.
     */
    @Test
    fun crossing1200DpSwitchesThePlayerLayout() {
        keys.wakeScreen()
        try {
            TestLaunch.scenario(TestLaunch.PLAYER).use { scenario ->
                val main = startedActivity(scenario)
                val created = onMain { MainActivity.createCount }
                val density = onMain { main.resources.displayMetrics.densityDpi }
                val heightPx =
                    onMain {
                        main.resources.displayMetrics.heightPixels
                            .coerceAtLeast(NARROW_DP)
                    }
                for ((dp, player) in listOf(NARROW_DP to true, WIDE_DP to false, NARROW_DP to true)) {
                    // The window is the display less nothing on a full-screen emulator: a few dp of slack either way.
                    shell("wm size ${dp * density / DENSITY_DEFAULT}x$heightPx")
                    waitUntil("the shell is ${if (player) "in" else "out of"} the player layout at $dp dp") {
                        main.shellValue("playerActive") == player
                    }
                }
                assertEquals("no Activity recreation (onCreate count)", created, onMain { MainActivity.createCount })
                scenario.onActivity { assertSame("the same Activity instance", main, it) }
            }
        } finally {
            shell("wm size reset")
        }
    }

    @Test
    fun rightClickAndWheelReachQt() {
        keys.wakeScreen()
        TestLaunch.scenario().use { scenario ->
            val main = startedActivity(scenario)
            keys.awaitFocus(main)
            val created = onMain { MainActivity.createCount }
            shell("logcat -c")
            val (x, y) =
                onMain {
                    val view = main.window.decorView
                    val origin = IntArray(2).also { view.getLocationOnScreen(it) }
                    Pair(origin[0] + view.width / 2f, origin[1] + view.height / 2f)
                }
            rightClick(x, y)
            scroll(x, y)
            // pointer_log.cpp: the Qt window got the right-button press and the wheel event (ovt.pointer).
            // Read off the UI thread: logcat can take a moment.
            val deadline = System.nanoTime() + TIMEOUT_NS
            var log = shell("logcat -d -v raw")
            while (!(log.contains(RIGHT_CLICK_LINE) && log.contains(WHEEL_LINE))) {
                check(System.nanoTime() < deadline) { "Qt logged no right-click or no wheel event (ovt.pointer)" }
                Thread.sleep(POLL_MS)
                log = shell("logcat -d -v raw")
            }
            assertEquals("no Activity recreation (onCreate count)", created, onMain { MainActivity.createCount })
        }
    }

    private fun startedActivity(scenario: ActivityScenario<MainActivity>): MainActivity {
        var activity: MainActivity? = null
        scenario.onActivity { activity = it }
        val main = activity!!
        waitUntil("Qt has started") { main.qtStarted }
        waitUntil("the shell is ready") { main.shellValue("dialogOpen") == false }
        return main
    }

    /** A mouse's secondary button at ([x], [y]), as a Googlebook trackpad's two-finger click sends it. */
    private fun rightClick(
        x: Float,
        y: Float,
    ) {
        val down = SystemClock.uptimeMillis()
        val secondary = MotionEvent.BUTTON_SECONDARY
        // DOWN and UP carry the button state, which is what Qt reads (QtInputDelegate.sendMouseEvent). The
        // BUTTON_PRESS/RELEASE events a real mouse adds need MotionEvent.setActionButton, which is not public API.
        inject(mouse(down, MotionEvent.ACTION_DOWN, x, y, secondary))
        inject(mouse(down, MotionEvent.ACTION_UP, x, y, 0))
    }

    /** One wheel notch down at ([x], [y]). */
    private fun scroll(
        x: Float,
        y: Float,
    ) {
        val now = SystemClock.uptimeMillis()
        val coords =
            MotionEvent.PointerCoords().apply {
                this.x = x
                this.y = y
                setAxisValue(MotionEvent.AXIS_VSCROLL, -1f)
            }
        inject(
            MotionEvent.obtain(
                now,
                now,
                MotionEvent.ACTION_SCROLL,
                1,
                arrayOf(mouseProperties()),
                arrayOf(coords),
                0,
                0,
                1f,
                1f,
                0,
                0,
                InputDevice.SOURCE_MOUSE,
                0,
            ),
        )
    }

    private fun mouse(
        down: Long,
        action: Int,
        x: Float,
        y: Float,
        buttons: Int,
    ): MotionEvent {
        val coords =
            MotionEvent.PointerCoords().apply {
                this.x = x
                this.y = y
                pressure = if (buttons != 0) 1f else 0f
            }
        return MotionEvent.obtain(
            down,
            SystemClock.uptimeMillis(),
            action,
            1,
            arrayOf(mouseProperties()),
            arrayOf(coords),
            0,
            buttons,
            1f,
            1f,
            0,
            0,
            InputDevice.SOURCE_MOUSE,
            0,
        )
    }

    private fun mouseProperties() =
        MotionEvent.PointerProperties().apply {
            id = 0
            toolType = MotionEvent.TOOL_TYPE_MOUSE
        }

    private fun inject(event: MotionEvent) {
        try {
            check(instrumentation.uiAutomation.injectInputEvent(event, true)) { "the system refused $event" }
        } finally {
            event.recycle()
        }
    }

    private fun shell(command: String): String {
        val output = instrumentation.uiAutomation.executeShellCommand(command)
        return ParcelFileDescriptor.AutoCloseInputStream(output).use { it.readBytes().toString(Charsets.UTF_8) }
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
        while (true) {
            if (onMain(condition)) return
            check(System.nanoTime() < deadline) { "timed out waiting until $what" }
            Thread.sleep(POLL_MS)
        }
    }

    private companion object {
        const val NARROW_DP = 900 // the two-pane class: the player layout
        const val WIDE_DP = 1300 // the three-pane class: no player layout
        const val DENSITY_DEFAULT = 160 // DisplayMetrics.DENSITY_DEFAULT
        const val WIDTH = MainActivity.SHELL_WIDTH_PROPERTY
        const val RIGHT_CLICK_LINE = "OVT: Qt context menu request (right button)"
        const val WHEEL_LINE = "OVT: Qt wheel"
        const val TIMEOUT_NS = 10_000_000_000L
        const val POLL_MS = 50L
    }
}
