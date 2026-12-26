// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.qtproject.qt.android;

import androidx.annotation.VisibleForTesting;

/**
 * Tells Qt 6.8 that the hosting Activity is already resumed, for a QtQuickView created after the first onResume.
 *
 * <p>OVT code, not Qt's: it lives in Qt's Java package only because QtNative's application-state API is
 * package-private.
 * QtEmbeddedDelegate, which the first QtQuickView constructs, sets the Qt application state to Active from its
 * ActivityLifecycleCallbacks.onActivityResumed. When the view is created after that callback has fired (MainActivity
 * creates it once the window is attached, issue #547), the state stays Suspended, and every action Qt queues for the
 * UI thread (creating the root window, the display metrics) waits forever. {@link #activityAlreadyResumed()} does what
 * that callback would have done. Re-check it on every Qt version change: Qt 6.9+ may rename these internals, and the
 * build then fails here.
 */
public final class OvtQtResume {
    private OvtQtResume() {}

    /** Call on the UI thread, after constructing the QtQuickView, only while the Activity is resumed. */
    public static void activityAlreadyResumed() {
        QtNative.ApplicationStateDetails details = QtNative.getStateDetails();
        if (!details.isStarted || details.state == QtNative.ApplicationState.ApplicationActive)
            return;
        QtNative.setApplicationState(QtNative.ApplicationState.ApplicationActive);
        QtNative.updateWindow();
    }

    /**
     * Runs {@code settled} on the UI thread after QtEmbeddedDelegate's display-metrics action (queued through
     * QtNative.runAction() once the native plugin is ready), which NPEs on the null insets of a finished Activity
     * (WI-A.452). runAction() keeps its actions in order, so one queued after Qt's runs after it. Call on the UI
     * thread after constructing the QtQuickView (the delegate's listener is then registered first).
     */
    public static void whenStartupActionsRan(Runnable settled) {
        if (QtNative.getStateDetails().nativePluginIntegrationReady) {
            QtNative.runAction(settled);
            return;
        }
        QtNative.registerAppStateListener(new QtNative.AppStateDetailsListener() {
            @Override
            public void onNativePluginIntegrationReadyChanged(boolean ready) {
                if (!ready)
                    return;
                final QtNative.AppStateDetailsListener self = this;
                // Unregistered from the action, not here: Qt is iterating its listener list right now.
                QtNative.runAction(() -> {
                    QtNative.unregisterAppStateListener(self);
                    settled.run();
                });
            }
        });
    }

    /**
     * Logs, with {@code tag}, when Qt's native plugin becomes ready and when the UI-thread action queued after it has run
     * (Qt's display-metrics action runs first). A diagnostic of StartupRecreationTest (#1464); call on the UI thread
     * after constructing the QtQuickView.
     */
    public static void traceStartup(String tag) {
        QtNative.registerAppStateListener(new QtNative.AppStateDetailsListener() {
            @Override
            public void onNativePluginIntegrationReadyChanged(boolean ready) {
                if (!ready)
                    return;
                android.util.Log.i(tag, "native plugin ready");
                final QtNative.AppStateDetailsListener self = this;
                QtNative.runAction(() -> {
                    QtNative.unregisterAppStateListener(self);
                    android.util.Log.i(tag, "action queued after the native-ready one has run");
                });
            }
        });
    }

    /**
     * Stops Qt's display-metrics action for {@code activity}, for an Activity that is destroyed before Qt's start-up
     * actions ran (issue #1464, #1416). QtEmbeddedDelegate keeps the Activity it was created for and, when the native
     * plugin becomes ready, queues setApplicationDisplayMetrics on it; by then the destroyed Activity's decor view is
     * detached, its root insets are null, and Qt throws. The next Activity's own QtQuickView registers a delegate of
     * its own, which sets the metrics from the live Activity. Call on the UI thread from onDestroy of an Activity whose
     * QtQuickView was created and whose Qt start-up actions have not run (finishing or not: the system finishes a
     * CLEAR_TASK relaunch without calling finish()).
     */
    public static void dropStartupActionsOf(android.app.Activity activity) {
        QtEmbeddedViewInterface delegate = QtEmbeddedViewInterfaceFactory.create(activity);
        if (delegate instanceof QtNative.AppStateDetailsListener)
            QtNative.unregisterAppStateListener((QtNative.AppStateDetailsListener)delegate);
    }

