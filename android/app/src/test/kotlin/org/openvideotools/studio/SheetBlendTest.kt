// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Test
import org.openvideotools.studio.SheetBlend.Rgb
import kotlin.math.roundToInt

/**
 * WI-A.464 acceptance test 2's blend check (SheetBlend) on screenshots of the right and of the broken kind: it passes a
 * sheet over a live picture and fails a black, hidden or uniform picture under the sheet, a missing sheet and a
 * coloured or reordered one (Reviewer D's #2055 conditions). The rows are the Pixel Fold's uncovered patches of the overlay proof (video-first-overlay-proof-result.md).
 */
class SheetBlendTest {
    private val uncovered = listOf(11, 152, 187, 249, 255, 255).map { Rgb(it, it, it) }
    private val base = SheetBlend.overBlack()

    /** alpha·fill + (1 − alpha)·P·[gain] per channel: [gain] above 1 for the Fold's clipped and non-linear capture. */
    private fun blended(
        rows: List<Rgb>,
        gain: List<Double> = List(rows.size) { 1.0 },
    ) = rows.mapIndexed { i, p ->
        fun ch(
            f: Int,
            v: Int,
        ) = (SheetBlend.DARK_ALPHA * f + (1 - SheetBlend.DARK_ALPHA) * v * gain[i]).roundToInt()
        Rgb(ch(SheetBlend.DARK_FILL.r, p.r), ch(SheetBlend.DARK_FILL.g, p.g), ch(SheetBlend.DARK_FILL.b, p.b))
    }

    @Test
    fun aSheetOverTheLivePictureBlends() {
        assertNull(SheetBlend.verdict(uncovered, blended(uncovered)))
        // The Fold's proof: 0.5 to 0.63 of P under a 50 % band, the clipped patches brighter than 255 (198 and 223 at 50 %).
        assertNull(SheetBlend.verdict(uncovered, blended(uncovered, listOf(1.0, 1.0, 1.06, 1.25, 1.55, 1.75))))
        // Only the right half under a side sheet (the three brightest patches).
        assertNull(SheetBlend.verdict(uncovered.takeLast(3), blended(uncovered).takeLast(3)))
    }

    @Test
    fun blackOrHiddenPictureUnderTheSheetFails() {
        // The sibling GONE or undrawn with the hole cut: the sheet over black (or the window's black background).
        val black = List(uncovered.size) { base }
        assertNotNull(SheetBlend.verdict(uncovered, black))
        assertNotNull(SheetBlend.verdict(uncovered.takeLast(3), black.takeLast(3)))
        // Reviewer D (#2055): the dark patches alone pass ±12 on black; the span check fails them.
        val dark = listOf(11, 40, 70, 100).map { Rgb(it, it, it) }
        assertNotNull(SheetBlend.verdict(dark, List(dark.size) { base }))
        assertNull(SheetBlend.verdict(dark, blended(dark)))
        // A dark grey hole (the Qt window's background through the hole) is uniform: no order, no lift for the lit ones.
        val uniform = List(uncovered.size) { Rgb(base.r + 3, base.g + 3, base.b + 3) }
        assertNotNull(SheetBlend.verdict(uncovered, uniform))
    }

    @Test
    fun aMissingOrClearSheetFails() {
        assertNotNull(SheetBlend.verdict(uncovered, uncovered))
        // A 50 % sheet (the proof's band) is not the 90 % fill.
        val half = uncovered.map { Rgb(it.r / 2 + 12, it.g / 2 + 14, it.b / 2 + 18) }
        assertNotNull(SheetBlend.verdict(uncovered, half))
    }

    @Test
    fun aColouredOrReorderedPictureFails() {
        val coloured = blended(uncovered).map { Rgb(it.r + 30, it.g, it.b - 20) }
        assertNotNull(SheetBlend.verdict(uncovered, coloured))
        assertNotNull(SheetBlend.verdict(uncovered, blended(uncovered).reversed()))
        // A light-theme sheet (the panel colour at 94 %) is not the dark fill the test sets.
        assertNotNull(SheetBlend.verdict(uncovered, blended(uncovered).map { Rgb(it.r + 180, it.g + 180, it.b + 180) }))
    }

    @Test
    fun theMedianSkipsTheSheetsText() {
        val run = List(9) { Rgb(40, 42, 46) } + List(4) { Rgb(232, 234, 237) }
        assertEquals(Rgb(40, 42, 46), SheetBlend.median(run))
    }
}
