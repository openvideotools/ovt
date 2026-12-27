// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.os.Build
import android.os.SystemClock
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

/**
 * WI-4.458 acceptance tests (chapter 10 §10.4.5): libovt-render's Android `display_probe()`, fed by the report Kotlin's
 * DisplayCaps pushes through JNI, and its re-probe hook reaching the app's DisplayCaps (View ▸ HDR output). Record:
 * docs/acceptance/wi/WI-4.458.md.
 *
 * AT1 needs an SDR panel (the emulator stands in for the Pixel Tablet) and AT2 an HDR10 one (the Fold, the Lenovo
 * Googlebook for `android-hdr`). A test the device cannot run logs `OVT_CAPS_AT: AT<n> SKIPPED <reason>` and is assumed
 * away; each AT that runs logs `AT<n> PASS ...`. The forced-types test runs everywhere.
 */
@RunWith(AndroidJUnit4::class)
class DisplayCapsProbeTest {
    private val instrumentation = InstrumentationRegistry.getInstrumentation()

    @Before
    fun reset() {
        FirstQtActivity.ensureClosed() // Qt's QtClipboardManager keeps the first Activity for good (#1622, #1647)
        onMain { OvtNativeTest.resetHdr() }
    }

    @After
    fun resetAfter() {
        onMain {
            OvtNativeTest.forceHdrTypes(null)
            OvtNativeTest.resetHdr()
        }
    }

    // AT1: an SDR panel (no HDR types) probes as not capable, with the §10.4.5 reason and source.
    @Test
    fun at1SdrPanelIsNotHdrCapable() {
        val types = realHdrTypes()
        skipUnless("AT1", types.isEmpty(), "the display reports HDR types ${types.toList()}; AT1 needs an SDR panel")
        withShell { activity ->
            val caps = probed()
            assertFalse("hdr_capable: $caps", caps.hdrCapable)
            assertFalse("supports_pq: $caps", caps.supportsPq)
            assertFalse("supports_hlg: $caps", caps.supportsHlg)
            assertEquals("reason: $caps", "display has no HDR mode", caps.reason)
            assertEquals("source: $caps", expectedSource(), caps.source)
            val app = appHdrCapable(activity, false)
            result("AT1", "PASS hdr_capable=0 pq=0 hlg=0 reason='${caps.reason}' source=${caps.source} $app")
        }
    }

    // AT2: an HDR10 panel supports PQ with a peak above SDR white, and the app's HDR output toggle is enabled.
    @Test
    fun at2HdrPanelSupportsPqAbove203Nits() {
        val types = realHdrTypes()
        val pq = types.any { it == DisplayCaps.HDR_TYPE_HDR10 || it == DisplayCaps.HDR_TYPE_HDR10_PLUS }
        skipUnless("AT2", pq, "the display reports no HDR10 or HDR10+ (types ${types.toList()})")
        withShell { activity ->
            val caps = probed()
            assertTrue("supports_pq: $caps", caps.supportsPq)
            assertTrue("max_nits > 203: $caps", caps.maxNits > 203f)
            assertTrue("hdr_capable: $caps", caps.hdrCapable)
            val app = appHdrCapable(activity, true)
            result("AT2", "PASS supports_pq=1 max_nits=${caps.maxNits} detail='${caps.detail}' $app")
        }
    }

    // Any device: forced HDR10 types reach the probe (and through the re-probe hook the app); releasing them restores
    // what the display reports. On the SDR emulator this is the push-after-probe order: SDR first, then HDR.
    @Test
    fun forcedHdrTypesReachTheProbeAndTheApp() {
        withShell { activity ->
            val real = probed()
            onMain { OvtNativeTest.forceHdrTypes(intArrayOf(DisplayCaps.HDR_TYPE_HDR10)) }
            val forced = probed()
            assertTrue("forced HDR10 is capable: $forced", forced.hdrCapable)
            assertTrue("forced HDR10 is PQ: $forced", forced.supportsPq)
            assertTrue("detail says forced: $forced", forced.detail.contains("(forced for test)"))
            val app = appHdrCapable(activity, true)
            onMain { OvtNativeTest.forceHdrTypes(null) }
            val back = probed()
            assertEquals("released: the real caps again", real.hdrCapable, back.hdrCapable)
            assertEquals("released: the real reason again", real.reason, back.reason)
            result("FORCED", "PASS real hdr_capable=${real.hdrCapable} forced hdr_capable=1 $app")
        }
    }

    private fun probed(): ProbedDisplayCaps {
        val caps = onMain { ProbedDisplayCaps.read() }
        assertNotNull("OvtNativeTest.displayCaps() is null: this build has no libovt-render", caps)
        return caps!!
    }

    /**
     * The app side: DisplayCaps.hdrCapable (which enables View ▸ HDR output) follows within [TIMEOUT_MS], read through
     * the shell's `hdrCapable` property where the shell has one (WI-A.454a adds it); "app=n/a" otherwise.
     */
    private fun appHdrCapable(
        activity: MainActivity,
        expected: Boolean,
    ): String {
        if (onMain { activity.shellValue("hdrCapable") } == null) {
            SystemClock.sleep(POLL_MS * 10) // a read is answered on the Qt thread: ask twice before calling it absent
            if (onMain { activity.shellValue("hdrCapable") } == null) return "app=n/a"
        }
        waitUntil("the app's DisplayCaps.hdrCapable is $expected", detail = { "${probed()}" }) {
            onMain { activity.shellValue("hdrCapable") } == expected
        }
        return "app_hdr_capable=$expected"
    }

    private fun expectedSource(): String =
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.UPSIDE_DOWN_CAKE) {
            "Display.Mode.supportedHdrTypes"
        } else {
            "Display.getHdrCapabilities"
        }

    private fun withShell(block: (MainActivity) -> Unit) {
        ActivityScenario.launch(MainActivity::class.java).use { scenario ->
            var activity: MainActivity? = null
            scenario.onActivity { activity = it }
            waitUntil("the QML root is READY", SHELL_TIMEOUT_MS) { activity!!.isShellReady }
            block(activity!!)
        }
    }

    private fun realHdrTypes(): IntArray =
        onMain {
            val context = instrumentation.targetContext
            val display = context.getSystemService(android.hardware.display.DisplayManager::class.java).getDisplay(0)
            DisplayCaps.query(display).hdrTypes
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
    ) = Log.i(AT_TAG, "OVT_CAPS_AT: $at $line")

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
        const val AT_TAG = "OVT_CAPS_AT"
        const val TIMEOUT_MS = 15_000L
        const val SHELL_TIMEOUT_MS = 60_000L // the first QML load on a cold emulator
        const val POLL_MS = 20L
    }
}
