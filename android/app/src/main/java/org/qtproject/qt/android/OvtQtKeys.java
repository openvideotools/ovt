// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.qtproject.qt.android;

import android.util.SparseIntArray;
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
 * character is computed as QtInputDelegate.onKeyDown does, dead keys included. A symbol typed with Shift ("?" from
 * Shift+/) goes to {@link #symbolKey} instead (key_input.cpp): Qt's plugin would report it as Shift+Key_Slash, which
 * no "?" shortcut matches. Re-check on every Qt version change: the build fails here if Qt renames these natives.
 */
public final class OvtQtKeys {
    private static int lastChar = 0;
    /** Key codes whose press went to {@link #symbolKey}, with the symbol, so that the release goes there too. */
    private static final SparseIntArray symbolsDown = new SparseIntArray();

    /** Registered by libovt_studio's main() (key_input.cpp). */
    static native void symbolKey(boolean press, int symbol, int metaState, boolean autoRepeat);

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
        int c = charOf(event, keyCode, event.getMetaState());
        final int typed = c;
        if ((c & KeyCharacterMap.COMBINING_ACCENT) != 0)
            c = KeyEvent.getDeadChar(lastChar, c & KeyCharacterMap.COMBINING_ACCENT_MASK);
        lastChar = typed;
        final boolean repeat = event.getRepeatCount() > 0;
        if (isShiftedSymbol(event, c)) {
            symbolsDown.put(keyCode, c);
            symbolKey(true, c, event.getMetaState(), repeat);
            return;
        }
        QtInputDelegate.keyDown(keyCode, c, event.getMetaState(), repeat);
    }

    /** Call on the UI thread, once Qt has started. */
    public static void keyUp(int keyCode, KeyEvent event) {
        final int symbol = symbolsDown.get(keyCode, 0);
        if (symbol != 0) {
            symbolsDown.delete(keyCode);
            symbolKey(false, symbol, event.getMetaState(), event.getRepeatCount() > 0);
            return;
        }
        QtInputDelegate.keyUp(keyCode, event.getUnicodeChar(), event.getMetaState(), event.getRepeatCount() > 0);
    }

    /**
     * The character of a key, from its device's key map, else from the virtual keyboard's: an event of a device with
     * no character map of its own (id 0, as Instrumentation and some injectors send) has none.
     */
    private static int charOf(KeyEvent event, int keyCode, int metaState) {
        final int c = event.getUnicodeChar(metaState);
        if (c != 0 || event.getDeviceId() == KeyCharacterMap.VIRTUAL_KEYBOARD)
            return c;
        return KeyCharacterMap.load(KeyCharacterMap.VIRTUAL_KEYBOARD).get(keyCode, metaState);
    }

    /** A character other than a letter that Shift made from another one ("?" from "/", "!" from "1"). */
    private static boolean isShiftedSymbol(KeyEvent event, int c) {
        if (c == 0 || (c & KeyCharacterMap.COMBINING_ACCENT) != 0 || !event.isShiftPressed() || Character.isLetter(c))
            return false;
        final int unshifted = charOf(event, event.getKeyCode(), event.getMetaState() & ~KeyEvent.META_SHIFT_MASK);
        return unshifted != 0 && unshifted != c;
    }
}
