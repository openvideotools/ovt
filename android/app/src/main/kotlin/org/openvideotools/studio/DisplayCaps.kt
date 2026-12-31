// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.os.Build
import android.view.Display

/**
 * What the display the Activity is on can show (chapter 13 §13.4.4 item 2, chapter 10 §10.4.3). Stub of WI-0.052:
 * the HDR types and luminance figures that decide the output encoding, passed to native code before the surface is
 * attached, and a one-line diagnostic. WI-4.458 moved the native side into libovt-render. The display listener is
 * MainActivity's DisplayWatcher (WI-0.054) and its `hdrSdrRatio` listener; WI-A.404 adds the layout-dependent headroom
 * asked of the compositor, WI-A.404b the content-derived value under that cap ([desiredHeadroom], applied by
 * HdrSurfaceView).
 */
class DisplayCaps private constructor(
    /** `Display.HdrCapabilities.HDR_TYPE_*`; empty on an SDR panel (Pixel Tablet, emulator). */
    val hdrTypes: IntArray,
    val maxNits: Float,
    val minNits: Float,
    val maxFallNits: Float,
    /** `Display.hdrSdrRatio` on API 34+ when available, else 1. */
    val hdrSdrRatio: Float,
) {
    /** True when the §10.4.3 encoding rule picks PQ or HLG. */
    val hdrCapable: Boolean
        get() = hdrTypes.any { it == HDR_TYPE_HDR10 || it == HDR_TYPE_HDR10_PLUS || it == HDR_TYPE_HLG }

    /** Hands the figures to `ovt_jni_set_display_caps`; call before the surface is attached. */
    fun pushToNative(session: Long = 0L) {
        OvtNative.setDisplayCaps(session, hdrTypes, maxNits, minNits, maxFallNits, hdrSdrRatio, Build.VERSION.SDK_INT)
        SiblingWindow.setDisplay(this) // WI-A.454: PictureHost's NATIVE mode on the same display
    }

    override fun toString(): String =
        "DisplayCaps(hdrTypes=${hdrTypes.joinToString(",", "[", "]")}, maxNits=$maxNits, minNits=$minNits, " +
            "maxFallNits=$maxFallNits, hdrSdrRatio=$hdrSdrRatio, hdrCapable=$hdrCapable)"

    companion object {
        // Display.HdrCapabilities constants (API 24), spelt out so that the rule reads like §10.4.3.
        const val HDR_TYPE_DOLBY_VISION = 1
        const val HDR_TYPE_HDR10 = 2
        const val HDR_TYPE_HLG = 3
        const val HDR_TYPE_HDR10_PLUS = 4

        /** §10.4.3: `setDesiredHdrHeadroom` in a mixed SDR/HDR layout (the panel layout, §11.5.2). */
        const val HEADROOM_MIXED = 2.0f

        /** §10.4.3: `setDesiredHdrHeadroom` while the picture fills the window (the player layout, §11.5.8). */
        const val HEADROOM_FULL_WINDOW = 8.0f

        /** FR-AND-003: SDR reference white in cd/m² (the content peak is divided by it). */
        const val SDR_WHITE_NITS = 203.0f

        /** `setDesiredHdrHeadroom` takes 0 or a value of at least 1 (it throws in between). */
        const val HEADROOM_MIN = 1.0f

        /**
         * The layout cap of §10.4.3 (WI-A.404 step 3): [HEADROOM_FULL_WINDOW] while the picture fills the window,
         * [HEADROOM_MIXED] otherwise. Per §10.4.3 (#1998) that is the §11.5.8 player layout with its controls shown or
         * hidden (a switch with the controls every few seconds would pump the brightness); the panel layout is the
         * mixed one.
         */
        fun headroomCap(pictureFillsWindow: Boolean): Float = if (pictureFillsWindow) HEADROOM_FULL_WINDOW else HEADROOM_MIXED

        /**
         * The headroom asked of the compositor on API 35+ (FR-AND-003, §10.4.3, WI-A.404b step 2): while HDR content
         * is shown, `min(peakNits / 203, cap)`; the cap itself when the peak is unknown (0) or no HDR content is shown
         * (#2000). Rounded to 0.01 (1000 cd/m² gives 4.93, as the FR-AND-003 line reads) and at least 1.0, below which
         * the platform call throws (a MaxCLL under 203 cd/m²; coordinator ruling, SPEC-ASSUMPTION(#2039)).
         */
        fun desiredHeadroom(
            pictureFillsWindow: Boolean,
            hdrShown: Boolean = false,
            peakNits: Float = 0.0f,
        ): Float {
            val cap = headroomCap(pictureFillsWindow)
            if (!hdrShown || !(peakNits > 0.0f)) return cap
            val wanted = minOf(peakNits / SDR_WHITE_NITS, cap)
            return maxOf(Math.round(wanted * 100.0f) / 100.0f, HEADROOM_MIN)
        }

        /** The FR-AND-003 names of [types]: `[HDR10,HLG]`. */
        fun hdrTypeNames(types: IntArray): String =
            types.joinToString(",", "[", "]") {
                when (it) {
                    HDR_TYPE_DOLBY_VISION -> "DV"
                    HDR_TYPE_HDR10 -> "HDR10"
                    HDR_TYPE_HLG -> "HLG"
                    HDR_TYPE_HDR10_PLUS -> "HDR10+"
                    else -> it.toString()
                }
            }

        /**
         * Queries [display]. HDR types come from `Display.Mode.getSupportedHdrTypes()` on API 34+ and from the
         * deprecated `Display.getHdrCapabilities()` below; luminance only exists in the latter. A display that does
         * not report `isHdr` gets no types, so that it stays SDR (WI-0.052 acceptance test 2).
         */
        fun query(display: Display): DisplayCaps {
            @Suppress("DEPRECATION")
            val capabilities = display.hdrCapabilities
            val types =
                when {
                    !display.isHdr -> IntArray(0)
                    Build.VERSION.SDK_INT >= Build.VERSION_CODES.UPSIDE_DOWN_CAKE -> display.mode.supportedHdrTypes
                    else ->
                        @Suppress("DEPRECATION")
                        capabilities?.supportedHdrTypes ?: IntArray(0)
                }
            val ratio =
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.UPSIDE_DOWN_CAKE && display.isHdrSdrRatioAvailable) {
                    display.hdrSdrRatio
                } else {
                    1.0f
                }
            return DisplayCaps(
                hdrTypes = types,
                maxNits = capabilities?.desiredMaxLuminance ?: 0.0f,
                minNits = capabilities?.desiredMinLuminance ?: 0.0f,
                maxFallNits = capabilities?.desiredMaxAverageLuminance ?: 0.0f,
                hdrSdrRatio = ratio,
            )
        }
    }
}
