// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.content.ComponentName
import android.content.Context
import android.content.pm.PackageManager
import android.net.Uri
import android.os.SystemClock
import android.provider.DocumentsContract
import android.util.Log
import androidx.test.core.app.ActivityScenario
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Assume.assumeTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File

/**
 * WI-A.401b acceptance tests (chapter 10 §10.4.3) and Reviewer D's part 2 conditions, on the one VideoSurface of the
 * Picture panel's PictureHost, whose NATIVE target is the HDR sibling's window (WI-A.454 part b, D's P5 table in
 * docs/acceptance/wi/WI-A.454.md). Command and record: tools/android/hdr_surface_at.sh,
 * docs/acceptance/wi/WI-A.401b.md.
 *
 * Every test that shows a picture runs twice (D's P6): with the WI-0.052 PQ test pattern given to PictureHost as a
 * decoded picture ([Source.PATTERN], the bytes the sibling's own GLES producer drew until WI-A.454 part b2), and with the decoded
 * 10-bit PQ HEVC clip pq_patches_1000.mp4 ([Source.CLIP], libovt-core's built-in decoder). View ▸ HDR output is set
 * through a debug shell property, not Ctrl+H, so that the tests need no key injection.
 *
 * AT1 and AT3 need an HDR display and AT2 an SDR one. A test the device cannot run logs `OVT_HDR_AT: AT<n> SKIPPED
 * <reason>` and is assumed away (reported as ignored), so an SDR emulator run never reads as an HDR pass; each AT that
 * runs logs `AT<n> PASS ...` at its end. Without a sampleable r16 (#1736) a picture is refused (RND-0001): the AT is
 * then SKIPPED as "output path only", never PASS. The other tests force the app's DisplayCaps to an HDR PQ display
 * (as SiblingSurfaceTest does), so that an SDR emulator exercises the real pl_opengl swapchain, a complete NATIVE
 * failure (C3) and a capability flip.
 *
 * Since WI-A.454 part b2 PictureHost is the window's only producer: while it does not claim the window, the sibling is
 * only attached (hdr_surface.cpp keeps the books, nothing draws), and tools/tests/test_android_sibling_draws_nothing.py
 * keeps output code out of it. The sibling-side checks of b1 (D's A2 and A5) take that form here.
 */
@RunWith(AndroidJUnit4::class)
class HdrSurfaceTest {
    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val context: Context = instrumentation.targetContext
    private val provider = ComponentName(context, TestDocumentsProvider::class.java)
    private val documents = File(context.cacheDir, TestDocumentsProvider.DIR_NAME)

    /** What PictureHost shows (D's P6 (c)). */
    enum class Source { PATTERN, CLIP }

    @Before
    fun reset() {
        FirstQtActivity.ensureClosed() // Qt's QtClipboardManager keeps the first Activity for good (#1622, #1647)
        onMain {
            OvtSession.close()
            OvtNativeTest.resetHdr()
        }
        documents.deleteRecursively()
        documents.mkdirs()
        context.packageManager.setComponentEnabledSetting(
            provider,
            PackageManager.COMPONENT_ENABLED_STATE_ENABLED,
            PackageManager.DONT_KILL_APP,
        )
        shell("logcat -c")
    }

    @After
    fun resetAfter() {
        onMain {
            SiblingWindow.forceDisplayForTest(null) // the real display for the sibling's host backend
            OvtNativeTest.forceHdrTypes(null)
            OvtNativeTest.resetHdr()
            OvtSession.close()
        }
        context.packageManager.setComponentEnabledSetting(
            provider,
            PackageManager.COMPONENT_ENABLED_STATE_DEFAULT,
            PackageManager.DONT_KILL_APP,
        )
        documents.deleteRecursively()
    }

    // AT1: the Lenovo Googlebook 15 (chromebook-hdr role, §14.9.2) presents a PQ stream as Pq10 (Hlg10 on an HLG-only
    // panel) through PictureHost: the active encoding (D's A1), the dataspace set returned 0 (no RND-0050), logcat
    // names BT2020_PQ, and a frame was presented.
    @Test
    fun at1HdrDisplayPresentsPqThroughPictureHost() {
        val types = realHdrTypes()
        val expected = expectedHdrName(types)
        skipUnless("AT1", expected != null, "the display reports no HDR10, HDR10+ or HLG (types ${types.toList()})")
        val active = if (expected == "BT2020_HLG") "Hlg10" else "Pq10"
        for (source in Source.values()) {
            withPicture(source) { main ->
                requireSdrNativeOff("AT1") // never AT1 evidence with the switch on
                hdrOutput(main, true)
                if (awaitNativeOrRefused(main, "AT1 $source")) {
                    skipUnless("AT1", false, "output path only, picture refused: #1736 (no sampleable r16) ${state(main)}")
                }
                val picture = picture(main)
                assertEquals("AT1 $source: active encoding ${state(main)}", active, picture.encoding)
                val log = shell("logcat -d -s OVT_HDR:I OVT:W")
                assertTrue("AT1 $source: OVT_HDR dataspace=$expected in logcat:\n$log", log.contains("dataspace=$expected"))
                assertFalse("AT1 $source: no RND-0050 (the dataspace set returned 0):\n$log", log.contains("RND-0050"))
                assertTrue("AT1 $source: a frame was presented ${state(main)}", SiblingWindow.nativeRendererPresented())
                result("AT1", "PASS source=$source active=${picture.encoding} dataspace=$expected rc=0 ${glLine()}")
                hdrOutput(main, false)
            }
        }
    }

