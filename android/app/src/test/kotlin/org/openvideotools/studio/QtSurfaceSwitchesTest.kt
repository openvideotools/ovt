// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import org.junit.Assert.assertEquals
import org.junit.Test

/** The test-only extras of the #1386 surface hand-over act in debuggable builds only (Reviewer D, S1 on #1412). */
class QtSurfaceSwitchesTest {
    private val bothSet: (String) -> Boolean = { true }
    private val noneSet: (String) -> Boolean = { false }

    @Test
    fun aReleaseBuildIgnoresBothExtras() {
        assertEquals(QtSurfaceSwitches(recover = true, dropFirstForTest = false), QtSurfaceSwitches.from(false, bothSet))
        assertEquals(QtSurfaceSwitches(recover = true, dropFirstForTest = false), QtSurfaceSwitches.from(false, noneSet))
    }

    @Test
    fun aDebuggableBuildFollowsThem() {
        assertEquals(QtSurfaceSwitches(recover = true, dropFirstForTest = false), QtSurfaceSwitches.from(true, noneSet))
        assertEquals(QtSurfaceSwitches(recover = false, dropFirstForTest = true), QtSurfaceSwitches.from(true, bothSet))
        val dropOnly: (String) -> Boolean = { it == QtSurfaceSwitches.EXTRA_DROP_FIRST_SURFACE }
        assertEquals(QtSurfaceSwitches(recover = true, dropFirstForTest = true), QtSurfaceSwitches.from(true, dropOnly))
    }
}
