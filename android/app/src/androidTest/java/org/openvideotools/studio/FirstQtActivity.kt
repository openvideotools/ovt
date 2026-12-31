// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.app.Activity
import android.content.Intent
import android.util.Log
import androidx.test.platform.app.InstrumentationRegistry
import androidx.test.runner.lifecycle.ActivityLifecycleMonitorRegistry
import androidx.test.runner.lifecycle.Stage
import org.qtproject.qt.android.OvtQtResume

/**
 * The one MainActivity a leak check must leave out (#1646, #1622): the Activity Qt started with. Qt 6.8.3 builds
 * its QtClipboardManager once, at the platform plugin's start, from QtAndroidPrivate::context(), which is that
 * Activity; the manager's primary-clip listener (a binder stub, a JNI global reference) keeps it, through
 * ClipboardManager.mContext, for the life of the process. It is one Activity per process and does not grow.
 *
 * [ensureClosed] makes sure that Activity exists and is closed before a test watches anything: when Qt has not
 * started in this process yet, it starts MainActivity, waits until its QML root is ready, finishes it and waits until
 * it is destroyed; when an earlier test started Qt, that test's first MainActivity is the one. A leak check then
 * requires every other destroyed MainActivity to be collected, and at most this one old instance besides the
 * current one to be alive ([isFirst] tells them apart). Shared by every test that checks for retained
 * Activities (ActivityReleaseTest; #854's tests can call it too).
 */
internal object FirstQtActivity {
    private const val TAG = "OVT"
    private const val TIMEOUT_MS = 60_000L // the first QML load on a cold emulator

    /** The Activity Qt started with, weakly, once [ensureClosed] ran (null if it is already collected). */
    val activity: Activity?
        get() = OvtApplication.qtStartActivity?.get()

    /** Whether [candidate] is the Activity Qt started with. */
    fun isFirst(candidate: Activity): Boolean = OvtApplication.qtStartActivity?.get() === candidate

    fun ensureClosed() {
        val instrumentation = InstrumentationRegistry.getInstrumentation()
        val opensIt = OvtApplication.qtStartActivity == null
        if (opensIt) {
            // C's condition 1: the warm-up really opens the process's first MainActivity, the one Qt starts with.
            check(!OvtQtResume.isQtStarted()) { "Qt started in this process before any Qt lifecycle callback" }
            val context = instrumentation.targetContext
            context.startActivity(
                TestLaunch
                    .mainActivity(context)
                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK),
            )
            waitUntil("the first MainActivity has a ready QML root") {
                onMain(instrumentation) { resumed()?.let { it.isShellReady && it.qtStarted } ?: false }
            }
            onMain(instrumentation) {
                val opened = resumed()
                check(opened != null && OvtApplication.qtStartActivity?.get() === opened) {
                    "the warm-up's MainActivity is not the Activity Qt started with"
                }
                opened.finish()
            }
        }
        // An earlier test may have left it open.
        onMain(instrumentation) { activity?.takeUnless { it.isFinishing }?.finish() }
        waitUntil("the Activity Qt started with is destroyed") {
            onMain(instrumentation) { (OvtApplication.qtStartActivity?.get()?.isDestroyed) ?: true }
        }
        Log.i(TAG, "OVT: first Qt activity closed, opened here=$opensIt still reachable=${OvtApplication.qtStartActivity?.get() != null}")
    }

    private fun resumed(): MainActivity? =
        ActivityLifecycleMonitorRegistry
            .getInstance()
            .getActivitiesInStage(Stage.RESUMED)
            .filterIsInstance<MainActivity>()
            .firstOrNull()

    private fun <T> onMain(
        instrumentation: android.app.Instrumentation,
        block: () -> T,
    ): T {
        var result: Result<T>? = null
        instrumentation.runOnMainSync { result = runCatching(block) }
        return result!!.getOrThrow()
    }

    private fun waitUntil(
        what: String,
        condition: () -> Boolean,
    ) {
        val deadline = System.nanoTime() + TIMEOUT_MS * 1_000_000L
        while (!condition()) {
            check(System.nanoTime() < deadline) { "timed out waiting until $what" }
            Thread.sleep(20L)
        }
    }
}
