// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.qtproject.qt.android

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import org.qtproject.qt.android.OvtSurfaceWatch.Delivery
import org.qtproject.qt.android.OvtSurfaceWatch.Outcome

/**
 * The #1386 surface watch, in the callback orders the devices show. QtTextureView sets its own SurfaceTexture, so
 * TextureView never calls onSurfaceTextureAvailable: Qt gets its surface from the first onSurfaceTextureSizeChanged.
 * The first version started its clock only in onSurfaceTextureAvailable, so on the Pixel Fold it never checked for a
 * stall and logged the uptime as the first-frame delay (#1412, Fold run of 90c46f7). The frame times come from Qt's
 * first frameSwapped (OvtQtSurface.qtFrameSwapped), not from onSurfaceTextureUpdated, which a resize also fires.
 * check(now, qtActive, surfaceUsable) is the scheduled stall check; OvtQtSurface logs one line per outcome.
 */
class OvtSurfaceWatchTest {
    @Test
    fun theFirstSizeChangeIsTheDelivery() {
        // The Fold's order: no onSurfaceTextureAvailable at all, a size change at the first layout, a frame 9 ms later.
        val watch = OvtSurfaceWatch(true, false)
        assertEquals("the stall check is scheduled", Delivery.FORWARD_FIRST, watch.delivered(1_000))
        assertEquals("a later size change is only passed on", Delivery.FORWARD, watch.delivered(1_005))
        watch.swapped(1_008)
        assertTrue(watch.framed(1_009))
        assertFalse("one first frame", watch.framed(1_025))
        assertEquals("delay from the delivery, not the uptime", 9, watch.firstFrameDelay())
        assertEquals("a start that drew is left alone", Outcome.DREW, watch.check(3_000, true, true))
        assertEquals(-1, watch.frameDelayAfterHandOver())
    }

    @Test
    fun aStallIsHandedOverOnceAndTheFrameTimedFromThere() {
        val watch = OvtSurfaceWatch(true, false)
        watch.delivered(1_000) // Qt dropped this one (the race)
        assertEquals("no frame after the delay: hand over", Outcome.HAND_OVER, watch.check(3_000, true, true))
        assertEquals("only once", Outcome.NOTHING, watch.check(5_000, true, true))
        watch.swapped(3_011)
        assertTrue(watch.framed(3_012))
        assertEquals(2_012, watch.firstFrameDelay())
        assertEquals(12, watch.frameDelayAfterHandOver())
    }

    @Test
    fun theTestSwitchesWithholdTheFirstDeliveryAndCanTurnTheRecoveryOff() {
        val off = OvtSurfaceWatch(false, true)
        assertEquals(Delivery.WITHHOLD_FIRST, off.delivered(0))
        assertEquals("only the first", Delivery.FORWARD, off.delivered(4))
        assertEquals("the hang is seen but not handed over", Outcome.RECOVERY_OFF, off.check(2_000, true, true))

        val on = OvtSurfaceWatch(true, true)
        assertEquals(Delivery.WITHHOLD_FIRST, on.delivered(0))
        assertEquals(Outcome.HAND_OVER, on.check(2_000, true, true))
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
        assertEquals("the new window is still checked", Outcome.HAND_OVER, new.check(2_500, true, true))
    }

    @Test
    fun aLaunchBehindTheLockScreenIsCheckedAgainOnceQtIsActive() {
        // Fold run of 09ce28c, extra start: the lock screen came back, Qt was suspended at the check.
        val watch = OvtSurfaceWatch(true, false)
        watch.delivered(0)
        assertEquals("nothing decided while Qt is suspended", Outcome.WAIT_FOR_ACTIVE, watch.check(2_000, false, true))
        assertTrue("unlocked: check again", watch.activated())
        assertEquals("still no frame: hand over", Outcome.HAND_OVER, watch.check(9_000, true, true))
        assertFalse("nothing more after the hand-over", watch.activated())
    }

    @Test
    fun aLaunchThatDrawsAfterTheUnlockIsLeftAlone() {
        val watch = OvtSurfaceWatch(true, false)
        watch.delivered(0)
        assertEquals(Outcome.WAIT_FOR_ACTIVE, watch.check(2_000, false, true))
        watch.swapped(7_050)
        assertFalse("drew on its own once active", watch.activated())
        assertEquals(Outcome.DREW, watch.check(9_000, true, true))
    }

