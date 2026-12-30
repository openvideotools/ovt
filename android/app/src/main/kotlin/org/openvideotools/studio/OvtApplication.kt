// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.app.Activity
import android.app.Application
import android.os.Bundle
import android.util.Log
import org.qtproject.qt.android.OvtQtResume
import java.lang.ref.WeakReference

/**
 * The app's Application (issue #1646): lets go of the lifecycle callback that Qt 6.8.3 registers for each Activity.
 *
 * Every QtQuickView's QtEmbeddedDelegate registers an Application.ActivityLifecycleCallbacks that holds the delegate,
 * and so its Activity, and unregisters it only on a destroy that is not a configuration change, together with quitting
 * Qt. MainActivity keeps Qt alive by reporting every destroy as one (#614), so each destroyed MainActivity stayed
 * registered here for good. The Application's callback list is a hidden API, so the callback is caught when Qt
 * registers it: it is wrapped, the wrapper forwards every call, and it unregisters itself after forwarding the
 * destroy of the Activity it was registered for. Qt's own unregister call still finds it. The rest of Qt's references
 * are dropped by OvtQtResume.releaseDestroyed.
 */
class OvtApplication : Application() {
    internal companion object {
        private const val TAG = "OVT"

        /**
         * The Activity Qt started with (the owner of the first Qt lifecycle callback), weakly. Qt 6.8.3 builds its
         * QtClipboardManager once, from that Activity, and its primary-clip listener keeps it for the life of the
         * process (#1646; FirstQtActivity in the instrumentation tests leaves it out of the leak checks).
         */
        @Volatile
        var qtStartActivity: WeakReference<Activity>? = null
            private set
    }

    /** Qt's callbacks and their wrappers; the registration and every dispatch run on the UI thread. */
    private val qtCallbacks = HashMap<ActivityLifecycleCallbacks, ActivityLifecycleCallbacks>()

    override fun registerActivityLifecycleCallbacks(callback: ActivityLifecycleCallbacks) {
        if (!OvtQtResume.isQtDelegateCallback(callback)) {
            super.registerActivityLifecycleCallbacks(callback)
            return
        }
        // Qt 6.8.3 registers it in the delegate's constructor, after QtNative.setActivity(the delegate's Activity), so
        // that Activity is its owner. If a later Qt registered first, the Activity found here would be an older one,
        // finishing, destroyed or none, and dropping the callback at its destroy would take the new delegate's
        // resume handling with it (a Suspended Qt, as in #547). Then the callback is kept unwrapped: it leaks, no more.
        val owner = OvtQtResume.qtActivity()
        if (qtStartActivity == null && owner != null) qtStartActivity = WeakReference(owner)
        if (owner == null || owner.isFinishing || owner.isDestroyed) {
            Log.w(TAG, "OVT: Qt's lifecycle callback has no live owner ($owner); kept registered (#1646)")
            super.registerActivityLifecycleCallbacks(callback) // nor is Qt's native Activity reference moved to it
            return
        }
        if ((OvtQtResume.releaseSteps and OvtQtResume.RELEASE_LIFECYCLE_CALLBACK) == 0) {
            super.registerActivityLifecycleCallbacks(callback)
        } else {
            Log.i(TAG, "OVT: Qt lifecycle callback wrapped, owner ${Integer.toHexString(System.identityHashCode(owner))}")
            val wrapper = OwnedCallback(callback, owner)
            synchronized(qtCallbacks) { qtCallbacks[callback] = wrapper }
            super.registerActivityLifecycleCallbacks(wrapper)
        }
        OvtQtResume.qtDelegateCreated()
    }

    override fun unregisterActivityLifecycleCallbacks(callback: ActivityLifecycleCallbacks) {
        val wrapper = synchronized(qtCallbacks) { qtCallbacks.remove(callback) }
        super.unregisterActivityLifecycleCallbacks(wrapper ?: callback)
    }

    /**
     * Forwards to Qt's [callback]; after the destroy of [owner] it unregisters itself (the dispatch iterates a copy of
     * the list). The owner is held weakly: the wrapper must not keep it either.
     */
    private inner class OwnedCallback(
        private val callback: ActivityLifecycleCallbacks,
        owner: Activity?,
    ) : ActivityLifecycleCallbacks {
        private val owner = WeakReference(owner)

        override fun onActivityCreated(
            activity: Activity,
            savedInstanceState: Bundle?,
        ) = callback.onActivityCreated(activity, savedInstanceState)

        override fun onActivityStarted(activity: Activity) = callback.onActivityStarted(activity)

        override fun onActivityResumed(activity: Activity) = callback.onActivityResumed(activity)

        override fun onActivityPaused(activity: Activity) = callback.onActivityPaused(activity)

        override fun onActivityStopped(activity: Activity) = callback.onActivityStopped(activity)

        override fun onActivitySaveInstanceState(
            activity: Activity,
            outState: Bundle,
        ) = callback.onActivitySaveInstanceState(activity, outState)

        override fun onActivityDestroyed(activity: Activity) {
            callback.onActivityDestroyed(activity)
            if (activity === owner.get()) unregisterActivityLifecycleCallbacks(callback)
        }
    }
}
