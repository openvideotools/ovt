// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.view.KeyEvent

/**
 * What the debug key log may say about a key (#1366, Reviewer D on #1472): the code of a key that types nothing (Escape,
 * arrows, F-keys, modifiers) or of a chord with Ctrl, Alt or Meta, so the routing can be read; for a key that types a
 * character only "printable key", so the log never spells out typed text. Shift alone does not make a chord ("?" is
 * Shift+/).
 */
object KeyLog {
    private const val CHORD_META = KeyEvent.META_CTRL_ON or KeyEvent.META_ALT_ON or KeyEvent.META_META_ON

    fun codeIsLoggable(
        printing: Boolean,
        metaState: Int,
    ): Boolean = !printing || metaState and CHORD_META != 0

    fun describe(
        keyCode: Int,
        printing: Boolean,
        metaState: Int,
    ): String =
        if (codeIsLoggable(printing, metaState)) {
            "code=$keyCode meta=0x${Integer.toHexString(metaState)}"
        } else {
            "printable key"
        }
}
