// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.content.Context
import androidx.test.core.app.ApplicationProvider
import androidx.test.ext.junit.runners.AndroidJUnit4
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Assume.assumeTrue
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File

/**
 * Emulator tests of WI-0.053 (`./gradlew :app:connectedFossDebugAndroidTest -Povt.codecPack=true -Povt.codecPackStub=true`).
 *
 * Acceptance test 2 runs as is: a copy of the stub `libovt_plugin_stub.so` (taken from the codec pack's library
 * directory) goes into `filesDir/plugins`; with the toggle off it must not show up in `ovt_plugins_list`, with it on it
 * must. Acceptance test 1 needs two codec pack APKs installed by hand (one signed with the app's key, one with
 * another) and is recorded in `docs/acceptance/wi/WI-0.053.md`; its signature decision is covered on a fake
 * environment by `PluginStoreTest`.
 */
@RunWith(AndroidJUnit4::class)
class PluginStoreInstrumentedTest {
    private val context: Context = ApplicationProvider.getApplicationContext()

    @After
    fun cleanUp() {
        PluginStore.setAllowUserPlugins(context, false)
        File(context.filesDir, "plugins").deleteRecursively()
    }

    private fun stubSource(): File? {
        val store = PluginStore.forContext(context)
        val candidates = store.scan().dirs.map { File(it, "libovt_plugin_stub.so") }
        return candidates.firstOrNull { it.isFile }
    }

    private fun listedIds(): String = String(OvtNative.pluginsList() ?: ByteArray(0), Charsets.ISO_8859_1)

    @Test
    fun userPluginLoadsOnlyWhileToggleIsOn() {
        val stub = stubSource()
        assumeTrue("codec pack stub not installed (build with -Povt.codecPackStub=true)", stub != null)
        val userDir = File(context.filesDir, "plugins").apply { mkdirs() }
        val copy = File(userDir, "libovt_plugin_stub.so")
        stub!!.copyTo(copy, overwrite = true)

        PluginStore.setAllowUserPlugins(context, false)
        val off = PluginStore.forContext(context).scan()
        assertFalse(off.dirs.any { it.endsWith("/code_cache/plugins") })

        PluginStore.setAllowUserPlugins(context, true)
        val on = PluginStore.forContext(context).scanAndRegister(OvtNative::addPluginPath)
        val staged = File(context.codeCacheDir, "plugins/libovt_plugin_stub.so")
        assertTrue(staged.isFile)
        assertFalse(staged.canWrite())
        assertTrue(on.dirs.contains(File(context.codeCacheDir, "plugins").path))
        val list = OvtNative.pluginsList()
        assertNotNull(list)
        assertTrue("stub listed with the toggle on", listedIds().contains("stub"))
        assertEquals(emptyList<PluginDiagnostic>(), on.diagnostics)
    }
}
