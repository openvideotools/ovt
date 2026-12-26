// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

/**
 * Issue #1687 test seam natives (qt_view_android.cpp), registered from libovt_studio's main(): hold the Qt thread at
 * one point of the next QtView's window creation, until it is let go (5 s cap). [BEFORE_ADD_QT_WINDOW]: when the
 * embedded window gets its platform window, just before Qt calls QtView.addQtWindow; the Activity's onDestroy lets it
 * go. [BEFORE_CHILD]: in createRootWindow, before the embedded window exists; the test lets it go. Tests only;
 * nothing happens unless a test arms it.
 */
object QtViewNative {
    @JvmStatic
    external fun holdNextWindowForTest(at: Int)

    /** One of [IDLE], [ARMED], [HELD], [HELD_BEFORE_CHILD], [RELEASED] and [CAP_RELEASED]. */
    @JvmStatic
    external fun windowSeamStateForTest(): Int

    @JvmStatic
    external fun releaseWindowForTest()

    const val IDLE = 0
    const val ARMED = 1
    const val HELD = 2
    const val RELEASED = 3
    const val CAP_RELEASED = 4
    const val HELD_BEFORE_CHILD = 5

    const val BEFORE_ADD_QT_WINDOW = 1
    const val BEFORE_CHILD = 2
}
