// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

/**
 * Which view owns the process-global native HDR surface (#1464). Native code holds one picture surface per process
 * (session 0 until WI-0.051), so when Android recreates MainActivity in the same process, the old activity's
 * HdrSurfaceView and the new one both deliver surface callbacks for a moment. Only the view whose surface was created
 * last owns the native surface: a late `surfaceChanged`, `surfaceRedrawNeeded` or `surfaceDestroyed` of any other
 * view must neither re-attach its window over the owner's nor detach the owner's.
 *
 * UI thread only, like the SurfaceHolder callbacks that call it.
 */
internal class SurfaceOwnership<T : Any> {
    private var owner: T? = null

    /** `surfaceCreated`: the newest surface takes over the native surface. Always true: attach it. */
    fun created(view: T): Boolean {
        owner = view
        return true
    }

    /** `surfaceChanged` and `surfaceRedrawNeeded`: true when [view] owns the native surface and may redraw it. */
    fun mayRedraw(view: T): Boolean = owner === view

    /**
     * WI-A.400 visibility: true when no view owns the native surface yet or [view] owns it, so a replaced view going
     * GONE cannot hide the owner's picture.
     */
    fun mayControl(view: T): Boolean = owner == null || owner === view

    /**
     * `surfaceCreated` (WI-A.400): [view] takes over as in [created] and pushes its [visible], because a replaced view
     * may have turned the native flag off before its own surface went.
     */
    fun created(
        view: T,
        visible: Boolean,
        push: (Boolean) -> Unit,
    ): Boolean {
        created(view)
        push(visible)
        return true
    }

    /** A visibility change of [view] (WI-A.400): pushed to native code only when [mayControl]. */
    fun visibilityChanged(
        view: T,
        visible: Boolean,
        push: (Boolean) -> Unit,
    ) {
        if (mayControl(view)) push(visible)
    }

    /** `surfaceDestroyed`: true when [view] owned the native surface, which the caller then detaches. */
    fun destroyed(view: T): Boolean {
        if (owner !== view) {
            return false
        }
        owner = null
        return true
    }
}
