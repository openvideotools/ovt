// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.qtproject.qt.android;

import android.graphics.SurfaceTexture;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;
import android.view.Surface;
import android.view.TextureView;
import android.view.View;
import android.view.ViewGroup;

/**
 * Hands Qt 6.8 its window surface again when Qt dropped the first delivery (issue #1386).
 *
 * <p>OVT code, not Qt's: it lives in Qt's Java package only because QtWindow and QtTextureView are package-private.
 * QAndroidPlatformWindow::createSurface() (qtbase v6.8.3, src/plugins/platforms/android/qandroidplatformwindow.cpp)
 * posts QtWindow.createSurface() to the UI thread and only then sets m_surfaceCreated; QAndroidPlatformWindow::
 * setSurface() ignores a surface for a window whose m_surfaceCreated is still false. When the UI thread delivers the
 * QtTextureView's surface inside that gap, Qt drops it. Its render thread then waits in
 * QAndroidPlatformOpenGLWindow::eglSurface() for a surface that never comes again, and the UI never appears. The
 * same code is in Qt 6.10.1.
 *
 * <p>The recovery acts only when it is needed: when no frame has come {@link #RECOVERY_DELAY_MS} after the
 * QtTextureView first delivered its surface (its first onSurfaceTextureSizeChanged; see OvtSurfaceWatch), while Qt
 * is active, it logs one line and passes the surface to QtWindow.onSurfaceChanged() once more, as Qt's own
 * onSurfaceTextureSizeChanged() does on every resize. A start that draws its first frame in time is not touched.
 * Re-check on every Qt version change (platform_android.cpp stops the build on another Qt).
 */
public final class OvtQtSurface {
    private static final String TAG = "OVT";
    /** A normal start draws far sooner (smoke step 2b prints the times); a stalled one never does. */
    static final long RECOVERY_DELAY_MS = 2000;

    private OvtQtSurface() {}

    /** Uptime of Qt's first frame in this process, -1 before it (written on Qt's render thread). */
    private static volatile long s_firstFrameAt = -1;
    /** The watch of the newest QtTextureView, which the first frame is timed against. UI thread only. */
    private static OvtSurfaceWatch s_current;

    /**
     * Called once by native code (Platform::attachShell, platform.cpp) on Qt's render thread, at the shell window's
     * first frameSwapped. TextureView's onSurfaceTextureUpdated cannot tell: it also fires after a mere resize.
     */
    @UsedFromNativeCode
    static void qtFrameSwapped() {
        final long now = SystemClock.uptimeMillis();
        s_firstFrameAt = now;
        new Handler(Looper.getMainLooper()).post(() -> {
            OvtSurfaceWatch watch = s_current;
            if (watch == null || !watch.framed(now))
                return;
            // With a hand-over, a first frame right after it shows that the dropped surface was the stall.
            long after = watch.frameDelayAfterHandOver();
            Log.i(TAG, "OVT: first Qt frame " + watch.firstFrameDelay() + " ms after Qt's surface"
                + (after >= 0 ? ", " + after + " ms after handing it over again" : ""));
        });
    }

    /**
     * Watches the windows Qt adds to {@code qtView} (a QtQuickView) for a dropped first surface. Call on the UI
     * thread right after constructing the view, before it is attached.
     *
     * @param recover hand the surface over again when the first frame does not come (false only for the test that
     *     shows the hang)
     * @param dropFirstForTest debug builds only: withhold the first surface from Qt, as the race does, so that a
     *     test can trigger the hang on demand
     */
    public static void watch(View qtView, boolean recover, boolean dropFirstForTest) {
        if (qtView instanceof ViewGroup)
            hook((ViewGroup)qtView, new Options(recover, dropFirstForTest));
    }

    private static final class Options {
        final boolean recover;
        boolean dropNext;

        Options(boolean recover, boolean dropFirstForTest) {
            this.recover = recover;
            this.dropNext = dropFirstForTest;
        }
    }