    /**
     * Lets Qt 6.8.3 forget {@code activity} once it is destroyed (issue #1646). Call on the UI thread right after
     * {@code super.onDestroy()}, with the Activity's QtQuickView.
     *
     * <p>Qt drops its per-Activity QtEmbeddedDelegate only on a destroy that is not a configuration change, and only
     * by quitting Qt; MainActivity reports every destroy as one (#614), and a recreation is one anyway. The delegate,
     * which holds the Activity, stayed registered as an app-state listener, as a DisplayManager listener (each delegate
     * registers one when its view starts Qt) and in the factory map, and the newest one also as Qt's window, menu and
     * input backend, so every destroyed Activity stayed reachable with its views. Its Application lifecycle callback is
     * dropped by OvtApplication, and Qt's native Activity reference moves to each new Activity ({@link
     * #qtDelegateCreated()}).
     */
    public static void releaseDestroyed(android.app.Activity activity, android.view.View qtView) {
        // A View in the signature: QtView is package-private, and a caller in another package that names it fails at
        // run time (IllegalAccessError), which neither the compiler nor the stubs report.
        QtView view = qtView instanceof QtView ? (QtView)qtView : null;
        QtEmbeddedViewInterface viewInterface = view != null ? view.m_viewInterface : null;
        final int steps = releaseSteps;
        if (viewInterface instanceof QtEmbeddedDelegate) {
            QtEmbeddedDelegate delegate = (QtEmbeddedDelegate)viewInterface;
            if ((steps & RELEASE_APP_STATE_LISTENER) != 0) {
                QtNative.unregisterAppStateListener(delegate);
                delegate.removeView(view); // view is a QtView here: the delegate came from it
            }
            if ((steps & RELEASE_DISPLAY_LISTENER) != 0)
                delegate.displayManager().unregisterDisplayListener(); // a no-op when it never registered
        }
        if ((steps & RELEASE_FACTORY_ENTRY) != 0)
            QtEmbeddedViewInterfaceFactory.remove(activity);
        android.util.Log.i("OVT", "OVT: released destroyed activity " + Integer.toHexString(System.identityHashCode(activity))
            + " steps=" + steps + " delegate=" + (viewInterface instanceof QtEmbeddedDelegate) + " " + describe());
        // Not dropped here: Qt's native Activity reference and, for the newest delegate, the window/menu/input
        // backends. Qt's platform plugin still runs posted work (a QWindow setVisible) between this destroy and the next
        // Activity's onCreate, and aborts on a null Activity (JNI GetMethodID with a NULL jclass; Mini run at 4039b49).
        // The next delegate replaces both in one step (qtDelegateCreated, and its backend registration at its first
        // state change), so at most the last destroyed Activity stays reachable until then.
    }

    /** Whether Qt has started in this process (its main() runs). */
    public static boolean isQtStarted() {
        return QtNative.getStateDetails().isStarted;
    }

    /** Whether Qt's application state is Suspended (its event loops stopped), for the #1652 test seam. */
    public static boolean isSuspended() {
        return QtNative.getStateDetails().state == QtNative.ApplicationState.ApplicationSuspended;
    }

