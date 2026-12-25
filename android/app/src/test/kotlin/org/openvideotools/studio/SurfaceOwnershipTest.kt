// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/** Only the newest HdrSurfaceView drives the process-global native surface (#1464). */
class SurfaceOwnershipTest {
    private val old = Any()
    private val new = Any()

    @Test
    fun aRecreatedActivityKeepsItsSurfaceThroughTheOldViewsLateCallbacks() {
        // The order of the Pixel Fold log on #1464: MainActivity recreated in the same process just after launch.
        val ownership = SurfaceOwnership<Any>()
        assertTrue("old attached", ownership.created(old))
        assertTrue("new attached", ownership.created(new))
        assertFalse("old surfaceChanged must not re-attach the old window", ownership.mayRedraw(old))
        assertFalse("old surfaceRedrawNeeded must not redraw either", ownership.mayRedraw(old))
        assertFalse("old surfaceDestroyed must not detach the new window", ownership.destroyed(old))
        assertTrue("the new view is still attached", ownership.mayRedraw(new))
        assertTrue("and its own surfaceDestroyed detaches", ownership.destroyed(new))
        assertFalse("nothing is attached after that", ownership.mayRedraw(new))
    }

    @Test
    fun oneViewThroughItsOwnSurfaceLifecycle() {
        // Launch, a resize, then MainActivity's HDR-capability re-attach (removeView, then addView of the same view).
        val ownership = SurfaceOwnership<Any>()
        assertTrue(ownership.created(old))
        assertTrue("surfaceChanged redraws", ownership.mayRedraw(old))
        assertTrue("surfaceDestroyed detaches", ownership.destroyed(old))
        assertFalse("a second surfaceDestroyed detaches nothing", ownership.destroyed(old))
        assertTrue(ownership.created(old))
        assertTrue("attached again", ownership.mayRedraw(old))
    }

    @Test
    fun theOldViewDestroyedFirstLeavesTheNewOneAlone() {
        // The other order: the old surface goes before the new one is created.
        val ownership = SurfaceOwnership<Any>()
        assertTrue(ownership.created(old))
        assertTrue(ownership.destroyed(old))
        assertTrue(ownership.created(new))
        assertFalse(ownership.mayRedraw(old))
        assertTrue(ownership.mayRedraw(new))
    }

    @Test
    fun aReplacedViewCannotHideTheOwnersPicture() {
        // WI-A.400: nativeSetVisible follows the owner; before any surface exists the first view may set it.
        val ownership = SurfaceOwnership<Any>()
        assertTrue("no owner yet: visibility may be set", ownership.mayControl(old))
        assertTrue(ownership.created(old))
        assertTrue(ownership.created(new))
        assertFalse("the replaced view going GONE leaves the native flag alone", ownership.mayControl(old))
        assertTrue(ownership.mayControl(new))
    }
}
