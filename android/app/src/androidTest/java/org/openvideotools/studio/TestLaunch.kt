// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.app.Instrumentation
import android.content.Context
import android.content.Intent
import android.os.SystemClock
import android.view.MotionEvent
import androidx.test.core.app.ActivityScenario
import androidx.test.platform.app.InstrumentationRegistry

/**
 * How the instrumented tests start MainActivity (WI-A.460): every launch names its layout. Below 1200 dp users get
 * the player layout (§11.5.8) by default; the tests written for the panel layout (§11.5.2) ask for [PANELS], and new
 * tests of what users see ask for [PLAYER]. MainActivity reads the extra only in a debuggable build, and the intent
 * survives recreation.
 */
internal object TestLaunch {
    const val PANELS = "panels"
    const val PLAYER = "player"

    /** `Intent(context, MainActivity::class.java)` in [layout]. */
    fun mainActivity(
        context: Context,
        layout: String = PANELS,
    ): Intent = pin(Intent(context, MainActivity::class.java), layout)

    /** [intent] (a launcher, VIEW or SEND intent for MainActivity) in [layout]. */
    fun pin(
        intent: Intent,
        layout: String = PANELS,
    ): Intent = intent.putExtra(MainActivity.EXTRA_LAYOUT_FOR_TEST, layout)

    /** `ActivityScenario.launch(MainActivity::class.java)` in [layout]. */
    fun scenario(layout: String = PANELS): ActivityScenario<MainActivity> =
        ActivityScenario.launch(mainActivity(InstrumentationRegistry.getInstrumentation().targetContext, layout))

    /** A one-finger tap at the centre of [activity]'s window, through the input pipeline (the player's tap). */
    fun tapCentre(
        instrumentation: Instrumentation,
        activity: MainActivity,
    ) {
        val view = activity.window.decorView
        val location = IntArray(2)
        var width = 0
        var height = 0
        instrumentation.runOnMainSync {
            view.getLocationOnScreen(location)
            width = view.width
            height = view.height
        }
        tap(instrumentation, activity, location[0] + width / 2f, location[1] + height / 2f)
    }

    /**
     * A one-finger tap at ([x], [y]) in screen pixels, into [activity]'s window. First waits until that window has the
     * input focus, closing Android's 16 KB "App Compatibility" dialog (#1390) on the way: that system window takes
     * every touch while it shows, and Instrumentation.sendPointerSync, which may only reach the test's own windows,
     * then fails ("Targeted input event injection ... was not directed at a window owned by uid", Fold round 3 of
     * WI-A.460).
     */
    fun tap(
        instrumentation: Instrumentation,
        activity: MainActivity,
        x: Float,
        y: Float,
    ) {
        KeyInjector(instrumentation).awaitFocus(activity)
        val down = SystemClock.uptimeMillis()
        instrumentation.sendPointerSync(MotionEvent.obtain(down, down, MotionEvent.ACTION_DOWN, x, y, 0))
        instrumentation.sendPointerSync(MotionEvent.obtain(down, down + TAP_MS, MotionEvent.ACTION_UP, x, y, 0))
    }

    /** The player layout applies below this width (§11.5.2). */
    const val PLAYER_MAX_DP = 1200
    private const val TAP_MS = 60L
}