    /**
     * Called by OvtApplication when Qt has just constructed a QtEmbeddedDelegate (its constructor registers the
     * lifecycle callback, after QtNative.setActivity). Qt 6.8.3 never calls QtNative.updateNativeActivity(), so its
     * native side (QtAndroidPrivate::activity() and context()) kept the first Activity of the process for good: a
     * direct JNI global reference to a destroyed Activity (#1646), whose configuration native code then read. Before
     * Qt has started there is nothing to update: Qt's start reads the current Activity.
     */
    public static void qtDelegateCreated() {
        if ((releaseSteps & RELEASE_NATIVE_ACTIVITY) != 0 && QtNative.getStateDetails().isStarted)
            QtNative.updateNativeActivity();
    }

    /** The releases of #1646, one bit each (see {@link #releaseSteps}). */
    public static final int RELEASE_FACTORY_ENTRY = 1;
    public static final int RELEASE_DISPLAY_LISTENER = 2;
    /** The delegate's app-state listener, and the view's entry in the delegate ({@code removeView}). */
    public static final int RELEASE_APP_STATE_LISTENER = 4;
    /** OvtApplication's drop of the delegate's Application lifecycle callback. */
    public static final int RELEASE_LIFECYCLE_CALLBACK = 8;
    /** qtDelegateCreated's move of Qt's native Activity reference to the new Activity. */
    public static final int RELEASE_NATIVE_ACTIVITY = 16;
    public static final int RELEASE_ALL = 31;

    /**
     * The releases that run (#1646), all by default. Tests set it before the first MainActivity starts, to find out
     * which release a misbehaviour comes from (ActivityReleaseTest's {@code ovt.release_steps} argument). A diagnostic
     * only: acceptance evidence must use {@link #RELEASE_ALL}, and a smaller mask makes the leak check fail, not pass.
     */
    @VisibleForTesting
    public static volatile int releaseSteps = RELEASE_ALL;

    /**
     * The QWindow pointer of the Qt Quick window that {@code qtView} (a QtQuickView) shows, or 0 while it has none
     * (issue #1650). A View in the signature, as in {@link #releaseDestroyed}: QtView is package-private.
     */
    public static long windowReferenceOf(android.view.View qtView) {
        return qtView instanceof QtView ? ((QtView)qtView).windowReference() : 0L;
    }

    /** Whether {@code callback} is the Application lifecycle callback a QtEmbeddedDelegate registers (#1646). */
    public static boolean isQtDelegateCallback(Object callback) {
        if (callback == null)
            return false;
        Class<?> type = callback.getClass();
        return type.getEnclosingClass() == QtEmbeddedDelegate.class
            || type.getName().startsWith(QtEmbeddedDelegate.class.getName() + "$");
    }

    /** The Activity Qt's Java side holds now (a weak reference; null when there is none). */
    public static android.app.Activity qtActivity() {
        return QtNative.activity();
    }

    /**
     * Describes Qt's process-wide state for a diagnostic line (#1464): the Activity Qt currently holds, the application
     * state and the ready flags. Free of side effects: it must not create a delegate (QtEmbeddedViewInterfaceFactory
     * .create() builds one for an Activity that has none). Call on any thread.
     */
    public static String describe() {
        QtNative.ApplicationStateDetails d = QtNative.getStateDetails();
        android.app.Activity held = QtNative.activity();
        return "qtActivity=" + (held == null ? "null" : Integer.toHexString(System.identityHashCode(held)))
            + " state=" + d.state + " started=" + d.isStarted + " nativeReady=" + d.nativePluginIntegrationReady;
    }

    /** Logs every change of Qt's application state with {@code tag} (#1464). Call once per process, on the UI thread. */
    public static void traceStates(String tag) {
        QtNative.registerAppStateListener(new QtNative.AppStateDetailsListener() {
            @Override
            public void onAppStateDetailsChanged(QtNative.ApplicationStateDetails d) {
                android.app.Activity held = QtNative.activity();
                android.util.Log.i(tag, "Qt state=" + d.state + " started=" + d.isStarted + " nativeReady="
                    + d.nativePluginIntegrationReady + " qtActivity="
                    + (held == null ? "null" : Integer.toHexString(System.identityHashCode(held))));
            }
        });
    }
}
