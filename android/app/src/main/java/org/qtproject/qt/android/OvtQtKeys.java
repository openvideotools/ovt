// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.qtproject.qt.android;

import android.view.KeyCharacterMap;
import android.view.KeyEvent;

/**
 * Hands hardware-keyboard keys to Qt 6.8 for a QtQuickView (issue #1366).
 *
 * <p>OVT code, not Qt's: it lives in Qt's Java package only because QtInputDelegate's key natives are package-private.
 * In Qt 6.8.3 only QtActivity forwards keys (QtActivityDelegate calls QtInputDelegate.onKeyDown/onKeyUp); with
 * QtQuickView embedded in our own Activity nothing does, so Escape, the Keymap's shortcuts and frame stepping never
 * reached QML. MainActivity calls {@link #keyDown} and {@link #keyUp} from its onKeyDown/onKeyUp, which run only for
 * keys no focused view took (Qt's own text field, with its input connection, still gets its keys first). The
 * character is computed as QtInputDelegate.onKeyDown does, dead keys included. Re-check on every Qt version change:
 * the build fails here if Qt renames these natives.
 */
public final class OvtQtKeys {
    private static int lastChar = 0;

    private OvtQtKeys() {}

    /**
     * Whether {@code keyCode} goes to Qt. System keys stay with Android: Back (OnBackPressedDispatcher, #1252),
     * volume, media, Home, power and the like.
     */
    public static boolean forQt(int keyCode, KeyEvent event) {
        return keyCode != KeyEvent.KEYCODE_UNKNOWN && !event.isSystem();
    }

    /** Call on the UI thread, once Qt has started. */
    public static void keyDown(int keyCode, KeyEvent event) {
        int c = event.getUnicodeChar(event.getMetaState());
        final int typed = c;
        if ((c & KeyCharacterMap.COMBINING_ACCENT) != 0)
            c = KeyEvent.getDeadChar(lastChar, c & KeyCharacterMap.COMBINING_ACCENT_MASK);
        lastChar = typed;
        QtInputDelegate.keyDown(keyCode, c, event.getMetaState(), event.getRepeatCount() > 0);
    }

    /** Call on the UI thread, once Qt has started. */
    public static void keyUp(int keyCode, KeyEvent event) {
        QtInputDelegate.keyUp(keyCode, event.getUnicodeChar(), event.getMetaState(), event.getRepeatCount() > 0);
    }
}
