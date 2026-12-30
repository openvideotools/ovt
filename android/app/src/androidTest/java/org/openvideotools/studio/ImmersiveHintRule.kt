// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.Manifest
import android.os.Build
import android.os.ParcelFileDescriptor
import android.provider.Settings
import android.util.Log
import androidx.annotation.RequiresApi
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.rules.TestRule
import org.junit.runner.Description
import org.junit.runners.model.Statement

/**
 * Keeps Android's one-time "Viewing full screen" hint out of a test, and leaves the device as it found it.
 *
 * The first time an app hides the system bars (the player with a file and its controls hidden, WI-A.460b) System UI
 * shows that hint in a focusable window of its own until the user taps "Got it". It takes the key focus, so injected
 * keys go to it (HardwareKeysTest's Escape on the Fold, round 3), and the Activity loses its window focus, which
 * [KeyInjector.awaitFocus] and [TestLaunch.tap] wait for. "Got it" stores `immersive_mode_confirmations=confirmed` in
 * the secure settings for good, and the hint never shows again on that device.
 *
 * The rule sets that same value for the test only and afterwards puts back exactly what was there: the same text
 * (also an empty one, as the Fold and the emulator hold), or no entry at all if there was none. System UI watches the
 * setting and hides a hint that is showing when it changes. Nothing is changed when the value is already "confirmed",
 * and nothing below Android 10 (no shell permission identity to write with; the device runs are on 16 and 17). If the
 * test process dies between the two steps the value stays; the rule logs both steps (tag OVT) so a run's log says so.
 */
class ImmersiveHintRule : TestRule {
    override fun apply(
        base: Statement,
        description: Description,
    ): Statement =
        object : Statement() {
            override fun evaluate() {
                if (Build.VERSION.SDK_INT < Build.VERSION_CODES.Q) {
                    base.evaluate()
                    return
                }
                // `settings get` prints "null" for no entry and the text itself otherwise, "" included.
                val printed = shell("settings get secure $SETTING").removeSuffix("\n")
                val before: String? = if (printed == "null") null else printed
                if (before == CONFIRMED) {
                    base.evaluate()
                    return
                }
                Log.i(TAG, "OVT-TEST: $SETTING was ${shown(before)}, '$CONFIRMED' for ${description.methodName}")
                write(CONFIRMED)
                try {
                    base.evaluate()
                } finally {
                    write(before)
                    Log.i(TAG, "OVT-TEST: $SETTING back to ${shown(before)}")
                }
            }
        }

    private fun shown(value: String?): String = if (value == null) "no entry" else "'$value'"

    /** [value] into the setting, or its entry deleted for null, with the shell's WRITE_SECURE_SETTINGS. */
    @RequiresApi(Build.VERSION_CODES.Q)
    private fun write(value: String?) {
        if (value == null) {
            shell("settings delete secure $SETTING")
            return
        }
        val instrumentation = InstrumentationRegistry.getInstrumentation()
        val automation = instrumentation.uiAutomation
        automation.adoptShellPermissionIdentity(Manifest.permission.WRITE_SECURE_SETTINGS)
        try {
            check(Settings.Secure.putString(instrumentation.targetContext.contentResolver, SETTING, value)) {
                "could not write $SETTING"
            }
        } finally {
            automation.dropShellPermissionIdentity()
        }
    }

    private fun shell(command: String): String {
        val output = InstrumentationRegistry.getInstrumentation().uiAutomation.executeShellCommand(command)
        return ParcelFileDescriptor.AutoCloseInputStream(output).use { it.readBytes().toString(Charsets.UTF_8) }
    }

    private companion object {
        const val SETTING = "immersive_mode_confirmations"
        const val CONFIRMED = "confirmed"
        const val TAG = "OVT"
    }
}
