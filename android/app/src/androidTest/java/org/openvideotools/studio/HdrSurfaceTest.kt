// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.os.SystemClock
import android.util.Log
import androidx.test.core.app.ActivityScenario
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Assume.assumeTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith

/**
 * WI-A.401b acceptance tests (chapter 10 §10.4.3) and Reviewer D's part 2 conditions, on the HDR sibling's NATIVE GL
 * path (hdr_surface.cpp drawing through VideoSurface). Command and record: tools/android/hdr_surface_at.sh,
 * docs/acceptance/wi/WI-A.401b.md.
 *
 * AT1 and AT3 need an HDR display and AT2 an SDR one. A test the device cannot run logs `OVT_HDR_AT: AT<n> SKIPPED
 * <reason>` and is assumed away (reported as ignored), so an SDR emulator run never reads as an HDR pass; each AT that
 * runs logs `AT<n> PASS ...` at its end, and AT1/AT3 pass only with a presented frame: without a sampleable r16 (#1736)
 * the frame is refused and the AT is SKIPPED as "output path only". The other tests run everywhere: they force HDR types onto the display so that
 * an SDR emulator exercises the real pl_opengl swapchain, a complete NATIVE failure (C3) and a capability flip.
 */
@RunWith(AndroidJUnit4::class)
class HdrSurfaceTest {
    private val instrumentation = InstrumentationRegistry.getInstrumentation()

    @Before
    fun reset() {
        FirstQtActivity.ensureClosed() // Qt's QtClipboardManager keeps the first Activity for good (#1622, #1647)
        onMain { OvtNativeTest.resetHdr() }
        shell("logcat -c")
    }

    @After
    fun resetAfter() {
        onMain {
            OvtNativeTest.forceHdrTypes(null)
            OvtNativeTest.resetHdr()
        }
    }

    // AT1: the Lenovo Googlebook 15 (chromebook-hdr role, §14.9.2) presents a PQ stream as Pq10 (Hlg10 on an HLG-only
    // panel), the dataspace set returned 0 and logcat names BT2020_PQ.
    @Test
    fun at1HdrDisplayPresentsThePatternInPq() {
        val types = realHdrTypes()
        val expected = expectedHdrName(types)
        skipUnless("AT1", expected != null, "the display reports no HDR10, HDR10+ or HLG (types ${types.toList()})")
        withAttachedSibling { _ ->
            val state = HdrSurfaceState.read()
            assertEquals("the NATIVE producer holds the window: $state", "native", state.producer)
            assertEquals("active encoding: $state", expected, state.encoding)
            val log = shell("logcat -d -s OVT_HDR:I OVT:W")
            assertTrue("OVT_HDR dataspace=$expected in logcat:\n$log", log.contains("dataspace=$expected"))
            assertFalse("no RND-0050 (the dataspace set returned 0):\n$log", log.contains("RND-0050"))
            passIfPresented("AT1", "active=${state.encoding} dataspace=$expected rc=0")
        }
    }

    // AT2 (and C4): on an SDR panel NATIVE is never requested; the window keeps the WI-0.052 SRGB pattern (TEMPORARY
    // until WI-A.454), which the Qt EMBEDDED picture covers, and no RND-0050 is logged.
    @Test
    fun at2SdrDisplayNeverRequestsNative() {
        val types = realHdrTypes()
        skipUnless("AT2", expectedHdrName(types) == null, "the display is HDR (types ${types.toList()}); AT2 needs SDR")
        withAttachedSibling { _ ->
            val state = HdrSurfaceState.read()
            assertEquals("the SDR pattern holds the window, not NATIVE: $state", "sdr-pattern", state.producer)
            assertFalse("no VideoSurface was made: $state", state.video)
            assertEquals("encoding: $state", "SRGB", state.encoding)
            val log = shell("logcat -d -s OVT_HDR:I OVT:I")
            assertTrue("OVT_HDR dataspace=SRGB in logcat:\n$log", log.contains("dataspace=SRGB"))
            assertFalse("no RND-0050:\n$log", log.contains("RND-0050"))
            assertFalse("NATIVE was never requested (no NATIVE GL line):\n$log", log.contains("NATIVE GL:"))
            result("AT2", "PASS producer=sdr-pattern active=SRGB no RND-0050, NATIVE not requested")
        }
    }

