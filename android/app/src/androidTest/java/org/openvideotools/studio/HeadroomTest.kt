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
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Assume.assumeTrue
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith
import java.util.Locale

/**
 * WI-A.404b acceptance tests (FR-AND-003, chapter 10 §10.4.3, #2000). Record: docs/acceptance/wi/WI-A.404b.md.
 *
 * The content peak is injected through [SiblingWindow.setContentLight], the setter libovt_studio's NativeSurfaceHost
 * calls while it presents an HDR picture to the sibling, so the tests run on the SDR emulator (WI-A.404b notes). Each
 * test checks what HdrSurfaceView last gave `setDesiredHdrHeadroom` ([HdrSurfaceView.desiredHeadroomApplied]), the
 * Activity window's request, and the `hdr:` line ([HdrSurfaceView.hdrLine]).
 *
 * AT1: `syn_h265_main10_pq_hdr`'s MaxCLL 1000 in the player layout → 4.93 and `desiredHeadroom=4.93`.
 * AT2: the same content in the panel layout → 2.0.
 * AT3: HDR content of unknown peak → the cap: 8.0 in the player layout, 2.0 in the panel layout.
 * AT4: no HDR content → the cap at every layout change. Also: a peak under 203 cd/m² asks for 1.0 (the platform
 * refuses values between 0 and 1; SPEC-ASSUMPTION(#2039)).
 * A test the device cannot run logs `AT<n> SKIPPED <reason>` under the tag `OVT_HEADROOM_B_AT` and is assumed away;
 * each one that runs logs `AT<n> PASS ...`.
 *
 * Run from `android/` with `./gradlew :app:connectedFossDebugAndroidTest
 * -Pandroid.testInstrumentationRunnerArguments.class=org.openvideotools.studio.HeadroomTest`.
 */
@RunWith(AndroidJUnit4::class)
class HeadroomTest {
    // The player hides the system bars: keep the one-time full-screen hint out of the way (restored afterwards).
    @get:Rule
    val immersiveHint = ImmersiveHintRule()

    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val context: Context = instrumentation.targetContext

    @Before
    fun closeFirst() {
        FirstQtActivity.ensureClosed() // Qt's QtClipboardManager keeps the first Activity for good (#1622, #1647)
    }

    @After
    fun noContent() {
        inject(hdr = false, peakNits = 0.0f) // as the host leaves it with no NATIVE picture
    }

    @Test
    fun at1at2PeakOf1000AsksFor493InThePlayerAnd2InThePanels() {
        withShellOnApi35("AT1") { a ->
            inject(hdr = true, peakNits = MAX_CLL_PQ_HDR)
            expect(a, "panels", "AT2: 1000 cd/m² in the panel layout", 2.0f)
            result("AT2", "PASS peak=1000 panels=2.0 api=${Build.VERSION.SDK_INT}")

            onMain { a.writeShellForTest("layoutForTest", TestLaunch.PLAYER) }
            expect(a, "player", "AT1: 1000 cd/m² in the player layout", 4.93f)
            val line = onMain { a.hdrSurfaceView.hdrLine }
            assertTrue("the hdr: line: $line", line.startsWith("hdr: types=") && line.endsWith(" desiredHeadroom=4.93"))
            result("AT1", "PASS peak=1000 player=4.93 line=\"$line\"")
        }
    }

    @Test
    fun at3UnknownPeakAsksForTheCap() {
        withShellOnApi35("AT3") { a ->
            inject(hdr = true, peakNits = 0.0f)
            expect(a, "panels", "AT3: unknown peak, panels", DisplayCaps.HEADROOM_MIXED)
            onMain { a.writeShellForTest("layoutForTest", TestLaunch.PLAYER) }
            expect(a, "player", "AT3: unknown peak, player", DisplayCaps.HEADROOM_FULL_WINDOW)
            result("AT3", "PASS peak=unknown panels=2.0 player=8.0")
        }
    }

