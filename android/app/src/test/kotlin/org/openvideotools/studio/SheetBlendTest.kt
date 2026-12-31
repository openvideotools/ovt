// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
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

    /**
     * The Mini's run 2, folded Fold, Layers sheet (wi-A.464-run2-folded-layers.png, 1080 x 2092 px, 2.628 px/dp): the
     * sheet's top at 403 dp, the picture at y 742..1350 px, the header labels and the first chip row over the picture.
     * The free-fill rows give the patches' blend; the old band, which ran through the chips, read +30.
     */
    @Test
    fun layersReadsOnlyTheFreeFillOverThePicture() {
        val k = 1080.0 / 411.0
        val sheet = SheetBlend.Box(0.0, 403.0 * k, 1080.0, 394.0 * k)
        val picture = SheetBlend.Box(0.0, 742.5, 1080.0, 607.5)
        val occupied =
            listOf(
                SheetBlend.Box(31.0, 1090.0, 290.0, 45.0), // "Drawn on the picture"
                SheetBlend.Box(31.0, 1155.0, 360.0, 47.0), // "Coding flow / partitions" (its painted line)
                SheetBlend.Box(33.0, 1225.0, 207.0, 122.0), // Off
                SheetBlend.Box(258.0, 1225.0, 210.0, 122.0), // Partitions
                SheetBlend.Box(486.0, 1225.0, 209.0, 122.0), // Prediction
                SheetBlend.Box(712.0, 1225.0, 210.0, 122.0), // Motion
            )
        val reads = SheetBlend.patchReads(sheet, picture, occupied, 16 * k, 4 * k, 3 * k, 2.0)
        assertEquals(listOf(0, 1, 2, 3, 4, 5), reads.map { it.index })
        assertTrue("every patch has free rows: ${reads.map { it.rows.size }}", reads.all { it.rows.size >= 5 })
        // No free row lies on a chip or a label.
        for (r in reads) {
            for (y in r.rows) assertTrue(occupied.none { it.contains(r.x.toDouble(), y.toDouble(), 0.0) })
        }
        // The screenshot's medians on those rows, against the reference without the sheet.
        val without = listOf(11, 148, 184, 236, 255, 255).map { Rgb(it, it, it) }
        val free = listOf(Rgb(24, 26, 33), Rgb(38, 40, 46), Rgb(42, 44, 51), Rgb(53, 55, 62), Rgb(64, 67, 73), Rgb(74, 76, 82))
        assertNull(SheetBlend.verdict(without, free))
        // Run 2's band through the chips (patch 1 on "Off", patch 2 on the highlighted "Partitions") fails, as it did.
        val onChips = listOf(Rgb(53, 56, 69), Rgb(38, 59, 73), Rgb(42, 45, 52), Rgb(53, 56, 63), Rgb(63, 67, 74), Rgb(73, 76, 83))
        assertNotNull(SheetBlend.verdict(without, onChips))
    }

    @Test
    fun aPatchOutsideTheSheetOrUnderItsItemsIsNotRead() {
        val sheet = SheetBlend.Box(500.0, 100.0, 300.0, 600.0)
        val picture = SheetBlend.Box(0.0, 200.0, 1000.0, 562.5)
        val reads = SheetBlend.patchReads(sheet, picture, listOf(SheetBlend.Box(500.0, 0.0, 300.0, 2000.0)), 16.0, 4.0, 3.0, 2.0)
        assertEquals("only the columns inside the sheet", listOf(3, 4), reads.map { it.index })
        assertTrue("a control over the whole sheet leaves no free row", reads.all { it.rows.isEmpty() })
    }
}
