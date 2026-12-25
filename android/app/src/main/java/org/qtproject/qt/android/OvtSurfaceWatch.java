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
        /**
         * Pass it to Qt and schedule {@link #check} after the recovery delay: the first delivery, and the first one
         * after a check found the surface unusable or the surface was destroyed, while no frame had come.
         */
        FORWARD_FIRST,
        /** Pass it to Qt. */
        FORWARD,
        /** Test only: withhold the first delivery from Qt, as Qt's own race drops it; still schedule the check. */
        WITHHOLD_FIRST,
    }

    /** What {@link #check} found; the caller writes one log line for each, except {@link #DREW}. */
    enum Outcome {
        /** The window drew; its first-frame line is on its way. */
        DREW,
        /** Qt is not active (the lock screen, the background): check again once it is. */
        WAIT_FOR_ACTIVE,
        /** Qt is active but the surface is gone or the view detached: check again at the next surface or attach. */
        WAIT_FOR_SURFACE,
        /** Stalled, recovery off (the test that shows the hang). */
        RECOVERY_OFF,
        /** Stalled: the caller hands the current surface to Qt again. */
        HAND_OVER,
        /** Nothing to check: already handed over, or no delivery yet. */
        NOTHING,
    }

    private final boolean recover;
    private boolean withholdNext;
    private long deliveredAt = -1;
    private long handedAgainAt = -1;
    private long firstFrameAt = -1;
    private volatile long swappedAt = -1; // written on Qt's render thread
    private boolean waitingForActive;
    private boolean waitingForSurface;

    OvtSurfaceWatch(boolean recover, boolean withholdFirstForTest) {
        this.recover = recover;
        this.withholdNext = withholdFirstForTest;
    }

    /** onSurfaceTextureAvailable or onSurfaceTextureSizeChanged at {@code now} (ms). */
    Delivery delivered(long now) {
        if (deliveredAt >= 0) {
            if (!waitingForSurface)
                return Delivery.FORWARD;
            // A new or usable surface after a check found none: the next check looks at this one.
            waitingForSurface = false;
            waitingForActive = false;
            return pending() ? Delivery.FORWARD_FIRST : Delivery.FORWARD;
        }
        deliveredAt = now;
        if (withholdNext) {
            withholdNext = false;
            return Delivery.WITHHOLD_FIRST;
        }
        return Delivery.FORWARD_FIRST;
    }

    /** onSurfaceTextureDestroyed, or the view detached: the next delivery or attach is checked again. */
    void surfaceLost() {
        if (pending()) {
            waitingForSurface = true;
            waitingForActive = false;
        }
    }

    /** The view was attached again: true when the caller must schedule the check (a check is waiting for it). */
    boolean attached() {
        if (!waitingForSurface)
            return false;
        waitingForSurface = false;
        return pending();
    }

    /**
     * Qt became active: true when the caller must schedule the check again. Only the first activation after a
     * {@link Outcome#WAIT_FOR_ACTIVE} counts, so that pausing and resuming leaves one check pending.
     */
    boolean activated() {
        if (!waitingForActive)
            return false;
        waitingForActive = false;
        return pending();
    }

    /**
     * The check, {@code delay} ms after the surface, Qt's resume or the attach that scheduled it: with no frame yet,
     * waits while Qt is not active or the surface is not usable, and otherwise hands the surface over, once per window
     * (recovery on) or reports the hang (recovery off).
     */
    Outcome check(long now, boolean qtActive, boolean surfaceUsable) {
        if (hasSwapped() || firstFrameAt >= 0)
            return Outcome.DREW;
        if (!pending())
            return Outcome.NOTHING;
        if (!qtActive) {
            waitingForActive = true;
            return Outcome.WAIT_FOR_ACTIVE;
        }
        if (!surfaceUsable) {
            waitingForSurface = true;
            return Outcome.WAIT_FOR_SURFACE;
        }
        if (!recover)
            return Outcome.RECOVERY_OFF;
        handedAgainAt = now;
        return Outcome.HAND_OVER;
    }

    // Delivered, no frame and no hand-over yet.
    private boolean pending() {
        return deliveredAt >= 0 && firstFrameAt < 0 && !hasSwapped() && handedAgainAt < 0;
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
}
