// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import kotlin.math.roundToInt

/**
 * WI-A.464 acceptance test 2 (SiblingSurfaceTest): does a player sheet blend over the live NATIVE picture under it?
 * Debug builds only (this source set), so that the JVM tests (SheetBlendTest) can feed it broken screenshots too.
 *
 * The wording is WI-A.464's acceptance test 2 (§11.10, from spec-question #2055); the clipped-patch rule below is
 * Reviewer D's addendum on #2055, SPEC-ASSUMPTION(#2081) until a spec pass folds it in. A sheet is a plain Qt Item
 * filled with [fill] at [alpha] (§11.5.8 item 4: `#181D24` at 90 % in the dark theme the test sets); the hardware
 * composer blends the Qt window over the sibling, so in a screenshot a patch under the sheet reads alpha·fill + (1 −
 * alpha)·P, P being the same patch without the sheet. The check:
 *
 * - each channel of each covered patch within [TOLERANCE] of that blend. A patch at or above [CLIP] without the sheet
 *   may be clipped in the capture (the Fold's 4000 and 10000 cd/m² patches read 255 without a band and 198 and 223
 *   under the overlay proof's 50 % band), so its true P is higher: only the lower bound applies to it;
 * - span: per channel, the brightest covered patch minus the darkest is at least half of (1 − alpha) times the same
 *   difference without the sheet. A black, hidden or flat picture under the sheet has a span near 0;
 * - order: where the uncovered patches increase, the covered ones do not decrease by more than [ORDER_SLACK].
 */
internal object SheetBlend {
    data class Rgb(
        val r: Int,
        val g: Int,
        val b: Int,
    ) {
        val luma: Int get() = (r + g + b) / 3
        val spread: Int get() = maxOf(r, g, b) - minOf(r, g, b)

        override fun toString() = "($r,$g,$b)"
    }

    /** The dark theme's sheet fill (§11.5.8 item 4); the test sets the dark theme. */
    val DARK_FILL = Rgb(0x18, 0x1D, 0x24)
    const val DARK_ALPHA = 0.9

    const val TOLERANCE = 12 // per channel (#2055)
    const val CLIP = 250 // at or above it, a patch may be clipped in the capture: no upper bound
    const val ORDER_SLACK = 2
    const val ROUNDING = 1

    /** A rectangle in screen pixels (or dp). */
    data class Box(
        val x: Double,
        val y: Double,
        val w: Double,
        val h: Double,
    ) {
        val right: Double get() = x + w
        val bottom: Double get() = y + h

        fun contains(
            px: Double,
            py: Double,
            pad: Double,
        ) = px >= x - pad && px <= right + pad && py >= y - pad && py <= bottom + pad
    }

    /** A patch's centre column [x] (patch [index], 0 the darkest) and the rows where only the sheet's fill covers it. */
    data class PatchRead(
        val index: Int,
        val x: Int,
        val rows: List<Int>,
    )

    /**
     * The rows to read each of the six patches of the fitted [picture] on, under [sheet]: inside the sheet by [edgeX] and
     * [edgeY], inside the picture by 2 % of its height (its edge rows are filtered), every [step] px, and outside every
     * [occupied] box grown by [pad]. A patch whose centre column is not inside the sheet is left out.
     */
    fun patchReads(
        sheet: Box,
        picture: Box,
        occupied: List<Box>,
        edgeX: Double,
        edgeY: Double,
        pad: Double,
        step: Double,
    ): List<PatchRead> {
        val from = maxOf(sheet.y + edgeY, picture.y + picture.h * 0.02)
        val to = minOf(sheet.bottom - edgeY, picture.bottom - picture.h * 0.02)
        return (0 until 6).mapNotNull { i ->
            val x = (picture.x + picture.w * (2 * i + 1) / 12).toInt()
            if (x < sheet.x + edgeX || x > sheet.right - edgeX) return@mapNotNull null
            val rows =
                generateSequence(from) { it + step }
                    .takeWhile { it <= to }
                    .filter { y -> occupied.none { it.contains(x.toDouble(), y, pad) } }
                    .map { it.toInt() }
                    .toList()
            PatchRead(i, x, rows)
        }
    }

    /** The per-channel median of [samples]: the sheet's text and edges are a minority of a run of samples. */
    fun median(samples: List<Rgb>): Rgb {
        require(samples.isNotEmpty()) { "no samples" }

        fun mid(values: List<Int>) = values.sorted()[values.size / 2]
        return Rgb(mid(samples.map { it.r }), mid(samples.map { it.g }), mid(samples.map { it.b }))
    }

    /** [fill] at [alpha] over black, as the capture would show it. */
    fun overBlack(
        fill: Rgb = DARK_FILL,
        alpha: Double = DARK_ALPHA,
    ) = Rgb((alpha * fill.r).roundToInt(), (alpha * fill.g).roundToInt(), (alpha * fill.b).roundToInt())

    /** The blend the capture should show over [p]. */
    fun blend(
        p: Rgb,
        fill: Rgb = DARK_FILL,
        alpha: Double = DARK_ALPHA,
    ) = Rgb(
        (alpha * fill.r + (1 - alpha) * p.r).roundToInt(),
        (alpha * fill.g + (1 - alpha) * p.g).roundToInt(),
        (alpha * fill.b + (1 - alpha) * p.b).roundToInt(),
    )

    /**
     * Null when [covered] (the patches under the sheet) is the sheet's blend over [uncovered] (the same patches without
     * the sheet, same order, darkest first), else why not.
     */
    fun verdict(
        uncovered: List<Rgb>,
        covered: List<Rgb>,
        fill: Rgb = DARK_FILL,
        alpha: Double = DARK_ALPHA,
    ): String? {
        require(uncovered.size == covered.size && covered.isNotEmpty()) { "${uncovered.size} uncovered, ${covered.size} covered" }
        val through = 1.0 - alpha

        fun expected(
            f: Int,
            p: Int,
        ) = alpha * f + through * p
        for ((i, p) in uncovered.withIndex()) {
            val c = covered[i]
            val channels = listOf(Triple("R", fill.r to p.r, c.r), Triple("G", fill.g to p.g, c.g), Triple("B", fill.b to p.b, c.b))
            for ((name, fp, v) in channels) {
                val e = expected(fp.first, fp.second)
                val clipped = fp.second >= CLIP
                if (v < e - TOLERANCE || (!clipped && v > e + TOLERANCE)) {
                    return "patch ${i + 1} $name is $v under the sheet, not ${e.roundToInt()} ± $TOLERANCE " +
                        "($p without it${if (clipped) ", clipped: lower bound only" else ""}; covered $covered)"
                }
            }
        }

        fun span(values: List<Int>) = values.max() - values.min()
        val spans =
            listOf(
                Triple("R", span(covered.map { it.r }), span(uncovered.map { it.r })),
                Triple("G", span(covered.map { it.g }), span(uncovered.map { it.g })),
                Triple("B", span(covered.map { it.b }), span(uncovered.map { it.b })),
            )
        for ((name, under, without) in spans) {
            if (under + ROUNDING < 0.5 * through * without) { // captures are whole code values
                return "the covered patches span $under in $name, under half of ${"%.1f".format(through * without)}: " +
                    "no live picture under the sheet (without $uncovered, under $covered)"
            }
        }
        for (i in 1 until covered.size) {
            if (uncovered[i].luma > uncovered[i - 1].luma && covered[i].luma + ORDER_SLACK < covered[i - 1].luma) {
                return "patch ${i + 1} is darker than patch $i under the sheet: covered $covered, without $uncovered"
            }
        }
        return null
    }
}
