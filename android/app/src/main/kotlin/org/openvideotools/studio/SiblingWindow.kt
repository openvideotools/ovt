// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.os.Handler
import android.os.Looper
import android.view.Surface
import androidx.annotation.VisibleForTesting

/**
 * WI-A.454 (§11.5.5): the HDR sibling's window for PictureHost's NATIVE mode. The natives live in libovt_studio
 * (app/src/platform/android_native_host.cpp) and are registered from its main(), which may run after the first
 * surfaceCreated; nothing here calls them before [onNativesRegistered].
 *
 * The Qt side claims the window ([setClaimed], any thread) while it wants NATIVE; [HdrSurfaceView] then takes it from
 * its native bookkeeping (hdr_surface.cpp) and hands it over with [nativeAttach], and gives it back with [nativeDetach]
 * (surfaceDestroyed, or the claim dropped). All of that happens on the UI thread.
 */
object SiblingWindow {
    private val main by lazy { Handler(Looper.getMainLooper()) }

    /** True once libovt_studio registered the natives. */
    @Volatile
    var nativesReady = false
        private set

    /** The Qt side wants the window (UI thread reads it). */
    @Volatile
    var claimed = false
        private set

    /**
     * How often [claimed] became true (UI thread). SiblingSurfaceTest's M1 counts the claim from this: on the emulator
     * the claim lasts about 50 ms before the render error ends it, too short to be seen by polling.
     */
    @Volatile
    var claimsForTest = 0
        private set

    /** Called on the UI thread when [claimed] changes (HdrSurfaceView). */
    var claimListener: ((Boolean) -> Unit)? = null

    private var displayHdr = false
    private var displayEncoding = ENCODING_PQ

    /** From libovt_studio's NativeSurfaceHost backend (Qt GUI thread). */
    @JvmStatic
    fun setClaimed(claim: Boolean) {
        main.post {
            if (claimed != claim) {
                claimed = claim
                if (claim) claimsForTest++
                claimListener?.invoke(claim)
            }
        }
    }

    /** WI-A.404b: an HDR picture is presented to the window (UI thread reads it). */
    var contentHdr = false
        private set

    /** WI-A.404b: that picture's peak in cd/m² (MaxCLL, else the mastering maximum); 0 = unknown (UI thread). */
    var contentPeakNits = 0.0f
        private set

    /** Called on the UI thread when [contentHdr] or [contentPeakNits] changes (HdrSurfaceView). */
    var contentListener: (() -> Unit)? = null

    /**
     * WI-A.404b step 1 (FR-AND-003): libovt_studio's NativeSurfaceHost while it presents NATIVE (GUI thread), and
     * HeadroomTest, which injects a peak through it on the SDR emulator. `hdr` false: no HDR content is shown.
     */
    @JvmStatic
    fun setContentLight(
        hdr: Boolean,
        peakNits: Float,
    ) {
        val peak = if (hdr && peakNits > 0.0f) peakNits else 0.0f
        main.post {
            if (contentHdr != hdr || contentPeakNits != peak) {
                contentHdr = hdr
                contentPeakNits = peak
                contentListener?.invoke()
            }
        }
    }

    /** From libovt_studio's main(), once the natives below exist (Qt thread): pushes the display state it missed. */
    @JvmStatic
    fun onNativesRegistered() {
        main.post {
            nativesReady = true
            pushDisplayAgain()
        }
    }

    /** The display's §10.4.3 encoding (UI thread, from [DisplayCaps.pushToNative]). */
    fun setDisplay(caps: DisplayCaps) {
        val types = caps.hdrTypes
        displayHdr = caps.hdrCapable
        displayEncoding =
            if (types.contains(DisplayCaps.HDR_TYPE_HDR10) || types.contains(DisplayCaps.HDR_TYPE_HDR10_PLUS)) {
                ENCODING_PQ
            } else {
                ENCODING_HLG
            }
        pushDisplayAgain()
    }

    // MainActivity.forceHdrDisplayForTest (debuggable builds): HDR PQ (true) or SDR (false) instead of the real
    // display; null = the real one. Kept over every later setDisplay, a rotation's included.
    private var forcedHdrForTest: Boolean? = null

    /** Test hook, through MainActivity only (debuggable builds). UI thread. */
    @VisibleForTesting
    internal fun forceDisplayForTest(hdr: Boolean?) {
        forcedHdrForTest = hdr
        pushDisplayAgain()
    }

    @JvmStatic
    external fun nativeAttach(
        surface: Surface,
        width: Int,
        height: Int,
    )

    @JvmStatic
    external fun nativeResize(
        width: Int,
        height: Int,
    )

    @JvmStatic
    external fun nativeDetach()

    /** PictureHost's renderer holds the window (NATIVE, presenting to the sibling); diagnostics and tests. */
    @JvmStatic
    external fun nativeRendererHoldsWindow(): Boolean

    /** The renderer's last NATIVE render into the window presented without an error (the hole is cut only then). */
    @JvmStatic
    external fun nativeRendererPresented(): Boolean

    /** The renderer holds no withdrawn window: none, or only the one published now (HdrSurfaceTest C2). */
    @JvmStatic
    external fun nativeRendererHoldsOnlyPublished(): Boolean

    /** Sends the last display state from [setDisplay] again, or the one a test forced. */
    fun pushDisplayAgain() {
        if (!nativesReady) return
        val forced = forcedHdrForTest
        if (forced == null) nativeSetDisplay(displayHdr, displayEncoding) else nativeSetDisplay(forced, ENCODING_PQ)
    }

    @JvmStatic
    external fun nativeSetDisplay(
        hdr: Boolean,
        encoding: Int,
    )

    /** NativeTargetDesc::encoding on Android: 1 Pq10, 2 Hlg10. */
    const val ENCODING_PQ = 1
    const val ENCODING_HLG = 2
}
