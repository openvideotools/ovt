// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.content.Context
import android.content.Intent
import android.os.Build
import android.util.Log
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import androidx.test.runner.lifecycle.ActivityLifecycleMonitorRegistry
import androidx.test.runner.lifecycle.Stage
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Assume.assumeTrue
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith

/**
 * WI-A.404 acceptance tests (chapter 10 §10.4.3). Record: docs/acceptance/wi/WI-A.404.md.
 *
 * AT1: on API 35+, when the picture comes to fill the window (the §11.5.8 player layout, #1998),
 * HdrSurfaceView calls `setDesiredHdrHeadroom(8.0f)`, and 2.0 again in the panel layout. The call is made on SDR
 * displays too (#1998), so the emulator runs it. The value is the one HdrSurfaceView last gave the platform
 * ([HdrSurfaceView.desiredHeadroomApplied]); SurfaceView has no getter for it.
 *
 * AT2: on an SDR panel `DisplayCaps.query` reports no HDR types and the app's `hdrCapable` (which enables View ▸ HDR
 * output) stays false. The spec's device is the Pixel Tablet; the emulator's SDR display runs the same assertions,
 * and the Pixel Tablet record is owed. A test the device cannot run logs `AT<n> SKIPPED <reason>` under the tag `OVT_HEADROOM_AT`
 * and is assumed away; each one that runs logs `AT<n> PASS ...`.
 *
 * Run from `android/` with `./gradlew :app:connectedFossDebugAndroidTest
 * -Pandroid.testInstrumentationRunnerArguments.class=org.openvideotools.studio.HdrHeadroomTest`.
 */
@RunWith(AndroidJUnit4::class)
class HdrHeadroomTest {
    // The player hides the system bars: keep the one-time full-screen hint out of the way (restored afterwards).
    @get:Rule
    val immersiveHint = ImmersiveHintRule()

    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val context: Context = instrumentation.targetContext

    @Before
    fun closeFirst() {
        FirstQtActivity.ensureClosed() // Qt's QtClipboardManager keeps the first Activity for good (#1622, #1647)
    }

    @Test
    fun at1FullWindowPictureAsksForHeadroom8() {
        skipUnless("AT1", Build.VERSION.SDK_INT >= Build.VERSION_CODES.VANILLA_ICE_CREAM, "API ${Build.VERSION.SDK_INT} < 35")
        withShell(TestLaunch.PANELS) { a ->
            val widthDp = a.resources.configuration.screenWidthDp
            skipUnless("AT1", widthDp < TestLaunch.PLAYER_MAX_DP, "the player layout applies below 1200 dp (window $widthDp dp)")
            val surface = a.hdrSurfaceView
            waitUntil("the panel layout asks for the mixed headroom") {
                a.shellValue("systemBarsMode") == "panels" &&
                    surface.desiredHeadroomApplied == DisplayCaps.HEADROOM_MIXED
            }
            assertFalse("panel layout: the picture does not fill the window", onMain { surface.pictureFillsWindow })

            // The picture panel enters full-screen: the player layout, controls shown (no file open).
            onMain { a.writeShellForTest("layoutForTest", TestLaunch.PLAYER) }
            waitUntil("the player layout asks for 8.0", detail = { "(last ${surface.desiredHeadroomApplied})" }) {
                a.shellValue("systemBarsMode") == "player" &&
                    surface.desiredHeadroomApplied == DisplayCaps.HEADROOM_FULL_WINDOW
            }
            // The Activity's window asks for the same, or its default request (5 on the Fold) would keep the display up.
            assertEquals("window request, player", 8.0f, onMain { a.window.attributes.desiredHdrHeadroom })
            assertTrue("player layout: the picture fills the window", onMain { surface.pictureFillsWindow })
            assertEquals(8.0f, onMain { surface.desiredHeadroomApplied })

            // And back: the mixed SDR/HDR layout asks for 2.0 again.
            onMain { a.writeShellForTest("layoutForTest", TestLaunch.PANELS) }
            waitUntil("back in the panel layout, 2.0 again", detail = { "(last ${surface.desiredHeadroomApplied})" }) {
                a.shellValue("systemBarsMode") == "panels" &&
                    surface.desiredHeadroomApplied == DisplayCaps.HEADROOM_MIXED
            }
            assertEquals("window request, panels", 2.0f, onMain { a.window.attributes.desiredHdrHeadroom })
            result("AT1", "PASS panels=2.0 player=8.0 panels=2.0 window=2.0 api=${Build.VERSION.SDK_INT}")
        }
    }

    @Test
    fun at2SdrPanelHasNoHdrTypesAndTheToggleStaysDisabled() {
        withShell(TestLaunch.PANELS) { a ->
            val caps = onMain { DisplayCaps.query(checkNotNull(a.window.decorView.display) { "the window has no display" }) }
            val sdr = caps.hdrTypes.isEmpty()
            skipUnless("AT2", sdr, "the display reports HDR types ${caps.hdrTypes.toList()}; AT2 needs an SDR panel")
            assertFalse("hdrCapable: $caps", caps.hdrCapable)
            // View ▸ HDR output follows the shell's hdrCapable (WI-A.454a); it stays false for a while.
            waitUntil("the shell reports hdrCapable") { a.shellValue("hdrCapable") != null }
            repeat(STEADY_POLLS) {
                assertEquals("the shell's hdrCapable (HDR toggle enabled)", false, onMain { a.shellValue("hdrCapable") })
                Thread.sleep(POLL_MS)
            }
            result("AT2", "PASS hdrTypes=[] hdrCapable=false device=${Build.MANUFACTURER} ${Build.MODEL}")
        }
    }

    private fun withShell(
        layout: String,
        block: (MainActivity) -> Unit,
    ) {
        context.startActivity(
            TestLaunch
                .mainActivity(context, layout)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK),
        )
        var activity: MainActivity? = null
        waitUntil("the QML root is READY", SHELL_TIMEOUT_NS) {
            activity = resumedMainActivity()
            activity?.isShellReady == true
        }
        val a = activity!!
        try {
            block(a)
        } finally {
            instrumentation.runOnMainSync { a.finish() }
            // Teardown only: a finishing Activity is destroyed once the system sees the next one idle, or after its
            // 10 s idle timeout; on a loaded emulator that can take longer than the 10 s TIMEOUT_NS (Mini, 12-31).
            waitUntil("the Activity finishes", DESTROY_TIMEOUT_NS) { a.isDestroyed }
        }
    }

    private fun skipUnless(
        at: String,
        condition: Boolean,
        reason: String,
    ) {
        if (!condition) result(at, "SKIPPED $reason")
        assumeTrue(reason, condition)
    }

    private fun result(
        at: String,
        line: String,
    ) {
        Log.i(AT_TAG, "$at $line")
    }

    private fun resumedMainActivity(): MainActivity? =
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
        const val AT_TAG = "OVT_HEADROOM_AT"
        const val TIMEOUT_NS = 10_000_000_000L
        const val SHELL_TIMEOUT_NS = 60_000_000_000L // the first QML load on a cold emulator
        const val DESTROY_TIMEOUT_NS = 60_000_000_000L // as DecodePictureTest: the system's 10 s idle timeout plus load
        const val POLL_MS = 20L
        const val STEADY_POLLS = 50 // 1 s
    }
}
