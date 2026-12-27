// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.os.Handler
import android.os.Looper
import android.view.Surface

/**
 * WI-A.454 (§11.5.5): the HDR sibling's window for PictureHost's NATIVE mode. The natives live in libovt_studio
 * (app/src/platform/android_native_host.cpp) and are registered from its main(), which may run after the first
 * surfaceCreated; nothing here calls them before [onNativesRegistered].
 *
 * The Qt side claims the window ([setClaimed], any thread) while it wants NATIVE; [HdrSurfaceView] then takes it from
 * its WI-0.052 pattern producer and hands it over with [nativeAttach], and gives it back with [nativeDetach]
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

    /** From libovt_studio's main(), once the natives below exist (Qt thread): pushes the display state it missed. */
    @JvmStatic
    fun onNativesRegistered() {
        main.post {
            nativesReady = true
            nativeSetDisplay(displayHdr, displayEncoding)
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
        if (nativesReady) nativeSetDisplay(displayHdr, displayEncoding)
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

    /** Sends the last display state from [setDisplay] again (a test that forced another one restores it). */
    fun pushDisplayAgain() {
        if (nativesReady) nativeSetDisplay(displayHdr, displayEncoding)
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