    // AT2 (and C4): on an SDR panel NATIVE is never requested: View ▸ HDR output stays unavailable, PictureHost never
    // claims the sibling's window and draws EMBEDDED Srgb8 (D's A2), and no RND-0050 is logged. The sibling's window
    // is attached and nothing draws into it (b2): the Qt EMBEDDED picture covers it. WI-0.052 AT2 as #1845 reworded it
    // (chapter 13 §13.4.4): the real SDR output, not an `OVT_HDR dataspace=SRGB` line, which nothing logs on an SDR
    // display any more.
    @Test
    fun at2SdrDisplayNeverRequestsNative() {
        val types = realHdrTypes()
        skipUnless("AT2", expectedHdrName(types) == null, "the display is HDR (types ${types.toList()}); AT2 needs SDR")
        for (source in Source.values()) {
            withPicture(source) { main ->
                val claims = onMain { SiblingWindow.claimsForTest }
                hdrOutput(main, true) // asked for; DisplayCaps says SDR, so nothing may switch
                waitUntil("AT2 $source: frames drawn EMBEDDED", detail = { state(main) }) { picture(main).rendered > 0 }
                SystemClock.sleep(SETTLE_MS)
                assertEquals("AT2 $source: HDR output unavailable ${state(main)}", false, main.shellValueNow("hdrCapable"))
                assertEquals("AT2 $source: never claimed ${state(main)}", claims, onMain { SiblingWindow.claimsForTest })
                val picture = picture(main)
                assertFalse("AT2 $source: not NATIVE ${state(main)}", picture.nativeActive)
                assertEquals("AT2 $source: EMBEDDED Srgb8 ${state(main)}", "Srgb8", picture.encoding)
                // b2 (row 1 of D's list): the window is attached, only the lifecycle holds it, nothing renders into it.
                val s = stats()
                assertTrue("AT2 $source: the sibling's window is attached: $s ${state(main)}", s.ready && s.held == 1L)
                assertFalse("AT2 $source: the host holds no window ${state(main)}", onMain { main.hdrSurfaceView.hostHoldsWindow })
                assertFalse("AT2 $source: the renderer holds no window ${state(main)}", SiblingWindow.nativeRendererHoldsWindow())
                val log = shell("logcat -d -s OVT_HDR:I OVT:I")
                assertFalse("AT2 $source: no RND-0050:\n$log", log.contains("RND-0050"))
                assertFalse("AT2 $source: NATIVE never requested (no NATIVE GL line):\n$log", log.contains("NATIVE GL:"))
                result(
                    "AT2",
                    "PASS source=$source EMBEDDED Srgb8, no claim, no RND-0050, NATIVE not requested " +
                        "hdrCapable=${main.shellValueNow("hdrCapable")}",
                )
                hdrOutput(main, false)
            }
        }
    }

    // AT3: on the HDR display, a refused dataspace (fault injection: -22, as a window without HDR support answers)
    // gives one RND-0050 and `OVT_HDR dataspace=SRGB`, and then EMBEDDED Srgb8 (§10.4.3, the RND-0050 row): the host
    // lets the window go, the hole is never cut, the item draws the picture (D's A3), and HDR output stays unavailable
    // for the process, so the host does not claim again.
    @Test
    fun at3RefusedDataspaceGivesEmbeddedSrgb8WithOneRnd0050() {
        val types = realHdrTypes()
        skipUnless("AT3", expectedHdrName(types) != null, "the display reports no HDR type; AT3 needs an HDR panel")
        for (source in Source.values()) {
            onMain { OvtNativeTest.resetHdr() } // HDR output back on for the process, for the second source
            shell("logcat -c")
            withPicture(source) { main ->
                requireSdrNativeOff("AT3")
                // Only now, once the sibling is ready (b1 needed that order; it stays, the test reads better so).
                onMain { OvtNativeTest.failHdr(EINVAL, false) }
                refusedNativeGoesEmbedded(main, "AT3 $source")
                val log = shell("logcat -d -s OVT_HDR:I OVT:W")
                assertEquals("AT3 $source: RND-0050 logged once:\n$log", 1, Regex("RND-0050").findAll(log).count())
                assertTrue("AT3 $source: OVT_HDR dataspace=SRGB:\n$log", log.contains("dataspace=SRGB"))
                val caps = ProbedDisplayCaps.read()
                assertTrue("AT3 $source: DisplayCaps says why: $caps", caps?.reason.orEmpty().contains("RND-0050"))
                result("AT3", "PASS source=$source EMBEDDED Srgb8 RND-0050 x1 dataspace=SRGB (injected rc $EINVAL)")
                hdrOutput(main, false)
            }
        }
    }