    // QtView adds the root QtWindow, a QtWindow adds child QtWindows and its surface container (createSurface()).
    // Neither Qt class sets a hierarchy listener of its own.
    private static void hook(ViewGroup group, Options options) {
        group.setOnHierarchyChangeListener(new ViewGroup.OnHierarchyChangeListener() {
            @Override
            public void onChildViewAdded(View parent, View child) {
                added(parent, child, options);
            }

            @Override
            public void onChildViewRemoved(View parent, View child) {}
        });
        for (int i = 0; i < group.getChildCount(); ++i)
            added(group, group.getChildAt(i), options);
    }

    private static void added(View parent, View child, Options options) {
        if (child instanceof QtWindow)
            hook((QtWindow)child, options);
        else if (child instanceof QtTextureView && parent instanceof QtWindow)
            watchTexture((QtTextureView)child, (QtWindow)parent, options);
    }

    // QtTextureView is its own listener; this one forwards every call to it unchanged and notes the first delivery
    // (OvtSurfaceWatch). The first frame comes from qtFrameSwapped().
    private static void watchTexture(QtTextureView view, QtWindow window, Options options) {
        final OvtSurfaceWatch watch = new OvtSurfaceWatch(options.recover, options.dropNext);
        options.dropNext = false;
        s_current = watch;
        s_firstFrameAt = -1; // a new Qt view (an Activity recreated in this process) draws its own first frame
        final Handler handler = new Handler(Looper.getMainLooper());
        final Runnable check = () -> {
            if (s_firstFrameAt >= 0)
                return; // drawn; its line is on its way to the UI thread
            SurfaceTexture texture = view.getSurfaceTexture();
            boolean active = QtNative.getStateDetails().state == QtNative.ApplicationState.ApplicationActive;
            boolean usable = texture != null && view.isAvailable() && view.isAttachedToWindow();
            if (!watch.stalled(active, usable))
                return;
            boolean handOver = watch.shouldHandOver(SystemClock.uptimeMillis(), active, usable);
            Log.w(TAG, "OVT: no Qt frame " + RECOVERY_DELAY_MS + " ms after Qt's surface (" + view.getWidth() + "x"
                + view.getHeight() + "), Qt active; "
                + (handOver ? "handing the surface to Qt again" : "recovery off") + " (#1386)");
            if (handOver)
                window.onSurfaceChanged(new Surface(texture));
        };
        view.setSurfaceTextureListener(new TextureView.SurfaceTextureListener() {
            @Override
            public void onSurfaceTextureAvailable(SurfaceTexture texture, int width, int height) {
                if (deliver())
                    view.onSurfaceTextureAvailable(texture, width, height);
            }

            @Override
            public void onSurfaceTextureSizeChanged(SurfaceTexture texture, int width, int height) {
                if (deliver())
                    view.onSurfaceTextureSizeChanged(texture, width, height);
            }

            @Override
            public boolean onSurfaceTextureDestroyed(SurfaceTexture texture) {
                return view.onSurfaceTextureDestroyed(texture);
            }

            @Override
            public void onSurfaceTextureUpdated(SurfaceTexture texture) {
                view.onSurfaceTextureUpdated(texture);
            }

            // True when the callback goes on to Qt.
            private boolean deliver() {
                OvtSurfaceWatch.Delivery delivery = watch.delivered(SystemClock.uptimeMillis());
                if (delivery != OvtSurfaceWatch.Delivery.FORWARD)
                    handler.postDelayed(check, RECOVERY_DELAY_MS);
                if (delivery == OvtSurfaceWatch.Delivery.WITHHOLD_FIRST) {
                    Log.w(TAG, "OVT: test: withholding the first Qt surface from Qt (#1386)");
                    return false;
                }
                return true;
            }
        });
        // Not reached in practice (the listener goes in when Qt adds the view, before its first layout); a view that
        // was already laid out has delivered its surface, so start the clock now.
        if (view.getWidth() > 0 && watch.delivered(SystemClock.uptimeMillis()) != OvtSurfaceWatch.Delivery.FORWARD)
            handler.postDelayed(check, RECOVERY_DELAY_MS);
    }
}
