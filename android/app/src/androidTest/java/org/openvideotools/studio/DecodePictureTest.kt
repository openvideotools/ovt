// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.content.Context
import android.content.Intent
import android.graphics.Bitmap
import android.graphics.Color
import android.graphics.Rect
import android.net.Uri
import android.os.StrictMode
import android.os.SystemClock
import android.util.Log
import androidx.test.core.app.ActivityScenario
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.After
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File

/**
 * The base APK decodes and shows a real picture of each compressed codec it carries: libovt-core's built-in playback
 * table over the core FFmpeg flavour (chapter 7 §7.6.3 "Where the decoders live"; h264, hevc, libdav1d for AV1,
 * MediaCodec where the device has it), with no analysis or codec-pack plugin installed.
 * Every other instrumented test opens a Y4M stream, for which no decoder exists (#1774), so none of them ever saw a
 * picture (#1775).
 *
 * The clips are the 64x48 lavfi `testsrc2` fixtures of core/tests/data/container_stream/ (make_container_fixtures.sh),
 * put into the test APK's assets by OvtAndroidTestAssets. Frame 0 of each has testsrc2's saturated colour bars (red,
 * green, yellow, blue, magenta, cyan, left to right, along the top and bottom edges). The check is on pixels: a
 * screenshot of the picture area must contain each of the six bar colours in their left-to-right order, which neither
 * the "Decoding first frame…" placeholder nor an error state can produce. It does not depend on where the picture sits
 * in the area, on its scale or on the renderer's exact colour conversion. Only a scan of the laid-out picture area
 * counts, and the same scan before the file opens must not pass (the HDR sibling draws a test pattern of its own).
 */
@RunWith(AndroidJUnit4::class)
class DecodePictureTest {
    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val context: Context = instrumentation.targetContext

    private lateinit var vmPolicy: StrictMode.VmPolicy

    @Before
    fun setUp() {
        FirstQtActivity.ensureClosed() // Qt's QtClipboardManager keeps the first Activity for good (#1622, #1647)
        onMain { OvtSession.close() }
        vmPolicy = StrictMode.getVmPolicy()
        // Only the test sends file:// URIs (as SessionTest); the app itself never does.
        StrictMode.setVmPolicy(StrictMode.VmPolicy.Builder().build())
        shell("logcat -c")
    }

    @After
    fun tearDown() {
        onMain { OvtSession.close() }
        StrictMode.setVmPolicy(vmPolicy)
    }

    @Test
    fun av1ClipShowsItsFirstPicture() = showsColourBars("av1.mp4")

    @Test
    fun h264ClipShowsItsFirstPicture() = showsColourBars("h264.mp4")

    @Test
    fun hevcClipShowsItsFirstPicture() = showsColourBars("hevc.mp4")

    private fun showsColourBars(clip: String) {
        val file = copyClip(clip)
        ActivityScenario.launch(MainActivity::class.java).use { scenario ->
            var activity: MainActivity? = null
            scenario.onActivity { activity = it }
            waitUntil("the QML root is READY", SHELL_TIMEOUT_MS) { activity!!.isShellReady }
            // Before the file opens, nothing on screen may pass for its picture: not the HDR sibling's own test
            // pattern, nor a picture left from an earlier test (#1776 review). The area, or the whole screen.
            val before = screenshot().let { shot -> BarScan.of(shot, pictureArea(activity!!)).also { shot.recycle() } }
            if (before.barsInOrder()) throw AssertionError("$clip: the colour bars show before the file opens: $before")
            val opensBefore = onMain { OvtSession.openCount }
            context.startActivity(viewIntent(file).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
            waitUntil("$clip is open", OPEN_TIMEOUT_MS) {
                OvtSession.openCount > opensBefore && OvtSession.current?.displayName == clip
            }

            var last = BarScan.EMPTY
            var lastShot: Bitmap? = null
            val deadline = SystemClock.uptimeMillis() + PICTURE_TIMEOUT_MS
            while (SystemClock.uptimeMillis() < deadline) {
                val area = pictureArea(activity!!)
                val shot = screenshot()
                last = BarScan.of(shot, area)
                lastShot?.recycle()
                lastShot = shot
                if (last.passes()) break
                SystemClock.sleep(POLL_MS)
            }
            if (!last.passes()) {
                val saved = lastShot?.let { save(it, clip) }
                val log =
                    shell("logcat -d -s OVT:I qml:D")
                        .lineSequence()
                        .filter { DIAG.containsMatchIn(it) }
                        .toList()
                        .takeLast(LOG_LINES)
                        .joinToString("\n")
                throw AssertionError(
                    "$clip: no decoded picture in the picture area within $PICTURE_TIMEOUT_MS ms: $last " +
                        "(screenshot $saved)\nlogcat:\n$log",
                )
            }
            lastShot?.recycle()
            Log.i(TAG, "OVT: DecodePictureTest PASS $clip $last")
        }
    }

    /**
     * The picture area on screen: the HDR sibling, which follows PictureHost's geometry (HdrSurfaceGeometryTest);
     * the whole screen while it is not laid out yet.
     */
    private fun pictureArea(activity: MainActivity): Rect? =
        onMain {
            val view = activity.hdrSurfaceView
            if (view.width <= 0 || view.height <= 0) return@onMain null
            val at = IntArray(2)
            view.getLocationOnScreen(at)
            Rect(at[0], at[1], at[0] + view.width, at[1] + view.height)
        }

    private fun screenshot(): Bitmap {
        val shot = instrumentation.uiAutomation.takeScreenshot() ?: throw AssertionError("takeScreenshot() returned null")
        if (shot.config == Bitmap.Config.ARGB_8888) return shot
        return shot.copy(Bitmap.Config.ARGB_8888, false).also { shot.recycle() }
    }

    private fun save(
        shot: Bitmap,
        clip: String,
    ): String {
        val dir = context.getExternalFilesDir(null) ?: context.filesDir
        val file = File(dir, "decode-${clip.substringBefore('.')}.png")
        file.outputStream().use { shot.compress(Bitmap.CompressFormat.PNG, PNG_QUALITY, it) }
        return file.path
    }

    private fun copyClip(name: String): File {
        val copy = File(context.cacheDir, "decode-picture-test/$name")
        copy.parentFile!!.mkdirs()
        instrumentation.context.assets
            .open(name)
            .use { input -> copy.outputStream().use { input.copyTo(it) } }
        return copy
    }

    private fun viewIntent(file: File): Intent =
        Intent(Intent.ACTION_VIEW)
            .setClass(context, MainActivity::class.java)
            .setDataAndType(Uri.fromFile(file), "video/mp4")
            .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)

