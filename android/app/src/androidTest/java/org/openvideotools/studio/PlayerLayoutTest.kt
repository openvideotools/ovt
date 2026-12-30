// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.content.Context
import android.content.Intent
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import androidx.test.runner.lifecycle.ActivityLifecycleMonitorRegistry
import androidx.test.runner.lifecycle.Stage
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assume.assumeTrue
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith

/**
 * The player layout's system bars (chapter 11 §11.5.8 item 1, WI-A.460b acceptance test 3): below 1200 dp, with a file
 * open and the controls hidden, the status and navigation bars are hidden (each type's `WindowInsetsCompat.isVisible`
 * false, and the root's insets only the display cutout's); a tap on the picture shows the controls and the bars again; the Activity is not recreated by either.
 *
 * The insets change while the bars hide and show, with no configuration change: the top bar must keep clear of the
 * status bar and cutout again once they are back, and a tap in the immersive state must reach the picture (the
 * #1182 mapping). The test starts in the player (TestLaunch.PLAYER). The file is any document name: the Project lists
 * it whether or not it opens, and the controls hide once a file is listed. Run from
 * `android/` with `./gradlew :app:connectedFossDebugAndroidTest
 * -Pandroid.testInstrumentationRunnerArguments.class=org.openvideotools.studio.PlayerLayoutTest`.
 */
@RunWith(AndroidJUnit4::class)
class PlayerLayoutTest {
    // The player hides the system bars: keep the one-time full-screen hint out of the way (restored afterwards).
    @get:Rule
    val immersiveHint = ImmersiveHintRule()

    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val context: Context = instrumentation.targetContext

    @Test
    fun systemBarsHideWithTheControls() {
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
            val created = MainActivity.createCount
            waitUntil("no file: the player keeps its top bar and the bars") {
                a.shellValue("systemBarsMode") == "player" && a.systemBarsShownForTest() == Pair(true, true)
            }

            val document = JSONObject().put("uri", "file:///nonexistent/player-layout.mp4").put("name", "player-layout.mp4")
            instrumentation.runOnMainSync {
                a.writeShellForTest("openedDocument", document.put("seq", 1).toString())
            }
            waitUntil("with a file and the controls hidden the system bars hide") {
                a.shellValue("systemBarsMode") == "immersive" && a.systemBarsShownForTest() == Pair(false, false)
            }

            var immersive: MainActivity.ShellGeometry? = null
            // With the bars hidden only the display cutout is left at the top and bottom: the root still keeps
            // clear of a cutout, which on the emulator's AVD is as tall as its status bar (round 6: top stayed 128 px).
            var cutout = androidx.core.graphics.Insets.NONE
            waitUntil(
                "the root has the immersive insets (no status or navigation bar, only the cutout)",
                detail = { "(last: window ${immersive?.windowInsets}, root ${immersive?.shellInsets}, cutout $cutout)" },
            ) {
                immersive = a.shellGeometryForTest()
                cutout = cutoutInsets(a)
                immersive!!.shellInsets == immersive!!.windowInsets &&
                    immersive!!.windowInsets.top == cutout.top &&
                    immersive!!.windowInsets.bottom == cutout.bottom
            }

            TestLaunch.tapCentre(instrumentation, a)
            waitUntil("a tap shows the controls and the system bars") {
                a.shellValue("systemBarsMode") == "player" && a.systemBarsShownForTest() == Pair(true, true)
            }
            var rect = ""
            var shown: MainActivity.ShellGeometry? = null
            waitUntil("the top bar is back below the status bar and cutout") {
                shown = a.shellGeometryForTest()
                rect = a.shellValue("playerOpenRectForTest") as? String ?: ""
                val density = a.resources.displayMetrics.density
                shown!!.shellInsets == shown!!.windowInsets &&
                    rect.isNotEmpty() &&
                    rect.split(",")[1].toFloat() >= shown!!.windowInsets.top / density - 0.5f
            }
            assertEquals("no configuration change recreated the Activity", created, MainActivity.createCount)
            var resumed: MainActivity? = null
            instrumentation.runOnMainSync { resumed = resumedMainActivity() } // the lifecycle monitor is main-thread only
            assertEquals("the same Activity (no recreation)", a, resumed)
            assertFalse("not destroyed", a.isDestroyed)
        } finally {
            instrumentation.runOnMainSync { a.finish() }
            waitUntil("the Activity finishes") { a.isDestroyed }
        }
    }

    /** The display cutout's insets (px) now: what the root keeps clear of while the system bars are hidden. */
    private fun cutoutInsets(activity: MainActivity): androidx.core.graphics.Insets =
        androidx.core.view.ViewCompat
            .getRootWindowInsets(activity.window.decorView)
            ?.getInsets(
                androidx.core.view.WindowInsetsCompat.Type
                    .displayCutout(),
            ) ?: androidx.core.graphics.Insets.NONE

    private fun resumedMainActivity(): MainActivity? =
        ActivityLifecycleMonitorRegistry
            .getInstance()
            .getActivitiesInStage(Stage.RESUMED)
            .filterIsInstance<MainActivity>()
            .firstOrNull()

    private fun waitUntil(
        what: String,
        timeoutNs: Long = TIMEOUT_NS,
        detail: () -> String = { "" },
        condition: () -> Boolean,
    ) {
        val deadline = System.nanoTime() + timeoutNs
        while (true) {
            var result: Result<Boolean>? = null
            instrumentation.runOnMainSync { result = runCatching(condition) }
            if (result!!.getOrThrow()) return
            check(System.nanoTime() < deadline) { "timed out waiting until $what ${detail()}".trimEnd() }
            Thread.sleep(POLL_MS)
        }
    }

    private companion object {
        const val TIMEOUT_NS = 10_000_000_000L
        const val SHELL_TIMEOUT_NS = 60_000_000_000L // the first QML load on a cold emulator
        const val POLL_MS = 20L
    }
}
