// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.app.Activity
import android.content.Context
import android.graphics.PixelFormat
import android.graphics.Rect
import android.os.Build
import android.util.AttributeSet
import android.util.Log
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.widget.FrameLayout
import java.util.Locale
import java.util.concurrent.atomic.AtomicBoolean

/**
 * The SurfaceView sibling below QtQuickView that carries HDR video (ADR-014, chapter 13 §13.4.4 item 2; never a
 * TextureView). WI-0.052 hands its Surface to native code (hdr_surface.cpp), which keeps the books of the window.
 * WI-A.400 (§10.11, §11.5.5): it follows the Picture panel's picture area ([onPictureRectChanged], clipped to the
 * parent) and the popup rule ([setPictureVisible], R-ARCH-3: GONE under a popup, told to native code). Both take any
 * thread; the latest values apply in the next frame's animation phase. The SurfaceHolder callbacks map onto the
 * `nativeSurface*` JNI entries. GONE until the first report; call [configure] before attaching (format read at create).
 * WI-A.454: the window's only producer is PictureHost. While it claims the window for NATIVE mode
 * ([SiblingWindow.claimed]), the window goes to libovt_studio ([SiblingWindow.nativeAttach]), and hdr_surface.cpp lets
 * go of its reference first, so that one holder at a time has it. Otherwise nothing draws into the window (part b2,
 * #1763): Qt's EMBEDDED picture is opaque over it.
 */
