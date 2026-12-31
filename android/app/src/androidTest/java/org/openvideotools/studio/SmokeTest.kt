// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.content.Context
import android.content.Intent
import android.graphics.Bitmap
import android.graphics.Rect
import android.net.Uri
import android.os.StrictMode
import android.os.SystemClock
import android.util.Log
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import androidx.test.runner.lifecycle.ActivityLifecycleMonitorRegistry
import androidx.test.runner.lifecycle.Stage
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File

/**
 * WI-1.577 (chapter 14 §14.10.4): the nightly Android smoke, steps 1 to 3 and the SDR half of step 5, on the
 * emulator (and, later, on the `pixel-tablet`; the `android-hdr` device asserts BT2020_PQ in its own job).
 *
 *  1. Open an MP4 through a VIEW intent (this app's route for a file; the spec's `OVT_OPEN_URI` extra does not exist,
 *     SPEC-ASSUMPTION(#2053), ruled: the VIEW intent stands).
 *  2. The file is open in the session and a picture is on screen within [PICTURE_TIMEOUT_MS].
 *  3. A screenshot of the picture area is not uniform: at least [MIN_COLOURS] distinct colours. It is saved as
 *     smoke-<name>.png in the app's external files dir; tools/android/instrumented.sh pulls it for the artefact.
 *  5. SDR panel: the dataspace line in logcat (tag OVT_HDR) says SRGB and never BT2020_*.
 *
 * Not here (WI-1.577b, #2053): "the container tree lists moov" and the syntax-tree tap with its hex highlight
 * (steps 3b and 4).
 */
@RunWith(AndroidJUnit4::class)
class SmokeTest {
    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val context: Context = instrumentation.targetContext
    private lateinit var vmPolicy: StrictMode.VmPolicy

    @Before
    fun setUp() {
        FirstQtActivity.ensureClosed() // Qt keeps the first Activity for good (#1622, #1647)
        onMain { OvtSession.close() }
        vmPolicy = StrictMode.getVmPolicy()
        // Only the test sends file:// URIs (as SessionTest and DecodePictureTest); the app itself never does.
        StrictMode.setVmPolicy(StrictMode.VmPolicy.Builder().build())
        shell("logcat -c")
    }

    @After
    fun tearDown() {
        onMain { OvtSession.close() }
        StrictMode.setVmPolicy(vmPolicy)
    }