    @Test
    fun at4NoHdrContentAsksForTheCapAtEveryLayoutChange() {
        withShellOnApi35("AT4") { a ->
            inject(hdr = false, peakNits = 0.0f)
            expect(a, "panels", "AT4: no HDR content, panels", DisplayCaps.HEADROOM_MIXED)
            onMain { a.writeShellForTest("layoutForTest", TestLaunch.PLAYER) }
            expect(a, "player", "AT4: no HDR content, player", DisplayCaps.HEADROOM_FULL_WINDOW)
            onMain { a.writeShellForTest("layoutForTest", TestLaunch.PANELS) }
            expect(a, "panels", "AT4: no HDR content, panels again", DisplayCaps.HEADROOM_MIXED)

            // A peak under SDR white: never below 1.0 (setDesiredHdrHeadroom throws between 0 and 1). The player
            // layout is reached first, so that the 1.0 is asked with the picture filling the window.
            onMain { a.writeShellForTest("layoutForTest", TestLaunch.PLAYER) }
            expect(a, "player", "AT4: no HDR content, player again", DisplayCaps.HEADROOM_FULL_WINDOW)
            inject(hdr = true, peakNits = 100.0f)
            expect(a, "player", "a 100 cd/m² peak asks for 1.0", DisplayCaps.HEADROOM_MIN)
            assertTrue("the 1.0 is asked in the player layout", onMain { a.hdrSurfaceView.pictureFillsWindow })
            result("AT4", "PASS none: panels=2.0 player=8.0 panels=2.0 player=8.0; peak=100 player=1.0")
        }
    }

    private fun inject(
        hdr: Boolean,
        peakNits: Float,
    ) {
        SiblingWindow.setContentLight(hdr, peakNits)
        val peak = if (hdr) peakNits else 0.0f
        waitUntil("the content light reaches the UI thread") {
            SiblingWindow.contentHdr == hdr && SiblingWindow.contentPeakNits == peak
        }
    }

    /** Waits until the layout is [mode] and both requests are [value]. */
    private fun expect(
        a: MainActivity,
        mode: String,
        what: String,
        value: Float,
    ) {
        val surface = a.hdrSurfaceView
        waitUntil(what, detail = { "(last ${surface.desiredHeadroomApplied})" }) {
            a.shellValue("systemBarsMode") == mode && surface.desiredHeadroomApplied == value
        }
        assertEquals("$what: the window's request", value, onMain { a.window.attributes.desiredHdrHeadroom })
        val line = onMain { surface.hdrLine }
        val tail = " desiredHeadroom=" + String.format(Locale.ROOT, "%.2f", value)
        assertTrue("$what: the hdr: line $line", line.endsWith(tail))
    }

    private fun withShellOnApi35(
        at: String,
        block: (MainActivity) -> Unit,
    ) {
        skipUnless(at, Build.VERSION.SDK_INT >= Build.VERSION_CODES.VANILLA_ICE_CREAM, "API ${Build.VERSION.SDK_INT} < 35")
        context.startActivity(
            TestLaunch
                .mainActivity(context, TestLaunch.PANELS)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK),
        )
        var activity: MainActivity? = null
        waitUntil("the QML root is READY", SHELL_TIMEOUT_NS) {
            activity = resumedMainActivity()
            activity?.isShellReady == true
        }
        val a = activity!!
        try {
            val widthDp = onMain { a.resources.configuration.screenWidthDp }
            skipUnless(at, widthDp < TestLaunch.PLAYER_MAX_DP, "the player layout applies below 1200 dp (window $widthDp dp)")
            block(a)
        } finally {
            instrumentation.runOnMainSync { a.finish() }
            // Teardown only: a finishing Activity is destroyed once the system sees the next one idle, or after its
            // 10 s idle timeout; on a loaded emulator that took longer than the 10 s TIMEOUT_NS (Mini run, load ~78).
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
        const val AT_TAG = "OVT_HEADROOM_B_AT"
        const val MAX_CLL_PQ_HDR = 1000.0f // syn_h265_main10_pq_hdr (FR-AND-003)
        const val TIMEOUT_NS = 10_000_000_000L
        const val SHELL_TIMEOUT_NS = 60_000_000_000L // the first QML load on a cold emulator
        const val DESTROY_TIMEOUT_NS = 60_000_000_000L // as DecodePictureTest: the system's 10 s idle timeout plus load
        const val POLL_MS = 20L
    }
}
