// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.content.Context
import android.util.Log
import androidx.test.core.app.ApplicationProvider
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Assume.assumeTrue
import org.junit.Test
import org.junit.runner.RunWith

/**
 * WI-0.053 acceptance test 1 on a device: the sibling package `<appId>.codecpack` (the test-only `:codecpackstub` APK,
 * installed by `tools/android/codecpack_at1.sh`) is either signed with the app's key (`-e ovt.expect same`: the stub
 * must be in `ovt_plugins_list`) or with another key (`-e ovt.expect different`: `ANA-PLG-0003` is reported, the
 * pack's directory is not on the search path, and the stub is not listed). Without the argument the test is skipped,
 * and a skip is not a pass: the script requires the `OVT_AT1 <expect> PASS` logcat line this test prints at the end.
 */
@RunWith(AndroidJUnit4::class)
class CodecPackSiblingInstrumentedTest {
    private val context: Context = ApplicationProvider.getApplicationContext()

    @Test
    fun siblingPackageFollowsTheSignatureRule() {
        val expect = InstrumentationRegistry.getArguments().getString("ovt.expect")
        assumeTrue("no -e ovt.expect same|different given", expect == "same" || expect == "different")
        PluginStore.setAllowUserPlugins(context, false)

        val scan = PluginStore.forContext(context).scanAndRegister(OvtNative::addPluginPath)
        val packDirs = scan.dirs.filter { it.contains("codecpack") }
        val list = OvtNative.pluginsList()
        assertNotNull("ovt_plugins_list failed", list)
        val listed = String(list!!, Charsets.ISO_8859_1).contains("stub")

        if (expect == "same") {
            assertEquals(emptyList<PluginDiagnostic>(), scan.diagnostics)
            assertEquals("the pack's directory is on the search path", 1, packDirs.size)
            assertTrue("stub listed by ovt_plugins_list", listed)
        } else {
            assertEquals(listOf("ANA-PLG-0003"), scan.diagnostics.map { it.code })
            assertTrue("nothing of the pack is on the search path", packDirs.isEmpty())
            assertFalse("stub must not be listed", listed)
        }
        Log.i("OVT_AT1", "$expect PASS")
    }
}
