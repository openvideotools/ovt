// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

/**
 * What the debug key log may say about a key (#1366, Reviewer D on #1472): the code of a key that types nothing in its
 * current meta state (Escape, arrows, F-keys, modifiers, Ctrl+O), so the routing can be read; for a key that types a
 * character only "printable key", so the log never spells out typed text. The test is what the key types, not which
 * modifiers are held: AltGr+Q types "@" on a German keyboard, and a dead key types a combining accent.
 *
 * [unicodeChar] is KeyEvent.getUnicodeChar(metaState): 0 when the key types nothing, the character otherwise, with
 * KeyCharacterMap.COMBINING_ACCENT set for a dead key.
 */
object KeyLog {
    fun codeIsLoggable(unicodeChar: Int): Boolean = unicodeChar == 0

    fun describe(
        keyCode: Int,
        unicodeChar: Int,
        metaState: Int,
    ): String =
        if (codeIsLoggable(unicodeChar)) {
            "code=$keyCode meta=0x${Integer.toHexString(metaState)}"
        } else {
            "printable key"
        }
}
