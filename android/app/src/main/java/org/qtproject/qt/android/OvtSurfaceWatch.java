// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.qtproject.qt.android;

/**
 * What OvtQtSurface does for one QtTextureView, without Android types, so that a JVM test can walk the callback orders
 * the devices show (issue #1386).
 *
 * <p>QtTextureView hands its SurfaceTexture to TextureView in its constructor, so TextureView never calls
 * onSurfaceTextureAvailable for it (it does that only for a SurfaceTexture it creates itself). Qt receives its surface
 * from the first onSurfaceTextureSizeChanged instead, when the view is first laid out. Either callback is therefore a
 * delivery of the surface to Qt, and the first one starts the clock.
 */
final class OvtSurfaceWatch {
    /** What to do with a surface callback. */
    enum Delivery {
        /** Pass it to Qt; on the first one, also schedule {@link #shouldHandOver} after the recovery delay. */
        FORWARD_FIRST,
        /** Pass it to Qt. */
        FORWARD,
        /** Test only: withhold the first delivery from Qt, as Qt's own race drops it; still schedule the check. */
        WITHHOLD_FIRST,
    }

    private final boolean recover;
    private boolean withholdNext;
    private long deliveredAt = -1;
    private long handedAgainAt = -1;
    private long firstFrameAt = -1;
    private volatile long swappedAt = -1; // written on Qt's render thread

    OvtSurfaceWatch(boolean recover, boolean withholdFirstForTest) {
        this.recover = recover;
        this.withholdNext = withholdFirstForTest;
    }

    /** onSurfaceTextureAvailable or onSurfaceTextureSizeChanged at {@code now} (ms). */
    Delivery delivered(long now) {
        if (deliveredAt >= 0)
            return Delivery.FORWARD;
        deliveredAt = now;
        if (withholdNext) {
            withholdNext = false;
            return Delivery.WITHHOLD_FIRST;
        }
        return Delivery.FORWARD_FIRST;
    }

    /** Qt's render thread: the window's first frame was swapped at {@code now}. */
    void swapped(long now) {
        if (swappedAt < 0)
            swappedAt = now;
    }

    /** True once {@link #swapped} has been called, on any thread. */
    boolean hasSwapped() {
        return swappedAt >= 0;
    }

    /** UI thread, after {@link #swapped}: true for the first frame, which the caller logs. */
    boolean framed(long now) {
        if (firstFrameAt >= 0)
            return false;
        firstFrameAt = now;
        return true;
    }

    /** Milliseconds from the first delivery to the first frame; -1 before either. */
    long firstFrameDelay() {
        return deliveredAt >= 0 && firstFrameAt >= 0 ? firstFrameAt - deliveredAt : -1;
    }

    /** Milliseconds from the hand-over to the first frame; -1 without a hand-over or a frame. */
    long frameDelayAfterHandOver() {
        return handedAgainAt >= 0 && firstFrameAt >= 0 ? firstFrameAt - handedAgainAt : -1;
    }

    /** True when the stall check found no frame and recovery is off: the caller only logs. */
    boolean stalled(boolean qtActive, boolean surfaceUsable) {
        return deliveredAt >= 0 && firstFrameAt < 0 && qtActive && surfaceUsable;
    }

    /**
     * The check after the recovery delay: true when the caller must hand the surface to Qt again (no frame yet, Qt
     * active, the surface still usable, recovery on). Records the time of the hand-over.
     */
    boolean shouldHandOver(long now, boolean qtActive, boolean surfaceUsable) {
        if (!recover || !stalled(qtActive, surfaceUsable) || handedAgainAt >= 0)
            return false;
        handedAgainAt = now;
        return true;
    }
}
