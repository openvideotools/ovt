// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.qtproject.qt.android

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * The #1386 surface watch, in the callback orders the devices show. QtTextureView sets its own SurfaceTexture, so
 * TextureView never calls onSurfaceTextureAvailable: Qt gets its surface from the first onSurfaceTextureSizeChanged.
 * The first version started its clock only in onSurfaceTextureAvailable, so on the Pixel Fold it never checked for a
 * stall and logged the uptime as the first-frame delay (#1412, Fold run of 90c46f7). The frame times come from Qt's
 * first frameSwapped (OvtQtSurface.qtFrameSwapped), not from onSurfaceTextureUpdated, which a resize also fires.
 */
class OvtSurfaceWatchTest {
    @Test
    fun theFirstSizeChangeIsTheDelivery() {
        // The Fold's order: no onSurfaceTextureAvailable at all, a size change at the first layout, a frame 9 ms later.
        val watch = OvtSurfaceWatch(true, false)
        assertEquals("the stall check is scheduled", OvtSurfaceWatch.Delivery.FORWARD_FIRST, watch.delivered(1_000))
        assertEquals("a later size change is only passed on", OvtSurfaceWatch.Delivery.FORWARD, watch.delivered(1_005))
        assertTrue(watch.framed(1_009))
        assertFalse("one first frame", watch.framed(1_025))
        assertEquals("delay from the delivery, not the uptime", 9, watch.firstFrameDelay())
        assertFalse("a start that drew is left alone", watch.shouldHandOver(3_000, true, true))
        assertEquals(-1, watch.frameDelayAfterHandOver())
    }

    @Test
    fun aStallIsHandedOverOnceAndTheFrameTimedFromThere() {
        val watch = OvtSurfaceWatch(true, false)
        watch.delivered(1_000) // Qt dropped this one (the race)
        assertTrue(watch.stalled(true, true))
        assertTrue("no frame after the delay: hand over", watch.shouldHandOver(3_000, true, true))
        assertFalse("only once", watch.shouldHandOver(5_000, true, true))
        assertTrue(watch.framed(3_012))
        assertEquals(2_012, watch.firstFrameDelay())
        assertEquals(12, watch.frameDelayAfterHandOver())
    }

    @Test
    fun noHandOverWhileQtIsNotActiveOrTheSurfaceIsGone() {
        val watch = OvtSurfaceWatch(true, false)
        watch.delivered(0)
        assertFalse("Qt suspended: its parked actions are another problem", watch.shouldHandOver(2_000, false, true))
        assertFalse("surface gone or view detached", watch.shouldHandOver(2_000, true, false))
        assertTrue(watch.shouldHandOver(2_000, true, true))
    }

    @Test
    fun theTestSwitchesWithholdTheFirstDeliveryAndCanTurnTheRecoveryOff() {
        val off = OvtSurfaceWatch(false, true)
        assertEquals(OvtSurfaceWatch.Delivery.WITHHOLD_FIRST, off.delivered(0))
        assertEquals("only the first", OvtSurfaceWatch.Delivery.FORWARD, off.delivered(4))
        assertTrue("the hang is seen", off.stalled(true, true))
        assertFalse("but not handed over", off.shouldHandOver(2_000, true, true))

        val on = OvtSurfaceWatch(true, true)
        assertEquals(OvtSurfaceWatch.Delivery.WITHHOLD_FIRST, on.delivered(0))
        assertTrue(on.shouldHandOver(2_000, true, true))
    }

    @Test
    fun eachWindowHasItsOwnWatch() {
        // A second Activity in the same process (#1464, #1561): the old window's frame says nothing about the new one.
        val old = OvtSurfaceWatch(true, false)
        val new = OvtSurfaceWatch(true, false)
        old.delivered(0)
        new.delivered(500)
        old.swapped(600)
        assertTrue(old.hasSwapped())
        assertFalse(new.hasSwapped())
        assertTrue("the new window is still checked", new.shouldHandOver(2_500, true, true))
    }

    @Test
    fun aLaunchBehindTheLockScreenIsCheckedAgainOnceQtIsActive() {
        // Fold run of 09ce28c, extra start: the lock screen came back, Qt was suspended at the check.
        val watch = OvtSurfaceWatch(true, false)
        watch.delivered(0)
        assertTrue("re-armed, which the caller logs", watch.waitForActive(false))
        assertFalse("nothing decided while Qt is suspended", watch.shouldHandOver(2_000, false, true))
        assertTrue("unlocked: check again", watch.activated())
        assertTrue("still no frame: hand over", watch.shouldHandOver(9_000, true, true))
        assertFalse("no more waiting after the hand-over", watch.waitForActive(false))
    }

    @Test
    fun aLaunchThatDrawsAfterTheUnlockIsLeftAlone() {
        val watch = OvtSurfaceWatch(true, false)
        watch.delivered(0)
        assertTrue(watch.waitForActive(false))
        watch.swapped(7_050)
        assertFalse("drew on its own once active", watch.activated())
        assertFalse(watch.shouldHandOver(9_000, true, true))
    }

    @Test
    fun repeatedPausesLeaveOneCheck() {
        val watch = OvtSurfaceWatch(true, false)
        watch.delivered(0)
        assertTrue(watch.waitForActive(false))
        assertTrue("the first resume schedules the check", watch.activated())
        assertFalse("another resume before it runs does not schedule a second", watch.activated())
        assertTrue("paused again when it ran: wait again", watch.waitForActive(false))
        assertTrue(watch.activated())
        assertFalse(watch.activated())
        assertTrue(watch.shouldHandOver(20_000, true, true))
        assertFalse("handed over once per window", watch.shouldHandOver(30_000, true, true))
    }

    @Test
    fun aSurfaceDestroyedByThePauseIsReplacedAndTheNewOneChecked() {
        val watch = OvtSurfaceWatch(true, false)
        assertEquals(OvtSurfaceWatch.Delivery.FORWARD_FIRST, watch.delivered(0))
        assertTrue(watch.waitForActive(false))
        watch.surfaceDestroyed()
        assertTrue(watch.activated())
        assertFalse("the old surface is gone: no hand-over", watch.shouldHandOver(5_000, true, false))
        assertFalse("no waiting for Qt on a gone surface", watch.waitForActive(false))
        assertEquals("the new surface schedules its own check", OvtSurfaceWatch.Delivery.FORWARD_FIRST, watch.delivered(6_000))
        assertEquals(OvtSurfaceWatch.Delivery.FORWARD, watch.delivered(6_010))
        assertTrue("no frame on the new surface: hand it over", watch.shouldHandOver(8_000, true, true))
        watch.surfaceDestroyed()
        assertEquals("after the hand-over a new surface is only passed on", OvtSurfaceWatch.Delivery.FORWARD, watch.delivered(9_000))
        assertFalse("at most once per window", watch.shouldHandOver(11_000, true, true))
    }

    @Test
    fun aDestroyedSurfaceAfterTheFirstFrameChangesNothing() {
        val watch = OvtSurfaceWatch(true, false)
        watch.delivered(0)
        watch.swapped(80)
        watch.surfaceDestroyed()
        assertEquals(OvtSurfaceWatch.Delivery.FORWARD, watch.delivered(5_000))
    }

    @Test
    fun nothingBeforeTheFirstDelivery() {
        val watch = OvtSurfaceWatch(true, false)
        assertFalse(watch.stalled(true, true))
        assertFalse(watch.shouldHandOver(10_000, true, true))
        assertFalse(watch.waitForActive(false))
        assertFalse(watch.activated())
        watch.surfaceDestroyed()
        assertEquals(OvtSurfaceWatch.Delivery.FORWARD_FIRST, watch.delivered(0))
        assertEquals(-1, watch.firstFrameDelay())
    }
}
