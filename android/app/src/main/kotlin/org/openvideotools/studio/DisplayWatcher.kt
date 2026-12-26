// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.content.Context
import android.hardware.display.DisplayManager
import android.os.Handler
import android.os.Looper
import android.util.Log

/**
 * Chapter 13 §13.4.7 "External displays" (WI-0.054): tells [onChanged] when the display the window is on changes
 * (an HDR mode switched on or off, a new mode or density), so that [DisplayCaps] is re-read and
 * `DisplayTarget.hdr_capable`/`headroom` follow. A move of the window to another display arrives as
 * `onConfigurationChanged`; the display it lands on is then the one this watches, because [currentDisplayId] is read on
 * every event. Events of other displays (a monitor that is plugged in but not showing the window) are ignored.
 * Register while started: [start] in `onStart`, [stop] in `onStop`. UI thread only.
 */
internal class DisplayWatcher(
    context: Context,
    private val currentDisplayId: () -> Int,
    private val onChanged: () -> Unit,
) : DisplayManager.DisplayListener {
    private val manager = context.getSystemService(DisplayManager::class.java)
    private var registered = false

    fun start() {
        if (registered || manager == null) return
        manager.registerDisplayListener(this, Handler(Looper.getMainLooper()))
        registered = true
    }

    fun stop() {
        if (!registered) return
        manager?.unregisterDisplayListener(this)
        registered = false
    }

    override fun onDisplayAdded(displayId: Int) {
        Log.i(MainActivity.TAG, "OVT: display $displayId added")
    }

    override fun onDisplayRemoved(displayId: Int) {
        Log.i(MainActivity.TAG, "OVT: display $displayId removed")
    }

    override fun onDisplayChanged(displayId: Int) {
        if (displayId == currentDisplayId()) onChanged()
    }
}