    // Any device: forced HDR10 types make PictureHost take the NATIVE path on the real EGL (on the SDR emulator too):
    // dataspace before and after the surface, the 10-bit config search and the pl_opengl swapchain. Where the driver
    // has no RGB10A2 window config (SwiftShader may not), the start ends in SRGB with the 10-bit reason, and that goes
    // EMBEDDED as a refused dataspace does (§10.4.3, accepted spec-question #1826).
    @Test
    fun forcedHdrTypesDrawThroughTheGlSwapchain() {
        for (source in Source.values()) {
            onMain { OvtNativeTest.resetHdr() }
            withPicture(source) { main ->
                requireSdrNativeOff("forced-HDR") // its SRGB branch proves the EMBEDDED rule
                forceHdrApp(main, true)
                val before = onMain { SiblingWindow.claimsForTest } // process-wide: earlier tests' claims count too
                val rowsBefore = rndRows(main, "RND-0051") // Diagnostics outlives a test, as the claim counter does
                hdrOutput(main, true)
                waitUntil("forced $source: the host claims the sibling", SHELL_TIMEOUT_MS, detail = { state(main) }) {
                    onMain { SiblingWindow.claimsForTest } > before
                }
                waitUntil("forced $source: NATIVE, or EMBEDDED after an SDR start", detail = { state(main) }) {
                    val p = picture(main)
                    (p.nativeActive && SiblingWindow.nativeRendererPresented()) ||
                        (!onMain { SiblingWindow.claimed } && !SiblingWindow.nativeRendererHoldsWindow())
                }
                val picture = picture(main)
                // libovt-render's process-wide reason. The Display panel's reason (display_probe()) describes the real
                // display, so on the SDR emulator with the app's caps forced it says "no HDR mode", which is right
                // there; on a real HDR panel it gives this 10-bit reason too (apply_hdr_disabled_to_android_caps).
                val reason = HdrSurfaceState.read().hdrReason
                if (picture.nativeActive) {
                    assertEquals("forced $source: Pq10 ${state(main)}", "Pq10", picture.encoding)
                    assertEquals("forced $source: no RND-0051 row on a NATIVE start", rowsBefore, rndRows(main, "RND-0051"))
                } else {
                    assertEquals("forced $source: an SDR start has the 10-bit reason ${state(main)}", HDR_REASON_10_BIT, reason)
                    // The panel half: on a real HDR panel the Display panel gives the same reason.
                    val panel = onMain { ProbedDisplayCaps.read() }?.reason
                    if (realHdrTypes().isNotEmpty()) {
                        assertEquals("forced $source: the Display panel's reason ${state(main)}", HDR_REASON_10_BIT, panel)
                    } else {
                        Log.i(AT_TAG, "OVT_HDR_AT: forced-HDR source=$source panel reason not checked (SDR display): '$panel'")
                    }
                    assertEquals("forced $source: EMBEDDED Srgb8 ${state(main)}", "Srgb8", picture.encoding)
                    // RND-0051 is a Warning (§10.8, #1844): one Diagnostics row, and no badge over the picture.
                    assertEquals("forced $source: no badge ${state(main)}", "", picture.badge)
                    waitUntil("forced $source: one RND-0051 Warning row in Diagnostics", detail = { state(main) }) {
                        rndRows(main, "RND-0051") > rowsBefore
                    }
                    SystemClock.sleep(SETTLE_MS)
                    assertEquals(
                        "forced $source: exactly one new RND-0051 row ${state(main)}",
                        rowsBefore + 1,
                        rndRows(main, "RND-0051"),
                    )
                }
                assertTrue("forced $source: the NATIVE GL line was logged", glLine().isNotEmpty())
                Log.i(
                    AT_TAG,
                    "OVT_HDR_AT: forced-HDR allow_sdr_native=0 source=$source nativeActive=${picture.nativeActive} " +
                        "active=${picture.encoding} " +
                        "reason='$reason' presented=${SiblingWindow.nativeRendererPresented()} error='${picture.error}' ${glLine()}",
                )
                hdrOutput(main, false)
            }
        }
    }

    // WI-A.411 (#1736) device record: the set_frame time of a 3840x2160 10-bit 4:2:0 PQ picture on the device's own
    // format (R16 UNORM where EXT_texture_norm16 exists) and with the R16F fallback forced by the test-only switch. A
    // record, not a budget: it logs `OVT_HDR_AT: A411-UPLOAD ...` for docs/acceptance/wi/WI-A.411.md and fails only when
    // an upload is refused or nothing was timed. Since WI-A.454 part b2 it runs on a VideoSurface of the hook's own,
    // EMBEDDED on a GLES context of its own (Reviewer D's three conditions): the line names that context's GL, the app
    // is idle (no stream open, the sibling not claimed, PictureHost's renderer on no window), and the record row says
    // so.
    @Test
    fun uploadTimeOfA4k10BitPictureOnBothPlaneFormats() {
        withAttachedSibling { main ->
            assertEquals("idle: no stream open", null, onMain { OvtSession.current })
            assertFalse("idle: the sibling is not claimed", onMain { SiblingWindow.claimed })
            assertFalse("idle: the renderer holds no window", SiblingWindow.nativeRendererHoldsWindow())
            assertEquals("idle: only the lifecycle holds the window: ${stats()}", 1L, stats().held)
            assertFalse("idle: the host holds no window", onMain { main.hdrSurfaceView.hostHoldsWindow })
            for (forceHalf in listOf(false, true)) {
                var line = ""
                onMain { line = OvtNativeTest.timeHdrUpload(forceHalf, UPLOAD_FRAMES) ?: "error=null" }
                Log.i(AT_TAG, "OVT_HDR_AT: A411-UPLOAD context=EMBEDDED $line")
                assertTrue("timed $UPLOAD_FRAMES uploads: $line", line.startsWith("frames=$UPLOAD_FRAMES "))
                assertTrue("the hook's own context's GL line: $line", line.contains("gl='EMBEDDED GL: GL_VERSION "))
                assertTrue(
                    "its GL line has the r16 and subnormals words: $line",
                    Regex(""", r16 \w+, subnormals \S+'""").containsMatchIn(line),
                )
                assertTrue("no upload error: $line", line.endsWith(" error="))
            }
        }
    }

