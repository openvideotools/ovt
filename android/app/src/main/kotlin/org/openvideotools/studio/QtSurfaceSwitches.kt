// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

/**
 * How OvtQtSurface treats Qt's first window surface (#1386). The two intent extras exist only for the emulator test of
 * tools/android/smoke.sh (step 2c), which withholds the first surface and switches the hand-over off: a build that is
 * not debuggable ignores them, so a release APK always recovers and never withholds.
 */
internal data class QtSurfaceSwitches(
    val recover: Boolean,
    val dropFirstForTest: Boolean,
) {
    companion object {
        const val EXTRA_DROP_FIRST_SURFACE = "ovt_drop_first_qt_surface"
        const val EXTRA_NO_SURFACE_RECOVERY = "ovt_no_qt_surface_recovery"

        /** [extra] reads a boolean intent extra (false when absent). */
        fun from(
            debuggable: Boolean,
            extra: (String) -> Boolean,
        ): QtSurfaceSwitches =
            if (!debuggable) {
                QtSurfaceSwitches(recover = true, dropFirstForTest = false)
            } else {
                QtSurfaceSwitches(
                    recover = !extra(EXTRA_NO_SURFACE_RECOVERY),
                    dropFirstForTest = extra(EXTRA_DROP_FIRST_SURFACE),
                )
            }
    }
}
