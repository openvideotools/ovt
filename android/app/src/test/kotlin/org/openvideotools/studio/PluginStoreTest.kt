// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import java.io.File
import java.nio.file.Files

/** Host tests of the search order, signature rule and W^X copy of [PluginStore] (WI-0.053), on a fake environment. */
class PluginStoreTest {
    private lateinit var root: File

    private class FakeEnv(
        override val nativeLibraryDir: String,
        override val userPluginsDir: File,
        override val codeCacheDir: File,
        override var allowUserPlugins: Boolean,
    ) : PluginEnvironment {
        val installed = HashMap<String, String>() // package -> nativeLibraryDir
        val sameKey = HashSet<String>()
        val foreignFiles = HashSet<String>() // file names not owned by the app
        val logs = ArrayList<String>()

        override fun nativeLibraryDirOf(packageName: String) = installed[packageName]

        override fun signaturesMatch(packageName: String) = packageName in sameKey

        override fun isOwnedByApp(file: File) = file.name !in foreignFiles

        override fun log(
            priority: Int,
            message: String,
        ) {
            logs += message
        }
    }

    private lateinit var env: FakeEnv
    private val pack = "org.openvideotools.studio.codecpack"

    @Before
    fun setUp() {
        root = Files.createTempDirectory("pluginstore").toFile()
        val files = File(root, "files/plugins").apply { mkdirs() }
        val cache = File(root, "code_cache").apply { mkdirs() }
        env = FakeEnv("/data/app/lib", files, cache, allowUserPlugins = false)
    }

    @After
    fun tearDown() {
        root.walkBottomUp().forEach {
            it.setWritable(true)
            it.delete()
        }
    }

    private fun store() = PluginStore(env, listOf(pack), HashSet())

    private fun userPlugin(name: String) = File(env.userPluginsDir, name).apply { writeText("not really an ELF") }

    @Test
    fun appLibraryDirComesFirstThenMatchingCodecPack() {
        env.installed[pack] = "/data/app/pack/lib"
        env.sameKey += pack
        val scan = store().scan()
        assertEquals(listOf("/data/app/lib", "/data/app/pack/lib"), scan.dirs)
        assertTrue(scan.diagnostics.isEmpty())
    }

    @Test
    fun codecPackWithOtherKeyIsRejectedWithAnaPlg0003() {
        env.installed[pack] = "/data/app/pack/lib"
        val scan = store().scan()
        assertEquals(listOf("/data/app/lib"), scan.dirs)
        assertEquals(listOf("ANA-PLG-0003"), scan.diagnostics.map { it.code })
        assertTrue(scan.diagnostics[0].message.contains(pack))
    }

    @Test
    fun notInstalledCodecPackIsSilentlySkipped() {
        val scan = store().scan()
        assertEquals(listOf("/data/app/lib"), scan.dirs)
        assertTrue(scan.diagnostics.isEmpty())
    }

    @Test
    fun userPluginIsNotStagedWhileToggleIsOff() {
        userPlugin("libovt_plugin_user.so")
        val scan = store().scan()
        assertEquals(listOf("/data/app/lib"), scan.dirs)
        assertFalse(File(env.codeCacheDir, "plugins/libovt_plugin_user.so").exists())
    }

    @Test
    fun userPluginIsCopiedReadOnlyWhileToggleIsOn() {
        userPlugin("libovt_plugin_user.so")
        userPlugin("readme.txt")
        env.allowUserPlugins = true
        val scan = store().scan()
        val staging = File(env.codeCacheDir, "plugins")
        assertEquals(listOf("/data/app/lib", staging.path), scan.dirs)
        val copy = File(staging, "libovt_plugin_user.so")
        assertTrue(copy.isFile)
        assertFalse("never writable while mapped", copy.canWrite())
        assertTrue(copy.canExecute())
        assertEquals("only .so files are staged", listOf("libovt_plugin_user.so"), staging.list()!!.toList())
    }

    @Test
    fun foreignOwnedUserPluginIsSkipped() {
        userPlugin("libovt_plugin_user.so")
        env.foreignFiles += "libovt_plugin_user.so"
        env.allowUserPlugins = true
        assertEquals(listOf("/data/app/lib"), store().scan().dirs)
    }

    @Test
    fun switchingTheToggleOffRemovesTheStagedCopy() {
        userPlugin("libovt_plugin_user.so")
        env.allowUserPlugins = true
        store().scan()
        env.allowUserPlugins = false
        store().scan()
        assertFalse(File(env.codeCacheDir, "plugins/libovt_plugin_user.so").exists())
    }

    @Test
    fun scanAndRegisterAddsADirectoryOnlyOncePerProcess() {
        val shared = HashSet<String>()
        val added = ArrayList<String>()
        PluginStore(env, listOf(pack), shared).scanAndRegister { added += it }
        PluginStore(env, listOf(pack), shared).scanAndRegister { added += it }
        assertEquals(listOf("/data/app/lib"), added)
    }

    @Test
    fun scanAndRegisterAddsEveryDirectoryInOrder() {
        env.installed[pack] = "/data/app/pack/lib"
        env.sameKey += pack
        val added = ArrayList<String>()
        store().scanAndRegister { added += it }
        assertEquals(listOf("/data/app/lib", "/data/app/pack/lib"), added)
    }
}