    // C3: when NATIVE fails completely (every eglCreateWindowSurface fails), the host goes back to EMBEDDED with the
    // hole not cut (D's stronger meaning with one VideoSurface): the renderer never presents, the panel says why with
    // an RND code, the item draws the picture, no window reference is left anywhere (D's A4, as b1 changes it: the
    // producer gave its reference up at the claim, checkNoWindowHeld), and the shell is up. No retry per draw: the
    // claim count stays over more frames and a hide/show of the sibling.
    @Test
    fun aCompleteNativeFailureStaysEmbeddedWithTheHoleNotCut() {
        for (source in Source.values()) {
            onMain { OvtNativeTest.resetHdr() }
            withPicture(source) { main ->
                requireSdrNativeOff("C3")
                forceHdrApp(main, true)
                // After the sibling is ready: the fault fails every window surface, the sibling's own SDR one too.
                onMain { OvtNativeTest.failHdr(0, true) }
                val before = onMain { SiblingWindow.claimsForTest }
                hdrOutput(main, true)
                val claims = awaitClaimThenRelease(main, "C3 $source", before)
                val picture = picture(main)
                assertFalse("C3 $source: never NATIVE ${state(main)}", picture.nativeActive)
                assertFalse("C3 $source: nothing presented ${state(main)}", SiblingWindow.nativeRendererPresented())
                assertTrue("C3 $source: the reason has an RND code ${state(main)}", picture.error.startsWith("RND-"))
                checkNoWindowHeld(main, "C3 $source")
                val rendered = picture.rendered
                onMain {
                    val session = main.hdrSurfaceView.session
                    OvtNative.nativeSetVisible(session, false)
                    OvtNative.nativeSetVisible(session, true)
                    main.redrawPictureForTest() // more frames of the still picture
                }
                waitUntil("C3 $source: the item keeps drawing", detail = { state(main) }) { picture(main).rendered > rendered }
                SystemClock.sleep(SETTLE_MS)
                assertEquals("C3 $source: no retry per draw ${state(main)}", claims, onMain { SiblingWindow.claimsForTest })
                assertFalse("C3 $source: the hole is never cut ${state(main)}", picture(main).nativeActive)
                assertTrue("C3 $source: the shell is still up", main.isShellReady)
                result("C3", "PASS source=$source claims=$claims EMBEDDED error='${picture.error}'")
                hdrOutput(main, false)
            }
            stats().let { assertEquals("C3 $source: balanced after close: $it", it.acquired, it.released) }
        }
    }

    // Option 1 (NATIVE only for Pq10/Hlg10) after a downgrade: a refused dataspace makes the NATIVE start SRGB, so the
    // host is already EMBEDDED and has let the window go (the AT3 ruling). A flip of the display to SDR and back then
    // brings no new claim, no second RND-0050 and no new window reference: HDR stays off for the process.
    @Test
    fun aDowngradedNativeStaysEmbeddedWhenTheDisplayFlips() {
        for (source in Source.values()) {
            onMain { OvtNativeTest.resetHdr() }
            shell("logcat -c")
            withPicture(source) { main ->
                requireSdrNativeOff("downgrade")
                onMain { OvtNativeTest.failHdr(EINVAL, false) } // once the sibling is ready, as in AT3
                forceHdrApp(main, true)
                val claims = refusedNativeGoesEmbedded(main, "downgrade $source")
                val before = waitForSettledWindow(main)
                forceHdrApp(main, false)
                SystemClock.sleep(SETTLE_MS)
                forceHdrApp(main, true)
                SystemClock.sleep(SETTLE_MS)
                assertEquals("downgrade $source: no new claim ${state(main)}", claims, onMain { SiblingWindow.claimsForTest })
                assertFalse("downgrade $source: still EMBEDDED ${state(main)}", picture(main).nativeActive)
                val now = stats()
                assertEquals("downgrade $source: the same window, no new reference: $now", before.acquired, now.acquired)
                checkNoWindowHeld(main, "downgrade $source")
                val log = shell("logcat -d -s OVT_HDR:I OVT:W")
                assertEquals("downgrade $source: RND-0050 logged once:\n$log", 1, Regex("RND-0050").findAll(log).count())
                hdrOutput(main, false)
            }
            stats().let { assertEquals("downgrade $source: balanced after close: $it", it.acquired, it.released) }
        }
    }

    // D's condition 1: a capability flip while NATIVE hands the window over completely, without a new Surface: an SDR
    // display makes the host let go (EMBEDDED, the renderer releases its window reference), HDR again makes it claim
    // and present again. Never two holders at once (D's A5 as b2 keeps it): the window goes from the lifecycle to the
    // host at the claim and stays there, so the renderer and the lifecycle never both hold it. Nothing is left after
    // close.
    @Test
    fun aCapabilityFlipWhileAttachedHandsTheWindowOver() {
        for (source in Source.values()) {
            onMain {
                OvtNativeTest.resetHdr()
                // The hand-over itself, also where the GPU has no 10-bit window config (the emulators): an SDR NATIVE
                // start stays on the window (Reviewer D's conditions; the EMBEDDED rule is AT3's and C3's).
                OvtNativeTest.allowSdrNativeForTest(true)
            }
            withPicture(source) { main ->
                forceHdrApp(main, true)
                hdrOutput(main, true)
                if (awaitNativeOrRefused(main, "flip $source")) {
                    skipUnless("flip", false, "picture refused: #1736 (no sampleable r16) ${state(main)}")
                }
                checkNeverBoth(main, "NATIVE")
                val before = waitForSettledWindow(main)
                forceHdrApp(main, false)
                waitUntil("flip $source: the host lets the window go", detail = { state(main) }) {
                    !onMain { SiblingWindow.claimed } && !SiblingWindow.nativeRendererHoldsWindow() && !picture(main).nativeActive
                }
                checkNeverBoth(main, "after the flip to SDR")
                forceHdrApp(main, true)
                awaitNativeOrRefused(main, "flip back $source")
                assertTrue("flip $source: NATIVE again ${state(main)}", picture(main).nativeActive)
                checkNeverBoth(main, "NATIVE again")
                result("flip", "PASS source=$source")
                val now = stats()
                assertEquals("flip $source: the same window, no new reference: $now", before.acquired, now.acquired)
                checkHeldOnceByTheHost(main, "flip $source")
                hdrOutput(main, false)
            }
            val end = stats()
            assertEquals("flip $source: acquired == released after close: $end", end.acquired, end.released)
            assertEquals("flip $source: no window held after close: $end", 0L, end.held)
            assertFalse("flip $source: the renderer holds no window", SiblingWindow.nativeRendererHoldsWindow())
            assertFalse("flip $source: the host's claim is gone", onMain { SiblingWindow.claimed })
        }
    }

