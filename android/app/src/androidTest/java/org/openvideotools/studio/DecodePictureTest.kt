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
import android.util.Base64
import android.util.Log
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import androidx.test.runner.lifecycle.ActivityLifecycleMonitorRegistry
import androidx.test.runner.lifecycle.Stage
import org.junit.After
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import java.io.ByteArrayOutputStream
import java.io.File

/**
 * The base APK decodes and shows a real picture of each compressed codec it carries: libovt-core's built-in playback
 * table over the core FFmpeg flavour (chapter 7 §7.6.3 "Where the decoders live"; h264, hevc, libdav1d for AV1,
 * MediaCodec where the device has it), with no analysis or codec-pack plugin installed.
 * The other instrumented tests open tiny Y4M streams that gave no picture before WI-1.132 (#1774), so none of them saw a
 * picture (#1775).
 *
 * The clips are the 64x48 lavfi `testsrc2` fixtures of core/tests/data/container_stream/ (make_container_fixtures.sh),
 * put into the test APK's assets by OvtAndroidTestAssets. Frame 0 of each has testsrc2's saturated colour bars (red,
 * green, yellow, blue, magenta, cyan, left to right, along the top and bottom edges). The check is on pixels: a
 * screenshot of the picture area must contain each of the six bar colours in their left-to-right order, which neither
 * the "Decoding first frame…" placeholder nor an error state can produce. It does not depend on where the picture sits
 * in the area, on its scale or on the renderer's exact colour conversion. Only a scan of the laid-out picture area
 * counts, and the same scan before the file opens must not pass (the HDR sibling draws a test pattern of its own).
 * The scan runs in the Overlays menu's Plain picture: a block grid and slice frame over a picture this small moved
 * AV1's bars at 320x640.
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

    /**
     * WI-1.132b: a Y4M file (one 72x48 frame of the six saturated bars, written here) gets a stream session without an
     * index and the Picture panel shows frame 0 through the host's raw decoder (chapter 7 §7.6.3 step 0).
     */
    @Test
    fun y4mFileShowsItsFirstPicture() = showsColourBars("bars.y4m", writeBarsY4m("bars.y4m"))

    private fun writeBarsY4m(name: String): File {
        val width = BARS_Y4M_WIDTH
        val height = BARS_Y4M_HEIGHT
        // BT.601 limited-range (Y, Cb, Cr) of red, green, yellow, blue, magenta, cyan: every channel of the picture's
        // RGB lands clearly high or clearly low whichever matrix the renderer assumes.
        val bars =
            arrayOf(
                intArrayOf(81, 90, 240),
                intArrayOf(145, 54, 34),
                intArrayOf(210, 16, 146),
                intArrayOf(41, 240, 110),
                intArrayOf(107, 202, 222),
                intArrayOf(170, 166, 16),
            )
        val barWidth = width / bars.size
        val frame = ByteArrayOutputStream()
        for (y in 0 until height) {
            for (x in 0 until width) frame.write(bars[x / barWidth][0])
        }
        for (plane in 1..2) {
            for (y in 0 until height / 2) {
                for (x in 0 until width / 2) frame.write(bars[(x * 2) / barWidth][plane])
            }
        }
        val file = File(context.cacheDir, "decode-picture-test/$name")
        file.parentFile!!.mkdirs()
        file.outputStream().use {
            it.write("YUV4MPEG2 W$width H$height F25:1 Ip A1:1 C420jpeg\nFRAME\n".toByteArray(Charsets.US_ASCII))
            it.write(frame.toByteArray())
        }
        return file
    }

    private fun showsColourBars(
        clip: String,
        file: File = copyClip(clip),
    ) {
        // Not an ActivityScenario: the VIEW intent reaches the Activity through onNewIntent, which setIntent()s it, and
        // the scenario then ignores the Activity's lifecycle (the intent no longer matches) and fails its close().
        context.startActivity(
            TestLaunch
                .mainActivity(context)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK),
        )
        var activity: MainActivity? = null
        waitUntil("the QML root is READY", SHELL_TIMEOUT_MS) {
            activity = resumedMainActivity()
            activity?.isShellReady == true
        }
        try {
            // Before the file opens, nothing on screen may pass for its picture: not the HDR sibling's own test
            // pattern, nor a picture left from an earlier test (#1776 review). The area, or the whole screen.
            waitUntil("the Overlays menu's Plain picture is on", SHELL_TIMEOUT_MS) { plainPicture(activity!!) }
            val before = screenshot().let { shot -> BarScan.of(shot, pictureArea(activity!!)).also { shot.recycle() } }
            if (before.barsInOrder()) throw AssertionError("$clip: the colour bars show before the file opens: $before")
            val opensBefore = onMain { OvtSession.openCount }
            context.startActivity(viewIntent(file).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
            waitUntil("$clip is open", OPEN_TIMEOUT_MS) {
                OvtSession.openCount > opensBefore && OvtSession.current?.displayName == clip
            }

            var last = BarScan.EMPTY
            var lastShot: Bitmap? = null
            var plain = false
            val deadline = SystemClock.uptimeMillis() + PICTURE_TIMEOUT_MS
            while (SystemClock.uptimeMillis() < deadline) {
                val area = pictureArea(activity!!)
                val shot = screenshot()
                last = BarScan.of(shot, area)
                lastShot?.recycle()
                lastShot = shot
                // The bars count only in Plain picture: an overlay's grid and slice frame moved AV1's bar positions at
                // 320x640 (Mac Mini runner). Opening the file may restore another mode.
                plain = plainPicture(activity!!)
                if (last.passes() && plain) break
                SystemClock.sleep(POLL_MS)
            }
            val ok = last.passes() && plain
            if (!ok) {
                val saved = lastShot?.let { save(it, clip) }
                val log =
                    shell("logcat -d -s OVT:I qml:D")
                        .lineSequence()
                        .filter { DIAG.containsMatchIn(it) }
                        .toList()
                        .takeLast(LOG_LINES)
                        .joinToString("\n")
                // CI keeps no file from the device: the picture area and the whole screen go into the message as
                // PNGs (base64), so a failure there can be looked at.
                val pictures =
                    lastShot?.let { shot ->
                        "screen ${shot.width}x${shot.height}\n" +
                            "picture area PNG (base64): ${pngBase64(shot, last.area, AREA_MAX_WIDTH)}\n" +
                            "whole screen PNG (base64, scaled): ${pngBase64(shot, null, SCREEN_MAX_WIDTH)}"
                    } ?: "no screenshot"
                val missing = if (last.passes()) "the overlay mode never read Plain picture" else "no decoded picture"
                throw AssertionError(
                    "$clip: $missing in the picture area " +
                        "within $PICTURE_TIMEOUT_MS ms: $last overlay mode ${activity!!.shellValue("overlayMode")} " +
                        "(screenshot $saved)\n$pictures\nlogcat:\n$log",
                )
            }
            lastShot?.recycle()
            Log.i(TAG, "OVT: DecodePictureTest PASS $clip $last")
        } finally {
            val shown = activity
            if (shown != null) {
                onMain { shown.finish() }
                waitUntil("the MainActivity is destroyed", SHELL_TIMEOUT_MS) { shown.isDestroyed }
            }
        }
    }

    /**
     * Asks for the Overlays menu's Plain picture (mode 11, no block grid or slice frame) unless it is on, through the
     * menu's own action; whether it is on. Any thread: the mode is read back from the Qt thread a poll later.
     */
    private fun plainPicture(activity: MainActivity): Boolean {
        if (activity.shellValue("overlayMode") == PLAIN_PICTURE) return true
        activity.writeShellForTest("overlayModeRequest", 0)
        activity.writeShellForTest("overlayModeRequest", PLAIN_PICTURE)
        return false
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

    private fun resumedMainActivity(): MainActivity? =
        ActivityLifecycleMonitorRegistry
            .getInstance()
            .getActivitiesInStage(Stage.RESUMED)
            .filterIsInstance<MainActivity>()
            .firstOrNull()

    /** [rect] of [shot] (all of it when null), scaled down to at most [maxWidth] pixels wide, as a base64 PNG. */
    private fun pngBase64(
        shot: Bitmap,
        rect: Rect?,
        maxWidth: Int,
    ): String {
        val r = Rect(rect ?: Rect(0, 0, shot.width, shot.height))
        if (!r.intersect(0, 0, shot.width, shot.height)) return "(outside the screen)"
        val crop = Bitmap.createBitmap(shot, r.left, r.top, r.width(), r.height())
        val scale = minOf(1.0, maxWidth.toDouble() / crop.width)
        val small =
            if (scale < 1.0) {
                Bitmap.createScaledBitmap(crop, maxWidth, maxOf(1, (crop.height * scale).toInt()), true)
            } else {
                crop
            }
        val bytes =
            ByteArrayOutputStream().use { out ->
                small.compress(Bitmap.CompressFormat.PNG, PNG_QUALITY, out)
                out.toByteArray()
            }
        if (small !== crop) small.recycle()
        if (crop !== shot) crop.recycle()
        return Base64.encodeToString(bytes, Base64.NO_WRAP)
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
            .also { TestLaunch.pin(it) }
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
        const val BARS_Y4M_WIDTH = 72 // six bars of 12 pixels: whole chroma samples per bar
        const val BARS_Y4M_HEIGHT = 48
        const val PLAIN_PICTURE = 11 // OverlayModes: "Plain picture"
        const val SHELL_TIMEOUT_MS = 60_000L // the first QML load on a cold emulator
        const val OPEN_TIMEOUT_MS = 20_000L
        const val PICTURE_TIMEOUT_MS = 20_000L
        const val POLL_MS = 250L
        const val MIN_PIXELS = 40 // a 64x48 picture shown 1:1 still has ~100 pixels per bottom bar
        const val PNG_QUALITY = 100
        const val LOG_LINES = 40
        const val AREA_MAX_WIDTH = 480
        const val SCREEN_MAX_WIDTH = 270
        val DIAG = Regex("DEC-|RND-|ANA-|decoder|shell opens|Fatal|FATAL")
    }
}