    // AT3: on the HDR display, a refused dataspace (fault injection: -22, as a window without HDR support answers)
    // gives Srgb8, one RND-0050 and `OVT_HDR dataspace=SRGB`.
    @Test
    fun at3RefusedDataspaceGivesSrgbWithOneRnd0050() {
        val types = realHdrTypes()
        skipUnless("AT3", expectedHdrName(types) != null, "the display reports no HDR type; AT3 needs an HDR panel")
        onMain { OvtNativeTest.failHdr(EINVAL, false) }
        withAttachedSibling { _ ->
            val state = HdrSurfaceState.read()
            assertEquals("still the NATIVE producer, now SDR: $state", "native", state.producer)
            assertEquals("active encoding: $state", "SRGB", state.encoding)
            assertTrue("DisplayCaps says why: $state", state.hdrReason.contains("RND-0050"))
            val log = shell("logcat -d -s OVT_HDR:I OVT:W")
            assertEquals("RND-0050 logged once:\n$log", 1, Regex("RND-0050").findAll(log).count())
            assertTrue("OVT_HDR dataspace=SRGB:\n$log", log.contains("dataspace=SRGB"))
            passIfPresented("AT3", "active=SRGB RND-0050 x1 dataspace=SRGB (injected rc $EINVAL)")
        }
    }

    // Any device: forced HDR10 types make the sibling take the NATIVE path on the real EGL (on the SDR emulator too):
    // dataspace before and after the surface, the 10-bit config search and the pl_opengl swapchain. Where the driver
    // has no RGB10A2 window config (SwiftShader may not), the path falls back to SRGB with the 10-bit reason.
    @Test
    fun forcedHdrTypesDrawThroughTheGlSwapchain() {
        onMain { OvtNativeTest.forceHdrTypes(intArrayOf(DisplayCaps.HDR_TYPE_HDR10)) }
        withAttachedSibling { _ ->
            val state = HdrSurfaceState.read()
            assertEquals("forced HDR: the NATIVE producer holds the window: $state", "native", state.producer)
            assertEquals("no NATIVE failure: $state", 0, state.nativeFailures)
            assertTrue(
                "Pq10, or SRGB because the driver has no 10-bit window config: $state",
                state.encoding == "BT2020_PQ" || (state.encoding == "SRGB" && state.hdrReason.contains("10-bit")),
            )
            val frame = waitForFrameResult()
            Log.i(
                AT_TAG,
                "OVT_HDR_AT: forced-HDR active=${state.encoding} reason='${state.hdrReason}' presented=${frame.presented} " +
                    "render_error='${frame.renderError}' ${glLine()}",
            )
        }
    }

    // WI-A.411 (#1736) device record: the set_frame time of a 3840x2160 10-bit 4:2:0 PQ picture on the NATIVE GLES
    // path, on the device's own format (R16 UNORM where EXT_texture_norm16 exists) and with the R16F fallback forced
    // by the test-only switch. A record, not a budget: it logs `OVT_HDR_AT: A411-UPLOAD ...` for
    // docs/acceptance/wi/WI-A.411.md and fails only when an upload is refused or nothing was timed.
    @Test
    fun uploadTimeOfA4k10BitPictureOnBothPlaneFormats() {
        onMain { OvtNativeTest.forceHdrTypes(intArrayOf(DisplayCaps.HDR_TYPE_HDR10)) }
        withAttachedSibling { _ ->
            val state = HdrSurfaceState.read()
            assertEquals("forced HDR: the NATIVE producer holds the window: $state", "native", state.producer)
            for (forceHalf in listOf(false, true)) {
                var line = ""
                onMain { line = OvtNativeTest.timeHdrUpload(forceHalf, UPLOAD_FRAMES) ?: "error=null" }
                Log.i(AT_TAG, "OVT_HDR_AT: A411-UPLOAD $line ${glLine()}")
                assertTrue("timed $UPLOAD_FRAMES uploads: $line", line.startsWith("frames=$UPLOAD_FRAMES "))
                assertTrue("no upload error: $line", line.endsWith(" error="))
            }
        }
    }