    @Test
    fun repeatedPausesLeaveOneCheck() {
        val watch = OvtSurfaceWatch(true, false)
        watch.delivered(0)
        assertEquals(Outcome.WAIT_FOR_ACTIVE, watch.check(2_000, false, true))
        assertTrue("the first resume schedules the check", watch.activated())
        assertFalse("another resume before it runs does not schedule a second", watch.activated())
        assertEquals("paused again when it ran: wait again", Outcome.WAIT_FOR_ACTIVE, watch.check(6_000, false, true))
        assertTrue(watch.activated())
        assertFalse(watch.activated())
        assertEquals(Outcome.HAND_OVER, watch.check(20_000, true, true))
        assertEquals("handed over once per window", Outcome.NOTHING, watch.check(30_000, true, true))
    }

    @Test
    fun qtActiveButTheSurfaceNotUsableWaitsForTheNextSurface() {
        // Fold recheck of 75b1de4, case B: one silent path in that head; now it logs and waits.
        val watch = OvtSurfaceWatch(true, false)
        watch.delivered(0)
        assertEquals(Outcome.WAIT_FOR_SURFACE, watch.check(2_000, true, false))
        assertFalse("a resume is not what it waits for", watch.activated())
        assertEquals("the next delivery schedules the check", Delivery.FORWARD_FIRST, watch.delivered(3_000))
        assertEquals("only that one", Delivery.FORWARD, watch.delivered(3_010))
        assertEquals("usable now, still no frame: hand over", Outcome.HAND_OVER, watch.check(5_000, true, true))
    }

    @Test
    fun qtActiveButTheViewDetachedWaitsForTheAttach() {
        val watch = OvtSurfaceWatch(true, false)
        watch.delivered(0)
        watch.surfaceLost() // detached
        assertTrue("attached again: check", watch.attached())
        assertFalse("once", watch.attached())
        assertEquals(Outcome.WAIT_FOR_SURFACE, watch.check(2_000, true, false))
        assertTrue("attached again after the check: check again", watch.attached())
        assertEquals(Outcome.HAND_OVER, watch.check(4_000, true, true))
    }

    @Test
    fun aSurfaceDestroyedByThePauseIsReplacedAndTheNewOneChecked() {
        val watch = OvtSurfaceWatch(true, false)
        assertEquals(Delivery.FORWARD_FIRST, watch.delivered(0))
        assertEquals(Outcome.WAIT_FOR_ACTIVE, watch.check(2_000, false, true))
        watch.surfaceLost()
        assertFalse("waits for the surface now, not for Qt", watch.activated())
        assertEquals("the new surface schedules its own check", Delivery.FORWARD_FIRST, watch.delivered(6_000))
        assertEquals(Delivery.FORWARD, watch.delivered(6_010))
        assertEquals("Qt still suspended", Outcome.WAIT_FOR_ACTIVE, watch.check(8_000, false, true))
        assertTrue(watch.activated())
        assertEquals("no frame on the new surface: hand it over", Outcome.HAND_OVER, watch.check(10_000, true, true))
        watch.surfaceLost()
        assertEquals("after the hand-over a new surface is only passed on", Delivery.FORWARD, watch.delivered(11_000))
        assertFalse(watch.attached())
        assertEquals("at most once per window", Outcome.NOTHING, watch.check(13_000, true, true))
    }

    @Test
    fun aLostSurfaceAfterTheFirstFrameChangesNothing() {
        val watch = OvtSurfaceWatch(true, false)
        watch.delivered(0)
        watch.swapped(80)
        watch.surfaceLost()
        assertEquals(Delivery.FORWARD, watch.delivered(5_000))
        assertFalse(watch.attached())
        assertEquals(Outcome.DREW, watch.check(7_000, true, false))
    }

    @Test
    fun nothingBeforeTheFirstDelivery() {
        val watch = OvtSurfaceWatch(true, false)
        assertEquals(Outcome.NOTHING, watch.check(10_000, true, true))
        assertEquals(Outcome.NOTHING, watch.check(10_000, false, false))
        assertFalse(watch.activated())
        watch.surfaceLost()
        assertFalse(watch.attached())
        assertEquals(Delivery.FORWARD_FIRST, watch.delivered(0))
        assertEquals(-1, watch.firstFrameDelay())
    }
}
