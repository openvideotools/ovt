// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import org.junit.Assert.assertEquals
import org.junit.Test

/** WI-A.404b step 2 (FR-AND-003, §10.4.3, #2000): min(peak / 203, layout cap), the cap without a known peak. */
class DesiredHeadroomTest {
    @Test
    fun aKnownPeakIsDividedBySdrWhiteUnderTheLayoutCap() {
        assertEquals(4.93f, DisplayCaps.desiredHeadroom(pictureFillsWindow = true, hdrShown = true, peakNits = 1000.0f))
        assertEquals(2.0f, DisplayCaps.desiredHeadroom(pictureFillsWindow = false, hdrShown = true, peakNits = 1000.0f))
        assertEquals(8.0f, DisplayCaps.desiredHeadroom(pictureFillsWindow = true, hdrShown = true, peakNits = 4000.0f))
        assertEquals(1.97f, DisplayCaps.desiredHeadroom(pictureFillsWindow = true, hdrShown = true, peakNits = 400.0f))
        assertEquals(1.0f, DisplayCaps.desiredHeadroom(pictureFillsWindow = true, hdrShown = true, peakNits = 203.0f))
    }

    @Test
    fun anUnknownPeakOrNoHdrContentAsksForTheCap() {
        for (fills in listOf(true, false)) {
            val cap = if (fills) 8.0f else 2.0f
            assertEquals(cap, DisplayCaps.desiredHeadroom(fills, hdrShown = true, peakNits = 0.0f))
            assertEquals(cap, DisplayCaps.desiredHeadroom(fills, hdrShown = false, peakNits = 1000.0f))
            assertEquals(cap, DisplayCaps.desiredHeadroom(fills))
            assertEquals(cap, DisplayCaps.desiredHeadroom(fills, hdrShown = true, peakNits = Float.NaN))
        }
    }

    @Test
    fun aPeakUnderSdrWhiteNeverAsksForLessThanOne() {
        // setDesiredHdrHeadroom throws for values between 0 and 1 (SPEC-ASSUMPTION(#2039)).
        assertEquals(1.0f, DisplayCaps.desiredHeadroom(pictureFillsWindow = true, hdrShown = true, peakNits = 100.0f))
        assertEquals(1.0f, DisplayCaps.desiredHeadroom(pictureFillsWindow = false, hdrShown = true, peakNits = 1.0f))
    }

    @Test
    fun typeNamesReadAsFrAnd003Does() {
        assertEquals("[HDR10,HLG]", DisplayCaps.hdrTypeNames(intArrayOf(2, 3)))
        assertEquals("[HDR10,HLG,HDR10+]", DisplayCaps.hdrTypeNames(intArrayOf(2, 3, 4)))
        assertEquals("[]", DisplayCaps.hdrTypeNames(IntArray(0)))
    }
}