    // Reviewer D's C2 (WI-A.401b part 2), moved here from HdrSurfaceGeometryTest in b2 because it needs a picture: the
    // Activity is destroyed (recreated) while PictureHost presents the clip NATIVE on the sibling's window, with frames
    // still asked for. The host publishes EMBEDDED, the renderer has left the window before the window goes (the
    // surfaceDestroyed line), no BufferQueue is abandoned under a buffer and no EGL call fails, every window reference
    // is released, and the new shell comes up. A GPU without a 10-bit window config (the emulators) ends an HDR start
    // in SRGB, which goes EMBEDDED: then the SDR-native switch keeps NATIVE on the window, and the result line says
    // allow_sdr_native=1. A device with one (the Fold) runs it with the switch off.
    @Test
    fun destroyingTheActivityWhileNativeReleasesEverything() {
        onMain { OvtNativeTest.resetHdr() }
        if (!destroyWhileNative(allowSdrNative = false)) {
            Log.i(AT_TAG, "OVT_HDR_AT: C2 no 10-bit window config here (${HdrSurfaceState.read().hdrReason}); again with the switch")
            onMain {
                OvtNativeTest.resetHdr()
                OvtNativeTest.allowSdrNativeForTest(true)
            }
            assertTrue("C2: NATIVE with the SDR-native switch", destroyWhileNative(allowSdrNative = true))
        }
    }

    /** C2's run; false when NATIVE never started because the HDR start fell back (no 10-bit window config). */
    private fun destroyWhileNative(allowSdrNative: Boolean): Boolean {
        var ran = false
        withPictureScenario(Source.CLIP) { scenario, main ->
            forceHdrApp(main, true)
            val before = onMain { SiblingWindow.claimsForTest }
            hdrOutput(main, true)
            waitUntil("C2: the host claims the sibling", SHELL_TIMEOUT_MS, detail = { state(main) }) {
                onMain { SiblingWindow.claimsForTest } > before
            }
            waitUntil("C2: NATIVE presents, or EMBEDDED after an SDR start", detail = { state(main) }) {
                val p = picture(main)
                (p.nativeActive && SiblingWindow.nativeRendererPresented()) ||
                    (!onMain { SiblingWindow.claimed } && !SiblingWindow.nativeRendererHoldsWindow())
            }
            if (!picture(main).nativeActive) {
                assertFalse("C2: the SDR-native switch keeps NATIVE ${state(main)}", allowSdrNative)
                assertEquals("C2: an SDR start has the 10-bit reason ${state(main)}", HDR_REASON_10_BIT, HdrSurfaceState.read().hdrReason)
                hdrOutput(main, false)
                return@withPictureScenario
            }
            ran = true
            checkHeldOnceByTheHost(main, "C2 before the destroy")
            shell("logcat -c")
            Log.i(AT_TAG, "OVT_HDR_AT: C2 destroying the Activity")
            // Frames asked for, one maybe in flight. The test seams have no playback hook, so redraws stand in for play.
            onMain { repeat(DESTROY_FRAMES) { main.redrawPictureForTest() } }
            scenario.recreate()
            val next = activityOf(scenario)
            waitUntil("C2: the new shell is up", SHELL_TIMEOUT_MS) { onMain { next.qtStarted && next.isShellReady } }
            // This process only (the instrumentation runs in the app's): other apps' EGL lines are not ours (D's S3).
            val log = shell("logcat -d --pid=${android.os.Process.myPid()}")
            val destroyed = log.lineSequence().filter { it.contains("OVT: sibling surfaceDestroyed: back from PictureHost") }.toList()
            assertTrue("C2: the window came back from PictureHost at surfaceDestroyed:\n$log", destroyed.isNotEmpty())
            // The handover (§11.5.5 item 6) waits only for a frame in flight, at most 250 ms, and the renderer keeps its own
            // reference until its next frame leaves the window: renderer=true in that line is allowed (no frame was in
            // flight, or it ended). What must not happen is a frame that outlived the bound.
            assertFalse("C2: a frame in flight outlived the 250 ms handover:\n$log", log.contains("did not end within"))
            assertTrue(
                "C2: the host published EMBEDDED after the destroy:\n$log",
                log.lineSequence().any { it.contains("OVT: native host want=") && it.contains(" native=0 ") },
            )
            assertFalse("C2: no BufferQueue abandoned under a buffer:\n$log", log.contains("BufferQueue has been abandoned"))
            assertFalse("C2: no EGL error:\n$log", Regex("""EGL_BAD_\w+|egl\w+ failed""").containsMatchIn(log))
            // D's A1: the renderer let go of the destroyed Activity's window by itself, before HDR output goes off (which
            // would release it anyway): it holds none, or only the new view's window, with no old reference left to drop.
            waitUntil("C2: the renderer left the old window by itself", detail = { state(next) }) {
                SiblingWindow.nativeRendererHoldsOnlyPublished()
            }
            hdrOutput(next, false) // HdrView outlives the Activity: the new one would claim again
            waitUntil("C2: the renderer holds no window", detail = { state(next) }) { !SiblingWindow.nativeRendererHoldsWindow() }
            val s = waitForSettledWindow(next)
            assertEquals("C2: only the new view's own reference is held: $s", 1L, s.held)
            assertEquals("C2: every other reference released: $s", s.acquired - 1L, s.released)
            assertTrue("C2: the new shell is still up", next.isShellReady)
            result("C2", "PASS source=CLIP destroyed while NATIVE, handover within the bound, refs balanced $destroyed ${glLine()}")
        }
        stats().let { assertEquals("C2: balanced after close: $it", it.acquired, it.released) }
        return ran
    }

