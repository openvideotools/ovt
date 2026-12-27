// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.qtproject.qt.android;

import android.app.Activity;
import android.content.Context;
import android.content.ContextWrapper;
import android.content.pm.ApplicationInfo;
import android.graphics.PixelFormat;
import android.graphics.SurfaceTexture;
import android.media.Image;
import android.media.ImageReader;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;
import android.view.Surface;
import android.view.TextureView;
import android.view.View;
import android.view.ViewGroup;

import androidx.annotation.VisibleForTesting;

import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Map;
import java.util.WeakHashMap;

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
 * onSurfaceTextureSizeChanged() does on every resize. A start that draws its first frame in time is not touched. When Qt is not active at the check (the lock screen
 * came back during the launch), it logs that and checks again {@link #RECOVERY_DELAY_MS} after Qt is active; when the
 * surface is not usable (destroyed, or the view detached) before a frame, it logs that and checks the next surface or
 * attach. Every check writes one line, one check is pending at a time, and each window is handed its surface again at
 * most once.
 *
 * <p>It also unblocks Qt when a window's first surface can never come (issue #1650). Qt's render thread waits in
 * QAndroidPlatformOpenGLWindow::eglSurface(), with no timeout, from createSurface() until the QtTextureView delivers
 * its surface, and the Qt main thread waits for the render thread while it exposes the window. When the Activity goes
 * away first (a recreation or a finish right after the QML root is ready), the QtTextureView is added to, or stays in,
 * a QtWindow that is no longer attached, and a detached TextureView never delivers a surface: Qt stays blocked for good
 * (a blank app, or Qt's "Failed to initialize graphics backend for OpenGL" abort). In that case, and only then, Qt gets
 * a stand-in surface that nothing shows (an ImageReader that drops every frame), so it can finish the expose, run the
 * hide MainActivity posted and delete the window. It acts when the view is added or detached, and posts the hand-over
 * (#1725: Qt drops a surface that comes before its window's m_surfaceCreated flag); a window that still draws no frame
 * gets a new stand-in after STAND_IN_RETRY_MS, a few times at most.
 * A window whose view had delivered a surface but drew no frame before the view was detached gets the same stand-in
 * a little later (#1739: Qt may have dropped that delivery, and the detach cancels the #1386 check).
 * Re-check on every Qt version change (platform_android.cpp stops the build on another Qt).
 */
public final class OvtQtSurface {
    private static final String TAG = "OVT";
    /** A normal start draws far sooner (smoke step 2b prints the times); a stalled one never does. */
    static final long RECOVERY_DELAY_MS = 2000;

    private OvtQtSurface() {}

    /**
     * The watch of each QtWindow's surface, by the QtWindow. Per window, so that a second Activity in the same process
     * (a recreation, #1464, #1561) gets a watch of its own and the old window's frames are not counted for it.
     */
    private static final Map<QtWindow, OvtSurfaceWatch> s_watches = Collections.synchronizedMap(new WeakHashMap<>());

    /**
     * The stand-in surfaces of each QtWindow that got one (#1650), one ImageReader per hand-over. Nothing closes a
     * reader explicitly: the map keeps them
     * as long as Qt keeps the QtWindow (native code holds the window until it destroys its platform window, so the
     * reader cannot be finalised while Qt can still render into its surface), and ImageReader's finaliser closes it
     * after that. One 16x16 reader of two buffers per hand-over, rare and bounded. A value must never reference the
     * window or its Activity (the drain listener captures only the reader). UI thread only.
     */
    private static final Map<QtWindow, List<ImageReader>> s_standIns = Collections.synchronizedMap(new WeakHashMap<>());
    private static Handler s_standInHandler;
    private static volatile int s_standInCount;

    /**
     * Called by native code (Platform::attachShell, platform.cpp) on Qt's render thread at a Qt Quick window's first
     * frameSwapped, which the threaded render loop emits only after a frame on the window's swap chain, that is, on
     * the surface Qt received. {@code qtWindow} is the window's QtWindow (QAndroidPlatformWindow::winId()).
     * TextureView's onSurfaceTextureUpdated cannot tell: it also fires after a mere resize.
     */
    @UsedFromNativeCode
    static void qtFrameSwapped(Object qtWindow) {
        final long now = SystemClock.uptimeMillis();
        final OvtSurfaceWatch watch = qtWindow instanceof QtWindow ? s_watches.get((QtWindow)qtWindow) : null;
        if (watch == null)
            return;
        watch.swapped(now);
        new Handler(Looper.getMainLooper()).post(() -> {
            if (!watch.framed(now))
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
        diag(group, "OVT: diag watching " + group.getClass().getSimpleName() + " for Qt windows ("
            + group.getChildCount() + " children)");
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
        s_watches.put(window, watch);
        diag(view, "OVT: diag watching a Qt window's surface (" + view.getWidth() + "x" + view.getHeight()
            + ", attached=" + view.isAttachedToWindow() + ", Qt state " + QtNative.getStateDetails().state
            + ", window " + id(window) + " in view " + id(qtViewOf(window)) + ")");
        final Handler handler = new Handler(Looper.getMainLooper());
        // Whether Qt has had a surface from this view (#1650: after that, Qt no longer waits for one).
        final boolean[] gotSurface = {false};
        final Runnable[] check = new Runnable[1];
        // Qt calls its state listeners with its listener list locked: take this one out on the UI thread instead.
        final QtNative.AppStateDetailsListener resumed = new QtNative.AppStateDetailsListener() {
            @Override
            public void onAppStateDetailsChanged(QtNative.ApplicationStateDetails details) {
                if (details.state != QtNative.ApplicationState.ApplicationActive)
                    return;
                final QtNative.AppStateDetailsListener self = this;
                handler.post(() -> {
                    QtNative.unregisterAppStateListener(self);
                    if (watch.activated())
                        schedule(handler, check[0]);
                });
            }
        };
        // Every outcome but DREW (whose line is the first-frame line) writes exactly one line.
        check[0] = () -> {
            // The current surface: a new one if a pause destroyed the first.
            SurfaceTexture texture = view.getSurfaceTexture();
            boolean active = QtNative.getStateDetails().state == QtNative.ApplicationState.ApplicationActive;
            boolean usable = texture != null && view.isAvailable() && view.isAttachedToWindow();
            String size = view.getWidth() + "x" + view.getHeight();
            switch (watch.check(SystemClock.uptimeMillis(), active, usable)) {
            case DREW:
                return;
            case NOTHING:
                Log.i(TAG, "OVT: Qt surface check: nothing to do (#1386)");
                return;
            case WAIT_FOR_ACTIVE:
                Log.i(TAG, "OVT: Qt not active " + RECOVERY_DELAY_MS + " ms after its surface, no frame yet; checking"
                    + " again " + RECOVERY_DELAY_MS + " ms after Qt is active (#1386)");
                QtNative.registerAppStateListener(resumed);
                // Qt may have become active since this check read its state.
                QtNative.ApplicationStateDetails now = QtNative.getStateDetails();
                if (now.state == QtNative.ApplicationState.ApplicationActive)
                    resumed.onAppStateDetailsChanged(now);
                return;
            case WAIT_FOR_SURFACE:
                Log.i(TAG, "OVT: Qt active " + RECOVERY_DELAY_MS + " ms after its surface, no frame yet, but the surface"
                    + " is not usable (" + size + ", texture=" + (texture != null) + ", available=" + view.isAvailable()
                    + ", attached=" + view.isAttachedToWindow() + "); checking again at the next surface (#1386)");
                return;
            case RECOVERY_OFF:
                Log.w(TAG, "OVT: no Qt frame " + RECOVERY_DELAY_MS + " ms after Qt's surface (" + size
                    + "), Qt active; recovery off (#1386)");
                return;
            case HAND_OVER:
                Log.w(TAG, "OVT: no Qt frame " + RECOVERY_DELAY_MS + " ms after Qt's surface (" + size
                    + "), Qt active; handing the surface to Qt again (#1386)");
                gotSurface[0] = true;
                window.onSurfaceChanged(new Surface(texture));
                return;
            }
        };
        view.setSurfaceTextureListener(new TextureView.SurfaceTextureListener() {
            @Override
            public void onSurfaceTextureAvailable(SurfaceTexture texture, int width, int height) {
                if (deliver()) {
                    boolean first = !gotSurface[0];
                    gotSurface[0] = true;
                    if (!(first && droppedForTest(window)))
                        view.onSurfaceTextureAvailable(texture, width, height);
                }
            }

            @Override
            public void onSurfaceTextureSizeChanged(SurfaceTexture texture, int width, int height) {
                if (deliver()) {
                    boolean first = !gotSurface[0];
                    gotSurface[0] = true;
                    if (!(first && droppedForTest(window)))
                        view.onSurfaceTextureSizeChanged(texture, width, height);
                }
            }

            @Override
            public boolean onSurfaceTextureDestroyed(SurfaceTexture texture) {
                watch.surfaceLost();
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
                    schedule(handler, check[0]);
                if (delivery == OvtSurfaceWatch.Delivery.WITHHOLD_FIRST) {
                    Log.w(TAG, "OVT: test: withholding the first Qt surface from Qt (#1386)");
                    return false;
                }
                return true;
            }
        });
        // #1582: a detached view (its Activity finishing, or the view removed) must not stay referenced from Qt's
        // static listener list, nor keep a check pending; attached again, it is checked again.
        view.addOnAttachStateChangeListener(new View.OnAttachStateChangeListener() {
            @Override
            public void onViewAttachedToWindow(View v) {
                if (watch.attached())
                    schedule(handler, check[0]);
            }

            @Override
            public void onViewDetachedFromWindow(View v) {
                QtNative.unregisterAppStateListener(resumed);
                handler.removeCallbacks(check[0]);
                watch.surfaceLost();
                if (!gotSurface[0])
                    standInIfGoingAway(view, window, watch, "detached before its first surface");
                else if (!watch.hasSwapped())
                    standInLaterIfNoFrame(view, window, watch);
            }
        });
        if (!view.isAttachedToWindow())
            standInIfGoingAway(view, window, watch, "added to a detached window");
        // Not reached in practice (the listener goes in when Qt adds the view, before its first layout); a view that
        // was already laid out has delivered its surface, so start the clock now.
        if (view.getWidth() > 0 && watch.delivered(SystemClock.uptimeMillis()) != OvtSurfaceWatch.Delivery.FORWARD)
            schedule(handler, check[0]);
    }

    /**
     * #1650: hands Qt a stand-in surface for {@code window} when its Activity is going away and the window's own
     * QtTextureView cannot deliver one (see the class comment). A window that is merely not attached yet, in an
     * Activity that stays (MainActivity attaches its view once Qt has started), is left alone. UI thread only (the
     * hierarchy and attach-state listeners, watchTexture): the thread on which QtTextureView itself calls
     * onSurfaceChanged, so Qt sees the stand-in as it would a real surface, and a real one arriving later replaces it.
     * A window that already has a stand-in and makes a new QtTextureView (Qt destroys and recreates its surface, for
     * example on a re-expose before the posted hide runs) gets a new reader of its own, never the old surface again:
     * Qt clears its EGL surface on the render thread later than this hand-over, and a Surface whose producer is still
     * connected can fail eglCreateWindowSurface (EGL_BAD_ALLOC), on which Qt aborts.
     */
    private static void standInIfGoingAway(QtTextureView view, QtWindow window, OvtSurfaceWatch watch,
                                           String why) {
        // The QtView's context is its Activity. No fallback to the QtWindow's own context: that is whichever Activity
        // Qt's native side held when the window was made, which with a reduced OvtQtResume.releaseSteps can be an
        // older one. A QtWindow with no QtView left is detached from everything; its texture view's detach ran while
        // the QtView was still known.
        QtView qtView = qtViewOf(window);
        if (qtView == null) {
            Log.i(TAG, "OVT: Qt window " + id(window) + " " + why + " but in no QtView; no stand-in surface (#1650)");
            return;
        }
        Activity activity = activityOf(qtView.getContext());
        if (activity == null || !(activity.isDestroyed() || activity.isFinishing() || activity.isChangingConfigurations()))
            return;
        // #1725: never from inside Qt's own createSurface runnable. QAndroidPlatformWindow::createSurface() posts that
        // runnable (which adds the QtTextureView, and so calls this) and only then sets m_surfaceCreated; setSurface()
        // drops a surface for a window whose flag is still false, and the render thread then waits for good. Posted,
        // the hand-over runs after the runnable has returned, by when the render thread has set the flag.
        // The watch is this QtTextureView's own (from watchTexture), never a newer view's from s_watches.
        new Handler(Looper.getMainLooper()).post(() -> handOverStandIn(view, window, watch, why, 0));
    }

    /**
     * #1650, #1725: gives {@code window} a new stand-in surface (UI thread), and checks again
     * {@link #STAND_IN_RETRY_MS} later: when the window has drawn no frame by then (Qt dropped the surface after all),
     * it gets another new one, {@link #STAND_IN_RETRIES} times at most, one log line each. A newer QtTextureView of
     * the window (its own watch) ends the chain, as does Qt removing the window's surface or the window (it is done
     * with it); a newer QtTextureView gets stand-ins of its own.
     */
    private static void handOverStandIn(QtTextureView view, QtWindow window, OvtSurfaceWatch watch, String why,
                                        int retry) {
        if (watch != null && s_watches.get(window) != watch)
            return;
        if (retry > 0) {
            if (watch == null || watch.hasSwapped())
                return;
            // Qt is done with the window: ~QAndroidPlatformOpenGLWindow (and a Hidden application state) calls
            // destroySurface(), which removes this QtTextureView from its QtWindow; the destructor also wakes the
            // render thread's surface wait itself. A QtWindow in no QtView is detached from everything.
            if (view.getParent() != window || qtViewOf(window) == null) {
                Log.i(TAG, "OVT: Qt window " + id(window) + " drew no frame, but Qt has removed its surface or the"
                    + " window; no more stand-ins (#1725)");
                return;
            }
        }
        List<ImageReader> readers = s_standIns.get(window);
        if (readers == null) {
            readers = new ArrayList<>();
            s_standIns.put(window, readers);
        }
        ImageReader reader = ImageReader.newInstance(STAND_IN_SIZE, STAND_IN_SIZE, PixelFormat.RGBA_8888, 2);
        // Every frame is dropped at once, so the render thread never waits for a free buffer.
        reader.setOnImageAvailableListener(r -> {
            Image image = r.acquireLatestImage();
            if (image != null)
                image.close();
        }, standInHandler());
        readers.add(reader);
        ++s_standInCount;
        if (retry == 0) {
            Log.i(TAG, "OVT: Qt window " + id(window) + " of a closing Activity " + why
                + "; giving Qt stand-in surface " + readers.size() + " (#1650)");
        } else {
            ++s_standInRetries;
            Log.w(TAG, "OVT: Qt window " + id(window) + " drew no frame " + STAND_IN_RETRY_MS
                + " ms after its stand-in surface; giving Qt stand-in surface " + readers.size() + " (retry " + retry
                + " of " + STAND_IN_RETRIES + ", #1725)");
        }
        if (dropNextStandInForTest) {
            // Test seam: as when Qt's setSurface() drops it (the hand-over ran before Qt set m_surfaceCreated).
            dropNextStandInForTest = false;
            Log.w(TAG, "OVT: test: dropping stand-in surface " + readers.size() + ", as Qt does when it comes before"
                + " its m_surfaceCreated flag (#1725)");
        } else {
            window.onSurfaceChanged(reader.getSurface());
        }
        if (retry < STAND_IN_RETRIES && watch != null) {
            new Handler(Looper.getMainLooper()).postDelayed(
                () -> handOverStandIn(view, window, watch, why, retry + 1), STAND_IN_RETRY_MS);
        }
    }

    /**
     * #1739: a QtTextureView that delivered its surface but whose window had drawn no frame when the view was detached
     * (its Activity going away about 120 ms after the surface, as a quick recreation does). Qt may have dropped that
     * delivery (the #1386 race); the detach has cancelled the #1386 check that would hand it over again, and the window
     * can never get another surface from this view, so Qt's render thread would wait in eglSurface() for good and the
     * Qt thread behind it. {@link #UNDRAWN_DETACH_CHECK_MS} later, on the UI thread and without waiting for anything:
     * a window that has drawn by then (the usual case: about 250 ms after its surface), that has a newer QtTextureView,
     * whose view Qt has removed (it is done with the window) or whose view is attached again is left alone; otherwise
     * it gets a stand-in surface as in #1650, with the #1725 retries.
     */
    private static void standInLaterIfNoFrame(QtTextureView view, QtWindow window, OvtSurfaceWatch watch) {
        new Handler(Looper.getMainLooper()).postDelayed(() -> {
            if (watch.hasSwapped() || s_watches.get(window) != watch || view.isAttachedToWindow())
                return;
            if (view.getParent() != window) {
                Log.i(TAG, "OVT: Qt window " + id(window) + " drew no frame before its view was detached, but Qt has"
                    + " removed its surface or the window since; no stand-in (#1739)");
                return;
            }
            ++s_undrawnDetachStandIns;
            standInIfGoingAway(view, window, watch, "drew no frame " + UNDRAWN_DETACH_CHECK_MS
                + " ms after its view, which had delivered a surface, was detached (#1739)");
        }, UNDRAWN_DETACH_CHECK_MS);
    }

    /** #1739: how long after the detach a window that had a surface but no frame is checked again. */
    static final long UNDRAWN_DETACH_CHECK_MS = 1000;

    private static volatile int s_undrawnDetachStandIns;

    /** Test hook (RecreationTest): how many #1739 late checks went on to the stand-in path. */
    @VisibleForTesting
    public static int undrawnDetachStandIns() {
        return s_undrawnDetachStandIns;
    }

    /**
     * Test seam (#1739, RecreationTest; debuggable builds set it only from tests): the next first surface a
     * QtTextureView delivers is not passed to Qt, as when Qt's setSurface() drops it (it came before m_surfaceCreated), while
     * OvtQtSurface counts it as delivered. Taken once; {@link #droppedDeliveredSurfacesForTest()} counts the drops.
     */
    @VisibleForTesting
    public static volatile boolean dropNextDeliveredSurfaceForTest;

    private static volatile int s_droppedDeliveredForTest;

    /** Test hook (RecreationTest): how many delivered surfaces the #1739 seam has dropped. */
    @VisibleForTesting
    public static int droppedDeliveredSurfacesForTest() {
        return s_droppedDeliveredForTest;
    }

    // UI thread: true when the #1739 seam takes this delivery.
    private static boolean droppedForTest(QtWindow window) {
        if (!dropNextDeliveredSurfaceForTest)
            return false;
        dropNextDeliveredSurfaceForTest = false;
        ++s_droppedDeliveredForTest;
        Log.w(TAG, "OVT: test: dropping the delivered surface of Qt window " + id(window) + ", as Qt does when it"
            + " comes before its m_surfaceCreated flag (#1739)");
        return true;
    }

    /** #1725: how long a window may go without a frame after a stand-in surface before it gets a new one. */
    static final long STAND_IN_RETRY_MS = 1000;

    /** #1725: the most new stand-ins one hand-over gives a window that draws no frame. */
    static final int STAND_IN_RETRIES = 3;

    private static volatile int s_standInRetries;

    /**
     * Test seam (#1725, RecreationTest; debuggable builds set it only from tests): the next stand-in surface is not
     * passed to Qt, as when Qt's setSurface() drops it. Taken once.
     */
    @VisibleForTesting
    public static volatile boolean dropNextStandInForTest;

    /** Test hook (RecreationTest): how many stand-ins were retries after no frame (#1725). */
    @VisibleForTesting
    public static int standInRetries() {
        return s_standInRetries;
    }

    /** Test hook (RecreationTest): how many times Qt has been handed a stand-in surface in this process. */
    @VisibleForTesting
    public static int standInCount() {
        return s_standInCount;
    }

    private static final int STAND_IN_SIZE = 16;

    private static synchronized Handler standInHandler() {
        if (s_standInHandler == null) {
            HandlerThread thread = new HandlerThread("OvtStandInSurface");
            thread.start();
            s_standInHandler = new Handler(thread.getLooper());
        }
        return s_standInHandler;
    }

    private static Activity activityOf(Context context) {
        while (context instanceof ContextWrapper) {
            if (context instanceof Activity)
                return (Activity)context;
            context = ((ContextWrapper)context).getBaseContext();
        }
        return null;
    }

    // Debuggable builds only: how the watch was set up, so that a start that logged nothing else can be read.
    private static String id(Object object) {
        return object == null ? "none" : Integer.toHexString(System.identityHashCode(object));
    }

    // The QtView (QtQuickView) a QtWindow sits in, for the diag lines: which Activity's view a surface belongs to.
    private static QtView qtViewOf(View view) {
        for (android.view.ViewParent p = view.getParent(); p != null; p = p.getParent()) {
            if (p instanceof QtView)
                return (QtView)p;
        }
        return null;
    }

    private static void diag(View view, String line) {
        if ((view.getContext().getApplicationInfo().flags & ApplicationInfo.FLAG_DEBUGGABLE) != 0)
            Log.i(TAG, line);
    }

    // One check pending per window, however often the surface comes and goes or the app pauses and resumes.
    private static void schedule(Handler handler, Runnable check) {
        handler.removeCallbacks(check);
        handler.postDelayed(check, RECOVERY_DELAY_MS);
    }
}
