// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.view.KeyEvent
import org.junit.Assert.assertEquals
import org.junit.Test

/** The debug key log names the code only of non-printing keys and of Ctrl, Alt or Meta chords (#1366). */
class KeyLogTest {
    @Test
    fun printableKeysAreNotSpelledOut() {
        assertEquals("printable key", KeyLog.describe(KeyEvent.KEYCODE_A, printing = true, metaState = 0))
        // "?" is Shift+/: Shift alone is not a chord.
        val shift = KeyEvent.META_SHIFT_ON or KeyEvent.META_SHIFT_LEFT_ON
        assertEquals("printable key", KeyLog.describe(KeyEvent.KEYCODE_SLASH, printing = true, metaState = shift))
    }

    @Test
    fun nonPrintingKeysAndChordsKeepTheirCode() {
        assertEquals("code=111 meta=0x0", KeyLog.describe(KeyEvent.KEYCODE_ESCAPE, printing = false, metaState = 0))
        assertEquals(
            "code=43 meta=0x1000",
            KeyLog.describe(KeyEvent.KEYCODE_O, printing = true, metaState = KeyEvent.META_CTRL_ON),
        )
        assertEquals(
            "code=29 meta=0x2",
            KeyLog.describe(KeyEvent.KEYCODE_A, printing = true, metaState = KeyEvent.META_ALT_ON),
        )
        assertEquals(
            "code=29 meta=0x10000",
            KeyLog.describe(KeyEvent.KEYCODE_A, printing = true, metaState = KeyEvent.META_META_ON),
        )
    }
}
