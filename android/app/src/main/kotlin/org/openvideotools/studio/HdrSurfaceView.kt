// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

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
import java.util.concurrent.atomic.AtomicBoolean

/**
 * The SurfaceView sibling below QtQuickView that carries HDR video (ADR-014, chapter 13 §13.4.4 item 2; never a
 * TextureView). WI-0.052 hands its Surface to native code, which sets the dataspace and draws the PQ test pattern.
 * WI-A.400 (chapter 10 §10.11, chapter 11 §11.5.5) adds two things:
 *
 *  - Geometry: [onPictureRectChanged] takes the Picture panel's picture area in window pixels from the QML root, and
 *    the view follows it once per frame on the UI thread, clipped to its parent.
 *  - Visibility: [setPictureVisible] applies the popup rule (R-ARCH-3). The view is GONE while a popup is open or the
 *    panel is off screen, and native code is told through `nativeSetVisible`.
 *
 * Both may be called from any thread (Qt calls the root's signal listener on its own thread). The latest values win
 * and are applied in the next frame's animation phase (View.postOnAnimation), before that frame's layout pass. The
 * SurfaceHolder callbacks map one to one onto the WI-A.400 JNI entries (`nativeSurfaceCreated`/`Changed`/`Destroyed`);
 * native code releases the window reference of ANativeWindow_fromSurface in `nativeSurfaceDestroyed`. WI-A.401 replaces
 * the pattern with libplacebo's output, and WI-A.454 brings the Picture panel's NATIVE-mode integration.
 *
 * The view stays GONE until the QML root first reports a picture area. Call [configure] before the view is attached to
 * a window: the buffer format is read when the surface is created.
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

        /**
         * The view whose top-left corner is the origin of the QML window pixels: the QtQuickView, a sibling in the same
         * parent. Null means the parent's own origin.
         */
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

        init {
            // Below the Qt UI (§13.4.4 item 1, §11.5.5 item 2, chapter 4 FR-AND-002; #436, #849), at the SurfaceView
            // default z-order. No setZOrderMediaOverlay call (deprecated in API 36), never setZOrderOnTop, which would
            // cover the UI.
            holder.addCallback(this)
            visibility = GONE
        }

        /**
         * Sets the buffer format for [caps] (RGBA_1010102 on an HDR display, RGBA_8888 otherwise), hands the display
         * figures to native code and asks the compositor for [desiredHeadroom] on API 35+ (§10.4.3;
         * SPEC-ASSUMPTION(#436): the API is 35, not 34).
         */
        fun configure(
            caps: DisplayCaps,
            desiredHeadroom: Float,
        ) {
            holder.setFormat(if (caps.hdrCapable) PixelFormat.RGBA_1010102 else PixelFormat.RGBA_8888)
            caps.pushToNative(session)
            if (caps.hdrCapable && Build.VERSION.SDK_INT >= Build.VERSION_CODES.VANILLA_ICE_CREAM) {
                setDesiredHdrHeadroom(desiredHeadroom)
            }
        }

        /**
         * WI-A.400 geometry callback: the Picture panel's picture area in window pixels (QML `mapToItem(null)` times
         * the device pixel ratio). Any thread; applied in the next frame.
         */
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

        override fun surfaceCreated(holder: SurfaceHolder) {
            ownership.created(this, pictureVisible, pushVisible) // a replaced view may have hidden native output
            attach(holder)
        }

        override fun surfaceChanged(
            holder: SurfaceHolder,
            format: Int,
            width: Int,
            height: Int,
        ) {
            if (ownership.mayRedraw(this)) {
                // Same window: native code keeps its EGL surface and redraws at the new size (§11.5.5 item 4).
                OvtNative.nativeSurfaceChanged(session, width, height)
            } else {
                Log.i(TAG, "OVT: surfaceChanged of a replaced HdrSurfaceView ignored (#1464)")
            }
        }

        override fun surfaceRedrawNeeded(holder: SurfaceHolder) {
            if (ownership.mayRedraw(this)) {
                attach(holder) // the attached surface again: native code only redraws
            } else {
                Log.i(TAG, "OVT: surfaceRedrawNeeded of a replaced HdrSurfaceView ignored (#1464)")
            }
        }

        override fun surfaceDestroyed(holder: SurfaceHolder) {
            if (ownership.destroyed(this)) {
                OvtNative.nativeSurfaceDestroyed(session) // releases the window even when the init failed
            } else {
                Log.i(TAG, "OVT: surfaceDestroyed of a replaced HdrSurfaceView ignored (#1464)")
            }
        }

        private val pushVisible: (Boolean) -> Unit = { OvtNative.nativeSetVisible(session, it) }

        private fun attach(holder: SurfaceHolder) {
            val surface = holder.surface
            if (surface != null && surface.isValid) {
                OvtNative.nativeSurfaceCreated(session, surface) // false: logged natively, nothing drawn
            }
        }

        companion object {
            private const val TAG = "OVT"

            /** Process-wide, like the native surface it guards (#1464). */
            private val ownership = SurfaceOwnership<HdrSurfaceView>()

            /**
             * The picture area [rect] (QML window pixels) moved by the QtQuickView's offset ([originX], [originY]) into
             * parent coordinates and clipped to a parent of [parentWidth] x [parentHeight] (§13.4.4 item 1 "clipped to
             * window"). An area outside the parent comes back empty.
             */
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

/**
 * What the QML root's `pictureSurfaceChanged(string)` signal carries (WI-A.400): the picture area in window pixels and
 * the visibility rule's verdict, as `"x,y,width,height,visible"` with visible 0 or 1. Per #849: one
 * string, because a Qt 6.8 QtQuickView signal listener takes a single argument.
 */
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
