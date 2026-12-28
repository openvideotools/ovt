// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.content.Context
import android.content.pm.PackageManager
import android.os.ParcelFileDescriptor
import android.util.Log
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
 * #1624 part b: with the H.264/H.265 codec pack installed (android/codecpackfoss, built in the same run as the app so
 * that the signatures match; NOT FOR DISTRIBUTION), the app loads `ffmpeg`, `ffmpeg_hevc` and `de265` from the pack's
 * nativeLibraryDir, and analysing `h264.mp4` and `hevc.mp4` (core/tests/data/container_stream, 64x48) gives block data.
 * Without the pack (`-e ovt.expect absent`, which first checks that the pack package is not installed) H.264 analysis
 * fails and the app's own directory holds no such plugin.
 *
 * Not in the CI emulator job (it needs the pack, which public CI never builds; tools/android/instrumented_excluded.txt).
 * Run on a device or emulator with both installed:
 * `adb shell am instrument -w -e class org.openvideotools.studio.CodecPackFossTest -e ovt.expect present
 * org.openvideotools.studio.debug.test/androidx.test.runner.AndroidJUnitRunner`; it logs `OVT_PACK <expect> PASS`.
 */
@RunWith(AndroidJUnit4::class)
class CodecPackFossTest {
    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val context: Context = instrumentation.targetContext
    private val expect = InstrumentationRegistry.getArguments().getString("ovt.expect") ?: "present"
    private var session = 0L

    @After
    fun tearDown() {
        OvtNative.close(session)
        session = 0L
    }

    private fun open(clip: String): Long {
        val copy = File(context.cacheDir, "codec-pack-test/$clip")
        copy.parentFile!!.mkdirs()
        instrumentation.context.assets
            .open(clip)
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

    private fun assertBlockData(
        clip: String,
        plugin: String,
        codec: Int,
    ) {
        session = open(clip)
        assertNotEquals("$clip did not open (logcat tag OVT)", 0L, session)
        val result = probe(0)
        assertFalse("$clip: $result", result.has("error"))
        assertEquals("$clip: $result", plugin, result.getString("plugin"))
        assertEquals("$clip: $result", codec, result.getInt("codec"))
        assertTrue("$clip has no leaf blocks: $result", result.getInt("leaf_blocks") > 0)
        assertEquals("$clip: $result", 16 * 12, result.getInt("cells"))
        OvtNative.close(session)
        session = 0L
    }

    @Test
    fun codecPackGivesH264AndH265BlockData() {
        val appLibs = File(context.applicationInfo.nativeLibraryDir)
        val inApp = appLibs.list().orEmpty().filter { it.startsWith("libovt_plugin_ffmpeg") || it.startsWith("libovt_plugin_de265") }
        assertTrue("the app APK carries codec pack plugins: $inApp", inApp.isEmpty())

        val scan = PluginStore.forContext(context).scanAndRegister(OvtNative::addPluginPath)
        val listed = String(OvtNative.pluginsList() ?: ByteArray(0), Charsets.ISO_8859_1)
        if (expect == "present") {
            val packDir =
                context.packageManager
                    .getApplicationInfo(context.packageName + PluginStore.CODEC_PACK_SUFFIX, 0)
                    .nativeLibraryDir
            assertTrue("the pack's $packDir is not on the search path: ${scan.dirs}", scan.dirs.contains(packDir))
            for (id in listOf("ffmpeg", "ffmpeg_hevc", "de265")) {
                // The PluginList FlatBuffer holds each id as a string (as AnalysisPluginTest reads it).
                assertTrue("$id is not in ovt_plugins_list", listed.contains(id))
            }
            assertBlockData("h264.mp4", "ffmpeg", 1) // ovt.fb.Codec.H264
            assertBlockData("hevc.mp4", "de265", 2) // ovt.fb.Codec.H265; ffmpeg_hevc is never the default
        } else {
            assertEquals("ovt.expect must be present or absent", "absent", expect)
            // An old pack left on the device would make this pass for the wrong reason, or fail it (mini run 1).
            val pack = context.packageName + PluginStore.CODEC_PACK_SUFFIX
            val installed =
                try {
                    context.packageManager.getApplicationInfo(pack, 0)
                    true
                } catch (_: PackageManager.NameNotFoundException) {
                    false
                }
            assertFalse("$pack is installed: uninstall it before the absent run", installed)
            assertTrue("a codec pack directory is on the search path: ${scan.dirs}", scan.dirs.none { pack in it })
            session = open("h264.mp4")
            assertNotEquals(0L, session)
            val result = probe(0)
            assertTrue("H.264 analysis without the pack: $result", result.has("error"))
        }
        Log.i("OVT_PACK", "OVT_PACK $expect PASS")
    }
}