    /** PictureHost's state as AndroidShell.qml's `pictureStateForTest` gives it. */
    data class PictureState(
        val nativeActive: Boolean,
        val encoding: String,
        val rendered: Int,
        val error: String,
        val badge: String,
    )

    private fun picture(main: MainActivity): PictureState {
        val text = main.shellValueNow("pictureStateForTest").toString()

        fun field(key: String) =
            Regex("""\b$key=(\S*)""")
                .find(text)
                ?.groupValues
                ?.get(1)
                .orEmpty()
        return PictureState(
            field("nativeActive") == "true",
            field("encoding"),
            field("rendered").toIntOrNull() ?: 0,
            text.substringAfter(" error=", ""),
            text.substringAfter(" badge=", "").substringBefore(" error="),
        )
    }

    /**
     * Waits until PictureHost presents to the sibling with the hole cut (false), or the picture was refused because
     * the GPU has no sampleable r16 (true, #1736: the host went back to EMBEDDED with RND-0001).
     */
    private fun awaitNativeOrRefused(
        main: MainActivity,
        what: String,
    ): Boolean {
        waitUntil("$what: the host claims the sibling", SHELL_TIMEOUT_MS, detail = { state(main) }) {
            onMain { SiblingWindow.claimed } || picture(main).nativeActive || refusedNoR16(main)
        }
        waitUntil("$what: NATIVE presents with the hole cut", detail = { state(main) }) {
            val p = picture(main)
            (p.nativeActive && SiblingWindow.nativeRendererPresented()) || refusedNoR16(main)
        }
        return refusedNoR16(main)
    }

    /** D's condition 4: a test that proves the EMBEDDED rule runs with the SDR NATIVE test switch off. */
    private fun requireSdrNativeOff(what: String) {
        assertFalse("$what: the allow_sdr_native test switch is off", OvtNativeTest.sdrNativeAllowedForTest())
    }

    private fun refusedNoR16(main: MainActivity) = picture(main).error.contains("sampleable r16")

    /**
     * Waits until the host claimed the sibling once more than [before] (the counter is process-wide: it carries over
     * from earlier tests) and let it go again (a failed NATIVE start); returns the claims.
     */
    private fun awaitClaimThenRelease(
        main: MainActivity,
        what: String,
        before: Int,
    ): Int {
        waitUntil("$what: the host claimed the sibling", SHELL_TIMEOUT_MS, detail = { state(main) }) {
            onMain { SiblingWindow.claimsForTest } > before
        }
        waitUntil("$what: the host let the window go, EMBEDDED", detail = { state(main) }) {
            !onMain { SiblingWindow.claimed } && !SiblingWindow.nativeRendererHoldsWindow() && !picture(main).nativeActive
        }
        return onMain { SiblingWindow.claimsForTest }
    }

    /** AT3 and the downgrade: the refused dataspace's NATIVE start goes back to EMBEDDED Srgb8 (D's A3). */
    private fun refusedNativeGoesEmbedded(
        main: MainActivity,
        what: String,
    ): Int {
        val before = onMain { SiblingWindow.claimsForTest }
        val rowsBefore = rndRows(main, "RND-0050") // Diagnostics outlives a test, as the claim counter does
        hdrOutput(main, true)
        val claims = awaitClaimThenRelease(main, what, before)
        val rendered = picture(main).rendered
        onMain { main.redrawPictureForTest() } // a still picture: one more frame on request
        waitUntil("$what: the item draws frames", detail = { state(main) }) { picture(main).rendered > rendered }
        val picture = picture(main)
        assertEquals("$what: EMBEDDED Srgb8 ${state(main)}", "Srgb8", picture.encoding)
        assertFalse("$what: the hole is not cut ${state(main)}", picture.nativeActive)
        SystemClock.sleep(SETTLE_MS) // HDR is off for the process: no new claim
        assertEquals("$what: no new claim ${state(main)}", claims, onMain { SiblingWindow.claimsForTest })
        val caps = onMain { ProbedDisplayCaps.read() }
        assertNotNull("$what: libovt-render's display caps", caps)
        // The field itself, so that a probe line without hdr_capable cannot pass.
        assertEquals("$what: HDR off for the process in libovt-render's display caps: $caps", "0", caps!!.fields["hdr_capable"])
        // RND-0050 is a Warning (§10.8): one Diagnostics row, and no badge over the picture (§11.7, #1533).
        assertEquals("$what: no badge ${state(main)}", "", picture(main).badge)
        waitUntil("$what: one RND-0050 Warning row in Diagnostics", detail = { state(main) }) {
            rndRows(main, "RND-0050") > rowsBefore
        }
        SystemClock.sleep(SETTLE_MS)
        assertEquals("$what: exactly one new RND-0050 row ${state(main)}", rowsBefore + 1, rndRows(main, "RND-0050"))
        // The Picture panel re-probes DisplayCaps when a NATIVE start falls back (PictureHost.nativeFellBack),
        // so View ▸ HDR output is unavailable now, a forced HDR display (the downgrade) included.
        waitUntil("$what: View ▸ HDR output unavailable now", detail = { state(main) }) {
            main.shellValueNow("hdrCapable") == false
        }
        return claims
    }