    private fun shell(command: String): String =
        instrumentation.uiAutomation.executeShellCommand(command).use { fd ->
            android.os.ParcelFileDescriptor
                .AutoCloseInputStream(fd)
                .bufferedReader()
                .readText()
        }

    private fun <T> onMain(block: () -> T): T {
        var result: Result<T>? = null
        instrumentation.runOnMainSync { result = runCatching(block) }
        return result!!.getOrThrow()
    }

    private fun waitUntil(
        what: String,
        timeoutMs: Long,
        condition: () -> Boolean,
    ) {
        val deadline = SystemClock.uptimeMillis() + timeoutMs
        while (!onMain(condition)) {
            if (SystemClock.uptimeMillis() > deadline) throw AssertionError("timed out waiting until $what")
            SystemClock.sleep(POLL_MS)
        }
    }

    /** The six testsrc2 bar colours found in one screenshot of the picture area. */
    private data class BarScan(
        val area: Rect?,
        val counts: IntArray,
        val centroidX: DoubleArray,
    ) {
        /** Every bar colour present with at least [MIN_PIXELS] pixels, and in testsrc2's left-to-right order. */
        fun barsInOrder(): Boolean =
            counts.all { it >= MIN_PIXELS } &&
                (1 until BARS.size).all { centroidX[it - 1] < centroidX[it] }

        /** The bars inside the picture area itself: a whole-screen scan (no area laid out yet) never passes. */
        fun passes(): Boolean = area != null && barsInOrder()

        override fun toString(): String =
            "area=${area?.toShortString() ?: "screen"} " +
                BARS.indices.joinToString(" ") { "${BARS[it]}=${counts[it]}@${"%.0f".format(centroidX[it])}" }

        override fun equals(other: Any?): Boolean = other is BarScan && toString() == other.toString()

        override fun hashCode(): Int = toString().hashCode()

        companion object {
            // Before EMPTY, which reads it: a companion's properties are initialised in order.
            val BARS = listOf("red", "green", "yellow", "blue", "magenta", "cyan")
            val EMPTY = BarScan(null, IntArray(BARS.size), DoubleArray(BARS.size))

            fun of(
                shot: Bitmap,
                area: Rect?,
            ): BarScan {
                val r = Rect(area ?: Rect(0, 0, shot.width, shot.height))
                if (!r.intersect(0, 0, shot.width, shot.height)) return EMPTY.copy(area = area)
                val pixels = IntArray(r.width() * r.height())
                shot.getPixels(pixels, 0, r.width(), r.left, r.top, r.width(), r.height())
                val counts = IntArray(BARS.size)
                val sumX = DoubleArray(BARS.size)
                for (i in pixels.indices) {
                    val bar = classify(pixels[i])
                    if (bar >= 0) {
                        counts[bar]++
                        sumX[bar] += (i % r.width()).toDouble()
                    }
                }
                val centroid = DoubleArray(BARS.size) { if (counts[it] > 0) sumX[it] / counts[it] else Double.NaN }
                return BarScan(area, counts, centroid)
            }

            /** The bar a pixel belongs to (index into [BARS]), or -1: each channel clearly high or clearly low. */
            private fun classify(argb: Int): Int {
                val bits =
                    (if (level(Color.red(argb)) ?: return -1) 4 else 0) or
                        (if (level(Color.green(argb)) ?: return -1) 2 else 0) or
                        (if (level(Color.blue(argb)) ?: return -1) 1 else 0)
                return BAR_OF_BITS[bits]
            }

            private fun level(v: Int): Boolean? =
                when {
                    v >= HIGH -> true
                    v <= LOW -> false
                    else -> null
                }

            // RGB bits (r=4, g=2, b=1) to the bar index; black (0) and white (7) are no bar.
            private val BAR_OF_BITS = intArrayOf(-1, 3, 1, 5, 0, 4, 2, -1)
            private const val HIGH = 170
            private const val LOW = 90
        }
    }

    private companion object {
        const val TAG = "OVT"
        const val SHELL_TIMEOUT_MS = 60_000L // the first QML load on a cold emulator
        const val OPEN_TIMEOUT_MS = 20_000L
        const val PICTURE_TIMEOUT_MS = 20_000L
        const val POLL_MS = 250L
        const val MIN_PIXELS = 40 // a 64x48 picture shown 1:1 still has ~100 pixels per bottom bar
        const val PNG_QUALITY = 100
        const val LOG_LINES = 40
        val DIAG = Regex("DEC-|RND-|ANA-|decoder|shell opens|Fatal|FATAL")
    }
}