    // C3: when NATIVE fails completely (every eglCreateWindowSurface fails), nothing draws into the window: the sibling
    // is not ready, no EGL surface or VideoSurface is left, the reason is logged once with an RND code, and the user
    // keeps the Qt EMBEDDED picture (the NATIVE-mode hole of WI-A.454 is never cut). No retry per draw.
    @Test
    fun aCompleteNativeFailureLeavesTheSiblingUndrawn() {
        onMain {
            OvtNativeTest.forceHdrTypes(intArrayOf(DisplayCaps.HDR_TYPE_HDR10))
            OvtNativeTest.failHdr(0, true)
        }
        ActivityScenario.launch(MainActivity::class.java).use { scenario ->
            val activity = activityOf(scenario)
            waitForVisibleSibling(activity)
            waitUntil("the NATIVE start failed") { stats().failures > 0 }
            val state = HdrSurfaceState.read()
            assertEquals("no producer holds the window: $state", "none", state.producer)
            assertFalse("no VideoSurface: $state", state.video)
            assertFalse("no EGL surface: $state", state.eglSurface)
            assertTrue("the reason has an RND code: $state", state.nativeError.startsWith("RND-"))
            val now = stats()
            assertFalse("not ready: $now", now.ready)
            assertEquals("the window is still held once, by the lifecycle: $now", 1L, now.held)
            val failures = state.nativeFailures
            // Redraw requests on the same Surface (hiding the View would destroy the Surface, which may retry).
            onMain {
                val session = activity.hdrSurfaceView.session
                OvtNative.nativeSetVisible(session, false)
                OvtNative.nativeSetVisible(session, true)
            }
            SystemClock.sleep(SETTLE_MS)
            assertEquals("no retry per draw", failures, HdrSurfaceState.read().nativeFailures)
            assertTrue("the shell is still up: the Qt picture stays", activity.isShellReady)
        }
        stats().let { assertEquals("balanced after close: $it", it.acquired, it.released) }
    }

    // Option 1 (NATIVE only for Pq10/Hlg10) after a downgrade: a NATIVE producer that fell back to SRGB (here a refused
    // dataspace; on the Mini's emulator a missing 10-bit window surface) gives the window to the SDR pattern when the
    // display turns SDR, although the wanted encoding was SRGB before and after. HDR stays off for the process, so a
    // flip back to HDR keeps the pattern and logs no second RND-0050. Found by emulator run 1 (12-27).
    @Test
    fun aDowngradedNativeProducerGivesTheWindowBackWhenTheDisplayTurnsSdr() {
        onMain {
            OvtNativeTest.forceHdrTypes(intArrayOf(DisplayCaps.HDR_TYPE_HDR10))
            OvtNativeTest.failHdr(EINVAL, false)
        }
        ActivityScenario.launch(MainActivity::class.java).use { scenario ->
            val activity = activityOf(scenario)
            waitForVisibleSibling(activity)
            waitUntil("the sibling is ready") { stats().ready }
            val downgraded = HdrSurfaceState.read()
            assertEquals("the downgraded NATIVE producer: $downgraded", "native", downgraded.producer)
            assertEquals("SRGB after the refused dataspace: $downgraded", "SRGB", downgraded.encoding)
            val before = waitForSettledWindow(activity) // a resize still in flight takes a new window reference
            onMain { OvtNativeTest.forceHdrTypes(intArrayOf()) }
            val sdr = HdrSurfaceState.read()
            assertEquals("an SDR display gets the SDR pattern: $sdr", "sdr-pattern", sdr.producer)
            assertFalse("the VideoSurface is gone: $sdr", sdr.video)
            onMain { OvtNativeTest.forceHdrTypes(intArrayOf(DisplayCaps.HDR_TYPE_HDR10)) }
            val again = HdrSurfaceState.read()
            assertEquals("HDR stays off for the process: $again", "sdr-pattern", again.producer)
            assertFalse("still no VideoSurface: $again", again.video)
            val now = stats()
            assertEquals("the same window, no new reference: $now", before.acquired, now.acquired)
            assertEquals("one window held: $now", 1L, now.held)
            val log = shell("logcat -d -s OVT_HDR:I OVT:W")
            assertEquals("RND-0050 logged once:\n$log", 1, Regex("RND-0050").findAll(log).count())
        }
        stats().let { assertEquals("balanced after close: $it", it.acquired, it.released) }
    }

