// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.content.Context
import android.os.ParcelFileDescriptor
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.json.JSONObject
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File

/**
 * Emulator test of #1624: the APK bundles the AV1 analysis plugin `libovt_plugin_aom.so`, which the installer
 * extracts to the app's `nativeLibraryDir` (chapter 13 §13.4.6 item 1a), the plugin registry loads it from there
 * once [PluginStore] has passed that directory on, and analysing an AV1 clip through the C API gives block data,
 * which is what the Picture panel's block overlays and the Analyse menu need. libaom's licence and patent texts are in
 * the app's assets (`licenses/libaom/`).
 *
 * The clip is `core/tests/data/container_stream/av1.mp4` (64x48, 8 frames), put into the test APK's assets by
 * android/app/build.gradle.kts. Run in CI by tools/android/instrumented.sh (android-emulator-smoke, x86_64);
 * locally with `./gradlew -p android :app:connectedFossDebugAndroidTest`.
 */
@RunWith(AndroidJUnit4::class)
class AnalysisPluginTest {
    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val context: Context = instrumentation.targetContext
    private var session = 0L

    @After
    fun tearDown() {
        OvtNative.close(session)
        session = 0L
    }

    private fun openClip(): Long {
        val copy = File(context.cacheDir, "analysis-plugin-test/av1.mp4")
        copy.parentFile!!.mkdirs()
        instrumentation.context.assets
            .open("av1.mp4")
            .use { input -> copy.outputStream().use { input.copyTo(it) } }
        val pfd = ParcelFileDescriptor.open(copy, ParcelFileDescriptor.MODE_READ_ONLY)
        val size = pfd.statSize
        return OvtNative.openFd(pfd.detachFd(), size, copy.name)
    }

    private fun probe(decodeIndex: Int): JSONObject {
        val json = OvtNative.analysisProbe(session, 0, decodeIndex)
        assertTrue("analysisProbe returned null", json != null)
        return JSONObject(json!!)
    }

    // libaom's licence and patent texts ship with the plugin (third_party/libaom.cmake LICENSE_FILES).
    @Test
    fun libaomNoticesAreInTheAppAssets() {
        val assets = context.assets
        val files = assets.list("licenses/libaom")?.toSet() ?: emptySet()
        assertEquals(setOf("LICENSE", "PATENTS", "x86inc-ISC.txt"), files)
        val patents = assets.open("licenses/libaom/PATENTS").bufferedReader().use { it.readLine() }
        assertEquals("Alliance for Open Media Patent License 1.0", patents?.trim())
        val license = assets.open("licenses/libaom/LICENSE").bufferedReader().use { it.readText() }
        assertTrue("libaom LICENSE is not the BSD-2-Clause text", license.contains("Redistribution and use in source and binary forms"))
    }

    @Test
    fun bundledAomPluginGivesBlockData() {
        val plugin = File(context.applicationInfo.nativeLibraryDir, "libovt_plugin_aom.so")
        assertTrue("$plugin is not in the APK's native libraries", plugin.isFile)

        val scan = PluginStore.forContext(context).scanAndRegister(OvtNative::addPluginPath)
        assertTrue(scan.dirs.contains(context.applicationInfo.nativeLibraryDir))
        val listed = String(OvtNative.pluginsList() ?: ByteArray(0), Charsets.ISO_8859_1)
        assertTrue("aom is not in ovt_plugins_list", listed.contains("aom"))

        session = openClip()
        assertNotEquals("the AV1 clip did not open (logcat tag OVT)", 0L, session)
        // The key frame and the last (inter) frame of the clip.
        for (decodeIndex in listOf(0, 7)) {
            val result = probe(decodeIndex)
            assertFalse("frame $decodeIndex: $result", result.has("error"))
            assertEquals("frame $decodeIndex: $result", "aom", result.getString("plugin"))
            assertEquals("frame $decodeIndex: $result", 3, result.getInt("codec")) // ovt.fb.Codec.AV1
            assertTrue("frame $decodeIndex has no leaf blocks: $result", result.getInt("leaf_blocks") > 0)
            // One cell per 4x4 luma samples of the 64x48 picture (CellGrid, chapter 06).
            assertEquals("frame $decodeIndex: $result", 16 * 12, result.getInt("cells"))
        }
    }
}
