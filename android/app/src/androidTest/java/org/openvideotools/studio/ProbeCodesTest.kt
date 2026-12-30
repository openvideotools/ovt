// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.util.Log
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith

/**
 * WI-A.407 (chapter 10 §10.5.7, #1089): the probe's code values on the device's GLES driver. GLES cannot read the
 * R8/R16/R16F plane textures back, so libovt-render reads the probe window through a renderable RGBA8 copy. On a GLES
 * context of the hook's own (as WI-A.411's upload record), a 256x128 10-bit picture of distinct codes is shown at
 * zoom 1 and every sample is picked: Pick.code[] must equal the CPU copy, on the device's own plane format and on the
 * forced R16F fallback (the emulator has no EXT_texture_norm16, so both runs are R16F there). Each run logs
 * `OVT_PROBE_AT: A407-PROBE ...` for docs/acceptance/wi/WI-A.407.md.
 *
 * SPEC-ASSUMPTION(#2003): the emulator half of WI-A.407 AT1 is this instrumented test, not a `[needs-android]` case of
 * render/tests/test_pick_gles.cpp (the render Catch2 tests are not built for Android).
 */
@RunWith(AndroidJUnit4::class)
class ProbeCodesTest {
    private val instrumentation = InstrumentationRegistry.getInstrumentation()

    @Before
    fun reset() {
        onMain { OvtNativeTest.resetHdr() }
    }

    @Test
    fun pickedCodesOfA10BitPictureEqualTheCpuCopy() {
        for (forceHalf in listOf(false, true)) {
            val line = onMain { OvtNativeTest.probeCodes(forceHalf) ?: "error=null" }
            Log.i(AT_TAG, "OVT_PROBE_AT: A407-PROBE context=EMBEDDED $line")
            assertTrue("no error: $line", line.endsWith(" error="))
            assertTrue("every sample's Y, U and V equal the CPU copy: $line", line.startsWith("samples=32768 wrong=0 "))
            val bytes =
                Regex("""window_bytes=(\d+)""")
                    .find(line)
                    ?.groupValues
                    ?.get(1)
                    ?.toLong()
            assertTrue("one plane download is at most 8 KB (§10.5.7): $line", bytes != null && bytes in 1..8192)
            val nits =
                Regex("""centre_nits=(-?[\d.]+)""")
                    .find(line)
                    ?.groupValues
                    ?.get(1)
                    ?.toDouble()
            assertTrue("the nits read-out has its codes (-1 = unavailable): $line", nits != null && nits != -1.0)
        }
    }

    private fun <T> onMain(block: () -> T): T {
        var result: Result<T>? = null
        instrumentation.runOnMainSync { result = runCatching(block) }
        return result!!.getOrThrow()
    }

    private companion object {
        const val AT_TAG = "OVT_PROBE_AT"
    }
}