class HdrSurfaceView
    @JvmOverloads
    constructor(
        context: Context,
        attrs: AttributeSet? = null,
    ) : SurfaceView(context, attrs),
        SurfaceHolder.Callback2 {
        /** Native session the surface belongs to; 0 until sessions reach the surface (one picture surface per process). */
        var session: Long = 0L

        /** The sibling (the QtQuickView) whose corner is the QML pixels' origin; null: the parent's. */
        var qtOrigin: View? = null

        // Written on any thread, read on the UI thread by apply().
        @Volatile
        private var requested = Rect()

        @Volatile
        private var wantVisible = false
        private val applyPosted = AtomicBoolean(false)

        /** The picture area last applied, in parent coordinates and clipped to the parent (UI thread). */
        val appliedRect = Rect()

        /** True once the view is shown over a non-empty picture area (UI thread). */
        var pictureVisible = false
            private set

        /** WI-A.454: the window is with PictureHost, not with hdr_surface.cpp's bookkeeping (UI thread). */
        var hostHoldsWindow = false
            private set

        private val onClaim: (Boolean) -> Unit = { claim -> claimChanged(claim) }
        private val onContent: () -> Unit = { applyDesiredHeadroom() }

        // WI-A.404b step 3: the figures of the `hdr:` line (UI thread).
        private var hdrTypes = IntArray(0)
        private var hdrSdrRatio = 1.0f

        /** WI-A.404b test hook: the last `hdr:` line logged (FR-AND-003), "" before the first (UI thread). */
        var hdrLine = ""
            private set

        init {
            // Below the Qt UI at the default z-order (§13.4.4, FR-AND-002; #436, #849): no setZOrderOnTop.
            holder.addCallback(this)
            visibility = GONE
        }

        /** WI-A.404: true while the picture fills the window (§10.4.3 full-screen picture mode; UI thread). */
        var pictureFillsWindow = false
            private set

        /** WI-A.404 test hook: the last value given to `setDesiredHdrHeadroom` (API 35+), 0 before the first (UI thread). */
        var desiredHeadroomApplied = 0.0f
            private set

        /**
         * Sets the buffer format for [caps] (RGBA_1010102 on an HDR display, RGBA_8888 otherwise), hands the display
         * figures to native code and asks the compositor for the headroom of the layout ([setPictureFillsWindow]) on
         * API 35+ (§10.4.3; SPEC-ASSUMPTION(#436): the API is 35, not 34).
         */
        fun configure(caps: DisplayCaps) {
            holder.setFormat(if (caps.hdrCapable) PixelFormat.RGBA_1010102 else PixelFormat.RGBA_8888)
            caps.pushToNative(session)
            hdrTypes = caps.hdrTypes
            hdrSdrRatio = caps.hdrSdrRatio
            applyDesiredHeadroom()
            logHdrLine()
        }

        /** WI-A.404b: the display's live `hdrSdrRatio` (API 34+ listener), logged next to the request (UI thread). */
        fun onHdrSdrRatio(ratio: Float) {
            if (ratio == hdrSdrRatio) return
            hdrSdrRatio = ratio
            logHdrLine()
        }

        /**
         * WI-A.404 step 3: the picture fills the window (the player layout) or shares it with SDR panels; the
         * compositor is asked for [DisplayCaps.desiredHeadroom] of it (8.0 or 2.0) on API 35+. UI thread.
         */
        fun setPictureFillsWindow(fills: Boolean) {
            if (fills == pictureFillsWindow) return
            pictureFillsWindow = fills
            applyDesiredHeadroom()
        }

        /**
         * Asked on every API 35+ display, an SDR one too: the request only matters while HDR content is shown, so it
         * is harmless there, and the call then does not wait for an HDR mode to come on.
         * The Activity's window (COLOR_MODE_HDR) is asked for the same value: without a request of its own it asked
         * for 5 on the Pixel Fold, and the display follows the largest request of its layers, so in the panel layout
         * it stayed at 5 although the sibling asked for 2 (Fold run of WI-A.404, 12-30).
         */
        private fun applyDesiredHeadroom() {
            if (Build.VERSION.SDK_INT < Build.VERSION_CODES.VANILLA_ICE_CREAM) return
            // WI-A.404b: min(content peak / 203, layout cap) while an HDR picture is presented, else the cap.
            val headroom =
                DisplayCaps.desiredHeadroom(pictureFillsWindow, SiblingWindow.contentHdr, SiblingWindow.contentPeakNits)
            if (headroom == desiredHeadroomApplied) return
            setDesiredHdrHeadroom(headroom)
            // SPEC-ASSUMPTION(#2022): the window asks too; §10.4.3 names only the SurfaceView.
            (context as? Activity)?.window?.setDesiredHdrHeadroom(headroom)
            desiredHeadroomApplied = headroom
            Log.i(
                TAG,
                "OVT: desired HDR headroom $headroom (picture fills window: $pictureFillsWindow, " +
                    "content hdr=${SiblingWindow.contentHdr} peak=${SiblingWindow.contentPeakNits})",
            )
            logHdrLine()
        }

        /**
         * FR-AND-003's line, `hdr: types=[HDR10,HLG] ratio=<r> desiredHeadroom=<v>` on the tag OVT (WI-A.404b step 3),
         * at every change of the request or of the display's ratio, so that the ratio the display reports sits next
         * to the request (and to dumpsys SurfaceFlinger in a device record). desiredHeadroom is 0.00 below API 35.
         */
        private fun logHdrLine() {
            val line =
                String.format(
                    Locale.ROOT,
                    "hdr: types=%s ratio=%.2f desiredHeadroom=%.2f",
                    DisplayCaps.hdrTypeNames(hdrTypes),
                    hdrSdrRatio,
                    desiredHeadroomApplied,
                )
            if (line == hdrLine) return
            hdrLine = line
            Log.i(TAG, line)
        }

        /** WI-A.400: the picture area in window pixels (`mapToItem(null)` × DPR); any thread, next frame. */
        fun onPictureRectChanged(
            x: Int,
            y: Int,
            width: Int,
            height: Int,
        ) {
            requested = Rect(x, y, x + maxOf(width, 0), y + maxOf(height, 0))
            scheduleApply()
        }

        /** WI-A.400 visibility rule: false while a popup covers the picture or the panel is not on screen. Any thread. */
        fun setPictureVisible(visible: Boolean) {
            wantVisible = visible
            scheduleApply()
        }

        /** Re-applies the last geometry, e.g. after the parent's size changed (any thread). */
        fun relayout() = scheduleApply()

        /** Applies a [PictureGeometry] from the QML root: geometry and visibility (any thread). */
        fun onPictureGeometry(geometry: PictureGeometry) {
            onPictureRectChanged(geometry.x, geometry.y, geometry.width, geometry.height)
            setPictureVisible(geometry.visible)
        }

        private fun scheduleApply() {
            if (applyPosted.compareAndSet(false, true)) {
                postOnAnimation {
                    applyPosted.set(false)
                    apply()
                }
            }
        }

        /** Applies the latest geometry and visibility (UI thread). */
        private fun apply() {
            val parentView = parent as? View ?: return
            val origin = qtOrigin
            val clipped =
                clipToParent(
                    requested,
                    origin?.left ?: 0,
                    origin?.top ?: 0,
                    parentView.width,
                    parentView.height,
                )
            if (clipped != appliedRect) {
                appliedRect.set(clipped)
                val params =
                    (layoutParams as? FrameLayout.LayoutParams)
                        ?: FrameLayout.LayoutParams(clipped.width(), clipped.height())
                params.width = clipped.width()
                params.height = clipped.height()
                params.leftMargin = clipped.left
                params.topMargin = clipped.top
                layoutParams = params
            }
            val show = wantVisible && !clipped.isEmpty
            if (show != pictureVisible) {
                pictureVisible = show
                ownership.visibilityChanged(this, show, pushVisible) // before GONE: nothing drawn into a dying surface
                visibility = if (show) VISIBLE else GONE
            }
        }

        override fun onAttachedToWindow() {
            super.onAttachedToWindow()
            SiblingWindow.claimListener = onClaim // the newest view of the process takes the claims (#1464)
            SiblingWindow.contentListener = onContent // and the content light (WI-A.404b)
            applyDesiredHeadroom() // the content may have changed while no view listened
        }

        override fun onDetachedFromWindow() {
            if (SiblingWindow.claimListener === onClaim) SiblingWindow.claimListener = null
            if (SiblingWindow.contentListener === onContent) SiblingWindow.contentListener = null
            super.onDetachedFromWindow()
        }

        override fun surfaceCreated(holder: SurfaceHolder) {
            ownership.created(this, pictureVisible, pushVisible) // a replaced view may have hidden native output
            if (SiblingWindow.claimed && SiblingWindow.nativesReady) {
                giveToHost(holder)
            } else {
                attach(holder)
            }
        }

        /** WI-A.454: PictureHost claimed the window or let it go (UI thread). */
        private fun claimChanged(claim: Boolean) {
            if (!ownership.mayRedraw(this)) return // a replaced view's surface is not ours to hand over (#1464)
            if (claim && !hostHoldsWindow && SiblingWindow.nativesReady) {
                val surface = holder.surface
                if (surface != null && surface.isValid) {
                    OvtNative.nativeSurfaceDestroyed(session) // its reference goes first: one holder at a time
                    giveToHost(holder)
                }
            } else if (!claim && hostHoldsWindow) {
                // EMBEDDED again: the Qt picture is opaque over the sibling, and nothing draws here; the window goes
                // back to hdr_surface.cpp at the next surfaceCreated (a popup or a hidden panel makes the view GONE,
                // which destroys the surface).
                hostHoldsWindow = false
                SiblingWindow.nativeDetach()
                Log.i(TAG, "OVT: sibling window back from PictureHost")
            }
        }

        private fun giveToHost(holder: SurfaceHolder) {
            val surface = holder.surface ?: return
            if (!surface.isValid) return
            val frame = holder.surfaceFrame
            hostHoldsWindow = true
            SiblingWindow.nativeAttach(surface, frame.width(), frame.height())
            Log.i(TAG, "OVT: sibling window to PictureHost ${frame.width()}x${frame.height()}")
        }

        override fun surfaceChanged(
            holder: SurfaceHolder,
            format: Int,
            width: Int,
            height: Int,
        ) {
            if (ownership.mayRedraw(this) && hostHoldsWindow) {
                SiblingWindow.nativeResize(width, height) // PictureHost's renderer follows at its next frame
            } else if (ownership.mayRedraw(this)) {
                // Same window, new size (§11.5.5 item 4): recorded for the WI-A.400 tests.
                OvtNative.nativeSurfaceChanged(session, width, height)
            } else {
                Log.i(TAG, "OVT: surfaceChanged of a replaced HdrSurfaceView ignored (#1464)")
            }
        }

        override fun surfaceRedrawNeeded(holder: SurfaceHolder) {
            if (hostHoldsWindow) {
                return // Qt renders the picture into it; the resize above asked for a frame
            }
            if (ownership.mayRedraw(this)) {
                attach(holder) // the attached surface again: native code only drops the extra reference
            } else {
                Log.i(TAG, "OVT: surfaceRedrawNeeded of a replaced HdrSurfaceView ignored (#1464)")
            }
        }

        override fun surfaceDestroyed(holder: SurfaceHolder) {
            if (ownership.destroyed(this)) {
                if (hostHoldsWindow) {
                    hostHoldsWindow = false
                    SiblingWindow.nativeDetach() // waits only for a frame in flight, at most 250 ms (#1762)
                    // The order HdrSurfaceTest's destroy case reads: the renderer has left the window before it goes.
                    Log.i(
                        TAG,
                        "OVT: sibling surfaceDestroyed: back from PictureHost, renderer=${SiblingWindow.nativeRendererHoldsWindow()}",
                    )
                }
                OvtNative.nativeSurfaceDestroyed(session) // releases the window even when the init failed
            } else {
                Log.i(TAG, "OVT: surfaceDestroyed of a replaced HdrSurfaceView ignored (#1464)")
            }
        }

        private val pushVisible: (Boolean) -> Unit = { OvtNative.nativeSetVisible(session, it) }

        private fun attach(holder: SurfaceHolder) {
            val surface = holder.surface
            if (surface != null && surface.isValid) {
                OvtNative.nativeSurfaceCreated(session, surface) // records the window; nothing is drawn
            }
        }

        companion object {
            private const val TAG = "OVT"

            /** Process-wide, like the native surface it guards (#1464). */
            private val ownership = SurfaceOwnership<HdrSurfaceView>()

            /** [rect] (QML pixels) moved by the Qt view's offset, clipped to the parent (§13.4.4); may be empty. */
            fun clipToParent(
                rect: Rect,
                originX: Int,
                originY: Int,
                parentWidth: Int,
                parentHeight: Int,
            ): Rect {
                val left = (rect.left + originX).coerceIn(0, maxOf(parentWidth, 0))
                val top = (rect.top + originY).coerceIn(0, maxOf(parentHeight, 0))
                val right = (rect.right + originX).coerceIn(left, maxOf(parentWidth, left))
                val bottom = (rect.bottom + originY).coerceIn(top, maxOf(parentHeight, top))
                return Rect(left, top, right, bottom)
            }
        }
    }

/** `pictureSurfaceChanged("x,y,width,height,visible")` (WI-A.400): one string, as Qt 6.8 listeners take one (#849). */
data class PictureGeometry(
    val x: Int,
    val y: Int,
    val width: Int,
    val height: Int,
    val visible: Boolean,
) {
    companion object {
        /** Parses the signal's text; null when it is not five integers. */
        fun parse(text: String?): PictureGeometry? {
            val parts = text?.split(',')?.map { it.trim().toIntOrNull() } ?: return null
            if (parts.size != FIELDS || parts.any { it == null }) return null
            val v = parts.map { it!! }
            return PictureGeometry(v[0], v[1], v[2], v[3], v[4] != 0)
        }

        private const val FIELDS = 5
    }
}
