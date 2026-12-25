// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.qtproject.qt.android;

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
     * Describes Qt's process-wide state for a diagnostic line (#1464): the Activity Qt currently holds, the application
     * state and the ready flags. Free of side effects: it must not create a delegate (QtEmbeddedViewInterfaceFactory
     * .create() builds one for an Activity that has none). Call on any thread.
     */
    public static String describe() {
        QtNative.ApplicationStateDetails d = QtNative.getStateDetails();
        android.app.Activity held = QtNative.activity();
        return "qtActivity=" + (held == null ? "null" : Integer.toHexString(System.identityHashCode(held)))
            + " state=" + d.state + " started=" + d.isStarted + " nativeReady=" + d.nativePluginIntegrationReady
            + " lostActions=" + lostActions();
    }

    /**
     * Issue #1561 diagnostics: how many Qt actions (QtWindow.createSurface among them) wait in QtNative's queue for
     * the application to be Active. -1 if the field is not readable. Read only, takes no lock.
     */
    private static int lostActions() {
        try {
            java.lang.reflect.Field f = QtNative.class.getDeclaredField("m_lostActions");
            f.setAccessible(true);
            return ((java.util.List<?>) f.get(null)).size();
        } catch (ReflectiveOperationException | RuntimeException e) {
            return -1;
        }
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