    // D's condition 1: a capability flip while attached (an HDR toggle, an external display) hands the window from
    // one producer to the other completely, under one lock, without a new Surface, and leaves nothing behind.
    @Test
    fun aCapabilityFlipWhileAttachedHandsTheWindowOver() {
        val real = realHdrTypes()
        val other = if (expectedHdrName(real) == null) intArrayOf(DisplayCaps.HDR_TYPE_HDR10) else intArrayOf()
        ActivityScenario.launch(MainActivity::class.java).use { scenario ->
            val activity = activityOf(scenario)
            waitForVisibleSibling(activity)
            waitUntil("the sibling is ready") { stats().ready }
            val before = waitForSettledWindow(activity) // a resize still in flight takes a new window reference
            val first = HdrSurfaceState.read().producer
            onMain { OvtNativeTest.forceHdrTypes(other) }
            val flipped = HdrSurfaceState.read()
            assertTrue("the producer changed ($first -> ${flipped.producer})", flipped.producer != first)
            onMain { OvtNativeTest.forceHdrTypes(null) }
            val back = HdrSurfaceState.read()
            assertEquals("back to the first producer: $back", first, back.producer)
            val now = stats()
            assertEquals("the same window, no new reference: $now", before.acquired, now.acquired)
            assertEquals("one window held: $now", 1L, now.held)
            assertFalse("never both: an SDR EGL surface and a VideoSurface", back.eglSurface && back.video)
        }
        val end = stats()
        assertEquals("acquired == released after close: $end", end.acquired, end.released)
        HdrSurfaceState.read().let { assertFalse("nothing left: $it", it.eglSurface || it.video) }
    }

    /**
     * The coordinator's rule for AT1/AT3: an AT passes only with an error-free render and a presented frame. Where the
     * GPU has neither a sampleable r16 nor r16hf (#1736; R16F is WI-A.411's fallback), the pattern frame is refused:
     * the output side was checked, but the AT is reported SKIPPED ("output path only"), never PASS. Any other render
     * error fails it.
     */
    private fun passIfPresented(
        at: String,
        checked: String,
    ) {
        val frame = waitForFrameResult()
        if (frame.frameRejectedNoR16) {
            skipUnless(at, false, "output path only, frame rejected: #1736 (no sampleable r16); checked: $checked")
        }
        assertEquals("$at: no render error: $frame", "", frame.renderError)
        assertTrue("$at: a frame was presented: $frame", frame.presented > 0)
        result(at, "PASS $checked presented=${frame.presented} ${glLine()}")
    }

    /** Waits until the NATIVE producer presented a frame or recorded a render error, and returns the state. */
    private fun waitForFrameResult(): HdrSurfaceState {
        waitUntil("a frame was presented or refused", detail = { "${HdrSurfaceState.read()}" }) {
            HdrSurfaceState.read().let { it.presented > 0 || it.renderError.isNotEmpty() }
        }
        return HdrSurfaceState.read()
    }

    private fun withAttachedSibling(block: (MainActivity) -> Unit) {
        ActivityScenario.launch(MainActivity::class.java).use { scenario ->
            val activity = activityOf(scenario)
            waitForVisibleSibling(activity)
            waitUntil("the sibling is ready", detail = { "${stats()} ${HdrSurfaceState.read()}" }) { stats().ready }
            SystemClock.sleep(SETTLE_MS) // a few frames presented
            block(activity)
        }
    }

