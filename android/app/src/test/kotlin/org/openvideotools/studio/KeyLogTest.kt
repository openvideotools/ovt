// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.view.KeyCharacterMap
import android.view.KeyEvent
import org.junit.Assert.assertEquals
import org.junit.Test

/** The debug key log names the code only of a key that types nothing (#1366, Reviewer D on #1472). */
class KeyLogTest {
    @Test
    fun keysThatTypeACharacterAreNotSpelledOut() {
        assertEquals("printable key", KeyLog.describe(KeyEvent.KEYCODE_A, 'a'.code, metaState = 0))
        // "?" is Shift+/.
        val shift = KeyEvent.META_SHIFT_ON or KeyEvent.META_SHIFT_LEFT_ON
        assertEquals("printable key", KeyLog.describe(KeyEvent.KEYCODE_SLASH, '?'.code, metaState = shift))
        // AltGr+Q types "@" on a German keyboard: Alt is held, but the key still types.
        val altGr = KeyEvent.META_ALT_ON or KeyEvent.META_ALT_RIGHT_ON
        assertEquals("printable key", KeyLog.describe(KeyEvent.KEYCODE_Q, '@'.code, metaState = altGr))
        // A dead key (´ before a vowel) types a combining accent.
        val deadAcute = KeyCharacterMap.COMBINING_ACCENT or 0x0301
        assertEquals("printable key", KeyLog.describe(KeyEvent.KEYCODE_EQUALS, deadAcute, metaState = 0))
    }

    @Test
    fun keysThatTypeNothingKeepTheirCode() {
        assertEquals("code=111 meta=0x0", KeyLog.describe(KeyEvent.KEYCODE_ESCAPE, 0, metaState = 0))
        // Ctrl+O types nothing in the key character map.
        assertEquals("code=43 meta=0x1000", KeyLog.describe(KeyEvent.KEYCODE_O, 0, metaState = KeyEvent.META_CTRL_ON))
        assertEquals("code=21 meta=0x1", KeyLog.describe(KeyEvent.KEYCODE_DPAD_LEFT, 0, metaState = KeyEvent.META_SHIFT_ON))
    }
}