    /**
     * D's A5 in b2's form, "never two holders": while the renderer holds the window the lifecycle holds none, and
     * while the lifecycle holds it the host does not. It rests on the hand-off at the claim (HdrSurfaceView.claimChanged:
     * nativeSurfaceDestroyed, then SiblingWindow.nativeAttach).
     */
    private fun checkNeverBoth(
        main: MainActivity,
        what: String,
    ) {
        val s = stats()
        val renderer = SiblingWindow.nativeRendererHoldsWindow()
        val host = onMain { main.hdrSurfaceView.hostHoldsWindow }
        assertFalse("never two holders, $what: renderer and lifecycle ($s) ${state(main)}", renderer && s.held > 0)
        assertFalse("never two holders, $what: lifecycle ($s) and host ${state(main)}", host && s.held > 0)
    }

    /** Launches MainActivity, opens [source] in the Picture panel and runs [block] with the Activity. */
    private fun withPicture(
        source: Source,
        block: (MainActivity) -> Unit,
    ) = withPictureScenario(source) { _, main -> block(main) }

    /** [withPicture], with the scenario too (C2 recreates the Activity). */
    private fun withPictureScenario(
        source: Source,
        block: (ActivityScenario<MainActivity>, MainActivity) -> Unit,
    ) {
        TestLaunch.scenario().use { scenario ->
            val main = activityOf(scenario)
            waitUntil("Qt has started", SHELL_TIMEOUT_MS) { main.qtStarted }
            waitUntil("the QML root is READY", SHELL_TIMEOUT_MS) { main.isShellReady }
            waitUntil("the natives are registered") { SiblingWindow.nativesReady }
            hdrOutput(main, false) // HdrView outlives the Activity: an earlier test may have left it on
            onMain { main.forceHdrDisplayForTest(false) } // the real display's caps, likewise
            when (source) {
                Source.CLIP -> {
                    onMain { main.filePicker.open(assetDocument(PQ_CLIP), persist = false) }
                    waitUntil("the clip is open", SHELL_TIMEOUT_MS) { OvtSession.current?.displayName == PQ_CLIP }
                    waitUntil("the first picture is decoded", SHELL_TIMEOUT_MS, detail = { state(main) }) { hasPicture(main) }
                }
                Source.PATTERN -> {
                    // Since WI-1.132 (#2007) the Y4M stream has a decoder: its own picture is awaited first, so it
                    // can't replace the pattern later (#2071); the one-frame stream brings no other.
                    onMain { main.filePicker.open(y4mDocument(), persist = false) }
                    waitUntil("the stream is open", SHELL_TIMEOUT_MS) { OvtSession.current?.displayName == Y4M }
                    waitUntil("the stream's own picture is decoded", SHELL_TIMEOUT_MS, detail = { state(main) }) {
                        hasPicture(main)
                    }
                    showPattern(main)
                }
            }
            waitUntil("the sibling is shown over the picture area", SHELL_TIMEOUT_MS) {
                onMain { main.hdrSurfaceView.pictureVisible }
            }
            waitUntil("the sibling is ready", detail = { "${stats()} ${state(main)}" }) { stats().ready }
            block(scenario, main)
        }
    }

    /** The pattern as the Picture panel's picture (a new generation), which nothing may replace within 2 SETTLE_MS. */
    private fun showPattern(main: MainActivity) {
        fun generation() = Regex(" picture=(\\d+)").find(main.shellValueNow("pictureStateForTest").toString())?.groupValues?.get(1)
        val before = generation()
        onMain { main.showPatternPictureForTest(false) }
        waitUntil("the Picture panel has the pattern", detail = { state(main) }) {
            generation().let { it != null && it != before } && hasPicture(main)
        }
        val shown = generation()
        SystemClock.sleep(2 * SETTLE_MS)
        if (generation() != shown || !hasPicture(main)) {
            throw AssertionError("the pattern was replaced or cleared (generation $shown) ${state(main)}")
        }
    }

    private fun hasPicture(main: MainActivity): Boolean = main.shellValueNow("pictureStateForTest").toString().contains("hasPicture=true")

    /**
     * The display forced to HDR PQ (or SDR, on an HDR panel too) for the app's DisplayCaps and the sibling's host
     * backend, as SiblingSurfaceTest does ([MainActivity.forceHdrDisplayForTest],
     * [MainActivity.forceSdrDisplayForTest]).
     * Not [OvtNativeTest.forceHdrTypes]: that forces libovt-render's display probe, not the app's DisplayCaps
     * (b1 also needed this because the sibling's own producer then started NATIVE first; b2 removed it).
     */
    private fun forceHdrApp(
        main: MainActivity,
        hdr: Boolean,
    ) {
        onMain { if (hdr) main.forceHdrDisplayForTest(true) else main.forceSdrDisplayForTest() }
        waitUntil("View ▸ HDR output is ${if (hdr) "enabled" else "disabled"}", detail = { state(main) }) {
            (main.shellValueNow("hdrCapable") == true) == hdr
        }
    }