    @Test
    fun opensAnMp4ShowsADistinctPictureAndReportsSdrDataspace() {
        val clip = "h264.mp4"
        val file = copyClip(clip)
        context.startActivity(
            TestLaunch.mainActivity(context).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK),
        )
        var activity: MainActivity? = null
        waitUntil("the QML root is READY", SHELL_TIMEOUT_MS) {
            activity = resumedMainActivity()
            activity?.isShellReady == true
        }
        try {
            // HDR output is asked for before the file opens, so that step 5 shows the SDR fallback and not only a
            // default SDR start (HdrSurfaceTest AT2 does the same).
            val claimsBefore = onMain { SiblingWindow.claimsForTest }
            onMain { activity!!.setHdrOutputForTest(true) }
            val asked = SystemClock.uptimeMillis() + SHELL_TIMEOUT_MS
            while (activity!!.shellValueNow("hdrOutputForTest") != true) { // off the main thread: it waits for Qt's
                if (SystemClock.uptimeMillis() > asked) throw AssertionError("timed out waiting until HDR output is asked for")
                SystemClock.sleep(POLL_MS)
            }
            val opensBefore = onMain { OvtSession.openCount }
            context.startActivity(viewIntent(file).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
            waitUntil("$clip is open", OPEN_TIMEOUT_MS) {
                OvtSession.openCount > opensBefore && OvtSession.current?.displayName == clip
            }

            var colours = 0
            var last: Bitmap? = null
            val deadline = SystemClock.uptimeMillis() + PICTURE_TIMEOUT_MS
            while (SystemClock.uptimeMillis() < deadline) {
                val shot = screenshot()
                colours = distinctColours(shot, pictureArea(activity!!))
                last?.recycle()
                last = shot
                if (colours >= MIN_COLOURS) break
                SystemClock.sleep(POLL_MS)
            }
            last?.let { save(it, clip) }
            Log.i(TAG, "OVT: SmokeTest $clip distinct colours in the picture area: $colours")
            assertTrue("$clip: $colours distinct colours in the picture area, need $MIN_COLOURS", colours >= MIN_COLOURS)
            last?.recycle()

            // Step 5 on an SDR panel (this test runs on the emulator and the pixel-tablet, which are SDR). Chapter 13
            // §13.4.4 as #1845 reworded it: nothing logs `OVT_HDR dataspace=SRGB` on an SDR display any more. The
            // evidence is HdrSurfaceTest AT2's: the display reports no HDR type, the app's own state says HDR output
            // is unavailable, and the log has no HDR dataspace, no RND-0050 and no NATIVE GL line.
            val display = context.getSystemService(android.hardware.display.DisplayManager::class.java).getDisplay(0)
            val caps = onMain { DisplayCaps.query(display) }
            assertFalse("the display reports HDR (this test needs an SDR one): $caps", caps.hdrCapable)
            assertEquals("hdrCapable in the app state", false, activity!!.shellValueNow("hdrCapable"))
            // Positive evidence of the fallback: EMBEDDED Srgb8, and the sibling's window never claimed.
            val picture = activity!!.shellValueNow("pictureStateForTest").toString()
            assertTrue(
                "the picture is not EMBEDDED Srgb8: $picture",
                "nativeActive=false" in picture && "encoding=Srgb8" in picture,
            )
            assertEquals("PictureHost claimed the sibling's window", claimsBefore, onMain { SiblingWindow.claimsForTest })
            val log = shell("logcat -d -s OVT_HDR:I OVT:I")
            assertFalse("an SDR display logged a BT2020 dataspace:\n$log", log.contains("dataspace=BT2020"))
            assertFalse("RND-0050 on an SDR display:\n$log", log.contains("RND-0050"))
            assertFalse("NATIVE output requested on an SDR display:\n$log", log.contains("NATIVE GL:"))
        } finally {
            val shown = activity
            if (shown != null) {
                onMain { shown.setHdrOutputForTest(false) } // HdrView outlives the Activity
                onMain { shown.finish() }
                waitUntil("the MainActivity is destroyed", SHELL_TIMEOUT_MS) { shown.isDestroyed }
            }
        }
    }

    private fun distinctColours(
        shot: Bitmap,
        area: Rect?,
    ): Int {
        val r = Rect(area ?: Rect(0, 0, shot.width, shot.height))
        if (!r.intersect(0, 0, shot.width, shot.height)) return 0
        val pixels = IntArray(r.width() * r.height())
        shot.getPixels(pixels, 0, r.width(), r.left, r.top, r.width(), r.height())
        return pixels.toHashSet().size
    }

    /** The HDR sibling's rectangle, which follows the picture area; null while it is not laid out. */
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

    private fun screenshot(): Bitmap {
        val shot = instrumentation.uiAutomation.takeScreenshot() ?: throw AssertionError("takeScreenshot() returned null")
        if (shot.config == Bitmap.Config.ARGB_8888) return shot
        return shot.copy(Bitmap.Config.ARGB_8888, false).also { shot.recycle() }
    }

    private fun save(
        shot: Bitmap,
        clip: String,
    ) {
        val dir = context.getExternalFilesDir(null) ?: context.filesDir
        File(dir, "smoke-${clip.substringBefore('.')}.png").outputStream().use {
            shot.compress(Bitmap.CompressFormat.PNG, 100, it)
        }
    }

    private fun copyClip(name: String): File {
        val copy = File(context.cacheDir, "smoke-test/$name")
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

    private companion object {
        const val TAG = "OVT"
        const val SHELL_TIMEOUT_MS = 60_000L
        const val OPEN_TIMEOUT_MS = 20_000L
        const val PICTURE_TIMEOUT_MS = 20_000L
        const val POLL_MS = 250L
        const val MIN_COLOURS = 100 // §14.10.4 step 3
    }
}