    /**
     * Waits until the reported picture area and the window's stats (references taken, size) have not changed for
     * [SETTLE_MS], and returns those stats. The picture area can still be resizing after the sibling is ready (the
     * Mini's emulator, 645 -> 583 -> 537 px), and each resize reaches the sibling as a new window reference, so a
     * reference count taken before that ends would be off by one.
     */
    private fun waitForSettledWindow(activity: MainActivity): SurfaceStats {
        var seen = Pair(activity.reportedPictureGeometry, stats().let { listOf(it.acquired, it.width, it.height) })
        var since = SystemClock.uptimeMillis()
        val start = since
        val detail = {
            val now = SystemClock.uptimeMillis()
            "last change $seen, stable for ${now - since} ms of SETTLE_MS=$SETTLE_MS, waited ${now - start} ms"
        }
        waitUntil("the picture area and the window are stable", SHELL_TIMEOUT_MS, detail = detail) {
            val now = Pair(activity.reportedPictureGeometry, stats().let { listOf(it.acquired, it.width, it.height) })
            if (now != seen) {
                seen = now
                since = SystemClock.uptimeMillis()
            }
            SystemClock.uptimeMillis() - since >= SETTLE_MS
        }
        return stats()
    }

    private fun waitForVisibleSibling(activity: MainActivity) {
        waitUntil("the QML root is READY", SHELL_TIMEOUT_MS) { activity.isShellReady }
        waitUntil("the sibling is shown over the picture area", SHELL_TIMEOUT_MS) {
            onMain { activity.hdrSurfaceView.pictureVisible }
        }
    }

    private fun realHdrTypes(): IntArray =
        onMain {
            val context = instrumentation.targetContext
            val display = context.getSystemService(android.hardware.display.DisplayManager::class.java).getDisplay(0)
            DisplayCaps.query(display).hdrTypes
        }

    /** The OVT_HDR dataspace name the §10.4.3 rule picks for [types]; null for an SDR display. */
    private fun expectedHdrName(types: IntArray): String? =
        when {
            types.any { it == DisplayCaps.HDR_TYPE_HDR10 || it == DisplayCaps.HDR_TYPE_HDR10_PLUS } -> "BT2020_PQ"
            types.contains(DisplayCaps.HDR_TYPE_HLG) -> "BT2020_HLG"
            else -> null
        }

    private fun skipUnless(
        at: String,
        runs: Boolean,
        reason: String,
    ) {
        if (!runs) result(at, "SKIPPED $reason")
        assumeTrue("$at skipped: $reason", runs)
    }

    private fun result(
        at: String,
        line: String,
    ) = Log.i(AT_TAG, "OVT_HDR_AT: $at $line")

    /** b1's `NATIVE GL: GL_VERSION ..., compute yes|no` line, for the record. */
    private fun glLine(): String {
        val line = shell("logcat -d -s OVT:I").lineSequence().lastOrNull { it.contains("NATIVE GL:") } ?: return ""
        return "gl='${line.substringAfter("NATIVE GL:").trim()}'"
    }

    private fun shell(command: String): String =
        instrumentation.uiAutomation.executeShellCommand(command).use { fd ->
            android.os.ParcelFileDescriptor
                .AutoCloseInputStream(fd)
                .bufferedReader()
                .readText()
        }

    private fun stats(): SurfaceStats = SurfaceStats.read() ?: throw AssertionError("surfaceStats() returned null")

    private fun activityOf(scenario: ActivityScenario<MainActivity>): MainActivity {
        var activity: MainActivity? = null
        scenario.onActivity { activity = it }
        return activity!!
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
        const val AT_TAG = "OVT_HDR_AT"
        const val EINVAL = -22
        const val TIMEOUT_MS = 15_000L
        const val SHELL_TIMEOUT_MS = 60_000L // the first QML load on a cold emulator
        const val POLL_MS = 20L
        const val SETTLE_MS = 500L
        const val UPLOAD_FRAMES = 20
    }
}