    /** View ▸ HDR output, through the debug shell property (no key). */
    private fun hdrOutput(
        main: MainActivity,
        on: Boolean,
    ) {
        onMain { main.setHdrOutputForTest(on) }
        waitUntil("HDR output is ${if (on) "on" else "off"}", detail = { state(main) }) {
            main.shellValueNow("hdrOutputForTest") == on
        }
    }

    /**
     * Since b1 the sibling's producer lets go of its window reference when PictureHost claims the window
     * (HdrSurfaceView.claimChanged: nativeSurfaceDestroyed, then SiblingWindow.nativeAttach) and does not take it back
     * when the host lets go (EMBEDDED: the Qt picture is opaque over the sibling). So the lifecycle's own count is 0
     * then. The leak proof is about the holders together: NATIVE = exactly one, the host (its SiblingWindow reference,
     * which the renderer uses), the lifecycle none; EMBEDDED after a fallback = none at all, and the lifecycle's
     * references balanced. The lifecycle's count is a count; the host side has none, so only its presence is checked
     * (hostHoldsWindow, nativeRendererHoldsWindow). That it is one reference, not more, rests on the code: the
     * sibling keeps one ANativeWindow pointer (android_native_host.cpp Sibling::attach releases the one it replaces),
     * and the renderer one per frame through ExternalWindowHandover.
     */
    private fun checkHeldOnceByTheHost(
        main: MainActivity,
        what: String,
    ) {
        val s = stats()
        assertEquals("$what: the lifecycle holds no window while the host does: $s", 0L, s.held)
        assertEquals("$what: its references balanced: $s", s.acquired, s.released)
        assertTrue("$what: the host holds the window ${state(main)}", onMain { main.hdrSurfaceView.hostHoldsWindow })
        assertTrue("$what: the renderer uses it ${state(main)}", SiblingWindow.nativeRendererHoldsWindow())
    }

    private fun checkNoWindowHeld(
        main: MainActivity,
        what: String,
    ) {
        val s = stats()
        assertEquals("$what: the lifecycle holds no window: $s", 0L, s.held)
        assertEquals("$what: its references balanced: $s", s.acquired, s.released)
        assertFalse("$what: the host holds no window ${state(main)}", onMain { main.hdrSurfaceView.hostHoldsWindow })
        assertFalse("$what: the renderer holds none ${state(main)}", SiblingWindow.nativeRendererHoldsWindow())
    }

    private fun rndRows(
        main: MainActivity,
        code: String,
    ) = Regex(code).findAll(main.shellValueNow("diagnosticsForTest").toString()).count()

    private fun state(main: MainActivity): String {
        val sibling =
            onMain {
                "claimed=${SiblingWindow.claimed} claims=${SiblingWindow.claimsForTest} " +
                    "hostHolds=${main.hdrSurfaceView.hostHoldsWindow} renderer=${SiblingWindow.nativeRendererHoldsWindow()} " +
                    "presented=${SiblingWindow.nativeRendererPresented()}"
            }
        return "$sibling hdrCapable=${main.shellValueNow("hdrCapable")} hdrOutput=${main.shellValueNow("hdrOutputForTest")} " +
            "picture={${main.shellValueNow("pictureStateForTest")}} sibling={${HdrSurfaceState.read()}}"
    }

    /** The test APK's asset [name], copied into the test provider, as a document URI. */
    private fun assetDocument(name: String): Uri {
        instrumentation.context.assets
            .open(name)
            .use { input -> File(documents, name).outputStream().use { input.copyTo(it) } }
        return DocumentsContract.buildDocumentUri(TestDocumentsProvider.authority(context.packageName), name)
    }

    /** A one-frame 64x36 4:2:0 Y4M stream in the test provider (it opens the Picture panel). */
    private fun y4mDocument(): Uri {
        val header = "YUV4MPEG2 W64 H36 F25:1 Ip A1:1 C420jpeg\nFRAME\n".toByteArray(Charsets.US_ASCII)
        File(documents, Y4M).writeBytes(header + ByteArray(64 * 36 * 3 / 2) { 128.toByte() })
        return DocumentsContract.buildDocumentUri(TestDocumentsProvider.authority(context.packageName), Y4M)
    }

    private fun withAttachedSibling(block: (MainActivity) -> Unit) {
        TestLaunch.scenario().use { scenario ->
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
    ) = Log.i(AT_TAG, "OVT_HDR_AT: $at $line" + if (OvtNativeTest.sdrNativeAllowedForTest()) " allow_sdr_native=1" else "")

    /** PictureHost's `NATIVE GL: GL_VERSION ..., compute yes|no` line, for the record. */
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

        // render/src/platform/android_egl_rules.h kHdrReason10Bit, word for word.
        const val HDR_REASON_10_BIT = "10-bit EGL window surface unavailable on this GPU; SDR output"
        const val TIMEOUT_MS = 15_000L
        const val SHELL_TIMEOUT_MS = 60_000L // the first QML load on a cold emulator
        const val POLL_MS = 20L
        const val SETTLE_MS = 500L
        const val UPLOAD_FRAMES = 20
        const val DESTROY_FRAMES = 5
        const val PQ_CLIP = "pq_patches_1000.mp4" // 1920x1080 HEVC Main 10, BT.2020 PQ, 3 frames, CC0
        const val Y4M = "pattern.y4m"
    }
}
