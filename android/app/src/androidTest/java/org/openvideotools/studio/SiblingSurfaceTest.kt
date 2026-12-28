// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.content.ComponentName
import android.content.Context
import android.content.pm.PackageManager
import android.graphics.Bitmap
import android.net.Uri
import android.os.SystemClock
import android.provider.DocumentsContract
import android.util.Log
import android.view.KeyEvent
import android.view.View
import androidx.test.core.app.ActivityScenario
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.After
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File

/**
 * WI-A.454 (§11.5.5): the HDR sibling as PictureHost's NATIVE target. Runs on the emulator (SDR) with the display's
 * HDR state forced through [SiblingWindow.nativeSetDisplay]; the HDR pixels themselves need the Lenovo Googlebook
 * (chapter 14 §14.9.2, docs/acceptance/wi/WI-A.454.md).
 *
 * The Picture panel shows PictureHost only with a file open, so each test opens a document from the debug
 * TestDocumentsProvider first (as SafFlowsTest does): AT1 the real 10-bit PQ HEVC clip pq_patches_1000.mp4, decoded
 * by libovt-core's built-in decoder and checked by its pixels; M1 a Y4M stream with a synthetic 12-bit picture.
 *
 * The app's DisplayCaps is forced to an HDR display too ([MainActivity.forceHdrDisplayForTest]): View ▸ HDR output is
 * enabled only on an HDR display, and WI-4.458's probe reports the emulator's display as SDR (SPEC-ASSUMPTION(#1769)).
 *
 * AT1: with NATIVE HDR mode on (Ctrl+H), a popup (the Keyboard map, "?") makes the sibling GONE and PictureHost
 * EMBEDDED (the renderer lets go of the window, so the item draws the picture); closing it brings the sibling back
 * and the renderer presents to it again.
 */
@RunWith(AndroidJUnit4::class)
class SiblingSurfaceTest {
    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val keys = KeyInjector(instrumentation)
    private val context: Context = instrumentation.targetContext
    private val provider = ComponentName(context, TestDocumentsProvider::class.java)
    private val documents = File(context.cacheDir, TestDocumentsProvider.DIR_NAME)

    @Before
    fun setUp() {
        FirstQtActivity.ensureClosed() // Qt keeps the first Activity for good (#1622, #1647)
        keys.wakeScreen()
        onMain { OvtSession.close() }
        documents.deleteRecursively()
        documents.mkdirs()
        context.packageManager.setComponentEnabledSetting(
            provider,
            PackageManager.COMPONENT_ENABLED_STATE_ENABLED,
            PackageManager.DONT_KILL_APP,
        )
    }

    @After
    fun tearDown() {
        onMain {
            SiblingWindow.pushDisplayAgain() // the real display state again
            OvtNativeTest.resetHdr() // the forced R16F fallback of the M1 case
            OvtSession.close()
        }
        context.packageManager.setComponentEnabledSetting(
            provider,
            PackageManager.COMPONENT_ENABLED_STATE_DEFAULT,
            PackageManager.DONT_KILL_APP,
        )
        documents.deleteRecursively()
    }

    @Test
    fun at1PopupHidesTheSiblingAndClosingItBringsNativeBack() {
        ActivityScenario.launch(MainActivity::class.java).use { scenario ->
            var activity: MainActivity? = null
            scenario.onActivity { activity = it }
            val main = activity!!
            openDecoded(main, PQ_CLIP)
            forceHdrDisplay(main)
            keys.awaitFocus(main)

            // NATIVE HDR mode: View ▸ HDR output (Ctrl+H).
            requireHdrOutput(main, on = false)
            // awaitFocus() above is the window focus; a rare lost Ctrl+H right after a busy Activity start is #1782.
            keys.type(KeyEvent.KEYCODE_H, KeyEvent.KEYCODE_CTRL_LEFT, KeyInjector.CTRL)
            waitUntil("HDR output is on", detail = { state(main) }) { main.shellValue("hdrOutputForTest") == true }
            waitUntil("PictureHost claims the sibling's window", detail = { state(main) }) {
                onMain { SiblingWindow.claimed && main.hdrSurfaceView.hostHoldsWindow }
            }
            waitUntil("the renderer presents the picture to the sibling", detail = { state(main) }) {
                SiblingWindow.nativeRendererHoldsWindow() && SiblingWindow.nativeRendererPresented()
            }
            waitUntil("the hole is cut over the sibling", detail = { state(main) }) {
                main.shellValue("pictureStateForTest").toString().contains("nativeActive=true")
            }
            requirePqPatches(main, screenshot("native"), "NATIVE")

            // A popup: the sibling goes, and the renderer leaves the window (EMBEDDED, the item draws the picture).
            keys.type(KeyEvent.KEYCODE_SLASH, KeyEvent.KEYCODE_SHIFT_LEFT, KeyInjector.SHIFT)
            waitUntil("the Keyboard map is open") { main.shellValue("dialogOpen") == true }
            waitUntil("the sibling is GONE", detail = { state(main) }) {
                onMain { main.hdrSurfaceView.visibility == View.GONE && !main.hdrSurfaceView.hostHoldsWindow }
            }
            waitUntil("the renderer left the window", detail = { state(main) }) {
                !SiblingWindow.nativeRendererHoldsWindow()
            }
            screenshot("popup") // the dialog covers the middle of the picture: by eye only

            // Closed: the sibling returns and NATIVE resumes on its new window.
            keys.type(KeyEvent.KEYCODE_ESCAPE)
            waitUntil("the Keyboard map is closed") { main.shellValue("dialogOpen") == false }
            waitUntil("the sibling is back with PictureHost", detail = { state(main) }) {
                onMain {
                    main.hdrSurfaceView.visibility == View.VISIBLE && main.hdrSurfaceView.hostHoldsWindow
                }
            }
            waitUntil("the renderer presents to the sibling again", detail = { state(main) }) {
                SiblingWindow.nativeRendererHoldsWindow() && SiblingWindow.nativeRendererPresented()
            }
            requirePqPatches(main, screenshot("closed"), "NATIVE after the popup")
            Log.i(TAG, "OVT: SiblingSurfaceTest AT1 PASS ${state(main)}")

            keys.type(KeyEvent.KEYCODE_H, KeyEvent.KEYCODE_CTRL_LEFT, KeyInjector.CTRL) // HDR output off again
            waitUntil("the claim is dropped", detail = { state(main) }) { onMain { !SiblingWindow.claimed } }
            onMain { main.forceHdrDisplayForTest(false) }
        }
    }

    // D's M1: a picture the NATIVE path cannot draw never gets the hole. With the R16F fallback forced (F1: on every
    // GPU, also one with EXT_texture_norm16 like the Fold's) a 12-bit picture is refused (WI-A.411, RND-0001), so the
    // first NATIVE render fails: the renderer never reports a presented frame, the host goes back to EMBEDDED and
    // lets the window go, and stays so.
    @Test
    fun m1ARenderErrorNeverCutsTheHoleAndGoesBackToEmbedded() {
        ActivityScenario.launch(MainActivity::class.java).use { scenario ->
            var activity: MainActivity? = null
            scenario.onActivity { activity = it }
            val main = activity!!
            onMain { OvtNativeTest.forceHalfPlanes(true) } // tearDown's resetHdr() clears it
            openWithTestPicture(main, "deep.y4m", bits = 12, code = M1_CODE)
            forceHdrDisplay(main)
            keys.awaitFocus(main)

            requireHdrOutput(main, on = false)
            val claimsBefore = onMain { SiblingWindow.claimsForTest }
            keys.type(KeyEvent.KEYCODE_H, KeyEvent.KEYCODE_CTRL_LEFT, KeyInjector.CTRL)
            waitUntil("HDR output is on", detail = { state(main) }) { main.shellValue("hdrOutputForTest") == true }
            // The claim, the render error and the release, from the transitions themselves: on the emulator the claim
            // lasts about 50 ms, too short to be seen by polling.
            val end = SystemClock.uptimeMillis() + M1_WATCH_MS
            while (SystemClock.uptimeMillis() < end) {
                if (SiblingWindow.nativeRendererPresented()) {
                    throw AssertionError("a frame was presented to the sibling from a picture NATIVE cannot draw ${state(main)}")
                }
                if (main.shellValue("pictureStateForTest").toString().contains("nativeActive=true")) {
                    throw AssertionError("the hole was cut over a picture NATIVE cannot draw ${state(main)}")
                }
                SystemClock.sleep(POLL_MS)
            }
            waitUntil("the host lets the window go after the render error", detail = { state(main) }) {
                onMain { !SiblingWindow.claimed } && !SiblingWindow.nativeRendererHoldsWindow()
            }
            val claims = onMain { SiblingWindow.claimsForTest } - claimsBefore
            if (claims < 1) throw AssertionError("the host never claimed the sibling ${state(main)}")
            val picture = main.shellValue("pictureStateForTest").toString()
            if (!picture.contains("sampleable r16")) {
                throw AssertionError("the panel does not show NATIVE's render error (12-bit without r16) ${state(main)}")
            }
            SystemClock.sleep(SETTLE_MS) // stays EMBEDDED: no new claim while the request is unchanged
            if (onMain { SiblingWindow.claimed || SiblingWindow.claimsForTest - claimsBefore != claims }) {
                throw AssertionError("the claim came back ${state(main)}")
            }
            Log.i(TAG, "OVT: SiblingSurfaceTest M1 PASS claims=$claims ${state(main)}")

            keys.type(KeyEvent.KEYCODE_H, KeyEvent.KEYCODE_CTRL_LEFT, KeyInjector.CTRL) // HDR output off again
            onMain { main.forceHdrDisplayForTest(false) }
        }
    }

    /**
     * Opens the asset [clip] and waits until the Picture panel shows its first decoded picture (libovt-core's built-in
     * playback decoder; the clip is put into the test APK's assets by android/app/build.gradle.kts).
     */
    private fun openDecoded(
        main: MainActivity,
        clip: String,
    ) {
        waitUntil("Qt has started", SHELL_TIMEOUT_MS) { main.qtStarted }
        waitUntil("the shell is ready", SHELL_TIMEOUT_MS) { main.shellValue("dialogOpen") == false }
        waitUntil("the natives are registered") { SiblingWindow.nativesReady }
        onMain { main.filePicker.open(assetDocument(clip), persist = false) }
        waitUntil("the document is open", SHELL_TIMEOUT_MS) { OvtSession.current?.displayName == clip }
        waitUntil("the sibling is shown over the picture area", SHELL_TIMEOUT_MS) {
            onMain { main.hdrSurfaceView.pictureVisible }
        }
        waitUntil("the first picture is decoded", SHELL_TIMEOUT_MS, detail = { state(main) }) { hasPicture(main) }
    }

    /**
     * Opens [name], a Y4M stream (the Picture panel shows PictureHost only with a file open; a Y4M stream has no
     * playback decoder, Codec::Unknown, so nothing replaces the picture), and gives the main panel's host a synthetic
     * PQ picture that no file gives (M1: a 12-bit one).
     */
    private fun openWithTestPicture(
        main: MainActivity,
        name: String,
        bits: Int,
        code: Int,
    ) {
        waitUntil("Qt has started", SHELL_TIMEOUT_MS) { main.qtStarted }
        waitUntil("the shell is ready", SHELL_TIMEOUT_MS) { main.shellValue("dialogOpen") == false }
        waitUntil("the natives are registered") { SiblingWindow.nativesReady }
        onMain { main.filePicker.open(document(name), persist = false) }
        waitUntil("the document is open", SHELL_TIMEOUT_MS) { OvtSession.current?.displayName == name }
        waitUntil("the sibling is shown over the picture area", SHELL_TIMEOUT_MS) {
            onMain { main.hdrSurfaceView.pictureVisible }
        }
        // The shell applies the test picture only to a host that exists (run 4: a picture set before the main panel's
        // PictureHost was made went nowhere, "test picture 12:2048 host=false no host").
        waitUntil("the Picture panel has its host", SHELL_TIMEOUT_MS, detail = { state(main) }) {
            main.shellValue("pictureStateForTest").toString().startsWith("hasPicture=")
        }
        // The stream's session may still be settling (it never gets a decoder here): when its decode attempt fails
        // before any picture was shown, the feed clears the panel. So show the picture again once if it went.
        for (attempt in 1..2) {
            onMain { main.showTestPictureForTest(bits, code + attempt - 1) }
            waitUntil("the Picture panel has the test picture", detail = { state(main) }) { hasPicture(main) }
            SystemClock.sleep(2 * SETTLE_MS)
            if (hasPicture(main)) return
        }
        throw AssertionError("the test picture was cleared twice ${state(main)}")
    }

    private fun hasPicture(main: MainActivity): Boolean {
        main.shellValue("pictureStateForTest") // a fresh read; the value below may be one poll old
        SystemClock.sleep(POLL_MS)
        return main.shellValue("pictureStateForTest").toString().contains("hasPicture=true")
    }

    /**
     * The display as HDR PQ, for both sides: the app's DisplayCaps (View ▸ HDR output is enabled only on an HDR display,
     * and the emulator's is SDR, SPEC-ASSUMPTION(#1769)) and the sibling's (Kotlin DisplayCaps, which the host reads).
     */
    private fun forceHdrDisplay(main: MainActivity) {
        onMain {
            main.forceHdrDisplayForTest(true)
            SiblingWindow.nativeSetDisplay(true, SiblingWindow.ENCODING_PQ)
        }
        waitUntil("View ▸ HDR output is enabled") { main.shellValue("hdrCapable") == true }
    }

    /** HDR output must start off (a test before this one must not have left it on), so Ctrl+H turns it on. */
    private fun requireHdrOutput(
        main: MainActivity,
        on: Boolean,
    ) {
        waitUntil("HDR output is ${if (on) "on" else "off"} before Ctrl+H", detail = { state(main) }) {
            main.shellValue("hdrOutputForTest") == on
        }
    }

    /**
     * The picture area of [shot] shows the decoded pq_patches_1000 picture: six vertical patches of 1, 100, 203, 1000,
     * 4000 and 10000 cd/m² (tests/corpora/patterns/pq_patches_1000.expected.json), neutral. Whatever the tone mapping
     * (SDR fallback on the emulator, PQ on an HDR display), the 1 cd/m² patch is darker than the 100 one, which is
     * darker than or as bright as the 1000 one, and none is coloured. A hole over an undrawn window, or no picture,
     * is uniform and fails. The picture is fitted into the sibling's on-screen rectangle (16:9 in the picture area).
     */
    private fun requirePqPatches(
        main: MainActivity,
        shot: Bitmap?,
        what: String,
    ) {
        if (shot == null) throw AssertionError("no screenshot for $what")
        val area =
            onMain {
                val at = IntArray(2)
                main.hdrSurfaceView.getLocationOnScreen(at)
                intArrayOf(at[0], at[1], main.hdrSurfaceView.width, main.hdrSurfaceView.height)
            }
        val (left, top, width, height) = area.toList()
        val shown = minOf(width.toDouble(), height * CLIP_ASPECT)
        val x0 = left + (width - shown) / 2
        val y = (top + height / 2).coerceIn(0, shot.height - 1)
        val patches =
            (0 until 6).map { i ->
                val x = (x0 + shown * (2 * i + 1) / 12).toInt().coerceIn(0, shot.width - 1)
                val p = shot.getPixel(x, y)
                Triple((p shr 16) and 0xFF, (p shr 8) and 0xFF, p and 0xFF)
            }
        Log.i(TAG, "OVT: SiblingSurfaceTest $what patches at y=$y: $patches")
        val luma = patches.map { (r, g, b) -> (r + g + b) / 3 }
        val neutral = patches.all { (r, g, b) -> maxOf(r, g, b) - minOf(r, g, b) <= GREY_SPREAD }
        val ordered = luma[0] + MIN_STEP <= luma[1] && luma[1] <= luma[3] + 1
        if (!neutral || !ordered) {
            throw AssertionError("$what: the picture area does not show the PQ patches $patches ${state(main)}")
        }
    }

    /** For the by-eye record (docs/acceptance/wi/WI-A.454.md): <external files dir>/sibling-<name>.png. */
    private fun screenshot(name: String): Bitmap? {
        SystemClock.sleep(SETTLE_MS) // a frame or two after the state change
        val bitmap = instrumentation.uiAutomation.takeScreenshot() ?: return null
        val dir = context.getExternalFilesDir(null) ?: return bitmap
        File(dir, "sibling-$name.png").outputStream().use { bitmap.compress(Bitmap.CompressFormat.PNG, 100, it) }
        Log.i(TAG, "OVT: SiblingSurfaceTest screenshot ${File(dir, "sibling-$name.png")}")
        return bitmap
    }

    /** The test APK's asset [name], copied into the test provider, as a document URI. */
    private fun assetDocument(name: String): Uri {
        instrumentation.context.assets
            .open(name)
            .use { input -> File(documents, name).outputStream().use { input.copyTo(it) } }
        return DocumentsContract.buildDocumentUri(TestDocumentsProvider.authority(context.packageName), name)
    }

    /** A one-frame 64×36 4:2:0 Y4M stream in the test provider, as a document URI (it opens the Picture panel). */
    private fun document(name: String): Uri {
        val header = "YUV4MPEG2 W64 H36 F25:1 Ip A1:1 C420jpeg\nFRAME\n".toByteArray(Charsets.US_ASCII)
        File(documents, name).writeBytes(header + ByteArray(64 * 36 * 3 / 2) { 128.toByte() })
        return DocumentsContract.buildDocumentUri(TestDocumentsProvider.authority(context.packageName), name)
    }

    private fun state(main: MainActivity): String {
        val sibling =
            onMain {
                val view = main.hdrSurfaceView
                "claimed=${SiblingWindow.claimed} hostHolds=${view.hostHoldsWindow} visible=${view.visibility == View.VISIBLE} " +
                    "renderer=${SiblingWindow.nativeRendererHoldsWindow()} presented=${SiblingWindow.nativeRendererPresented()}"
            }
        return "$sibling hdrCapable=${main.shellValue("hdrCapable")} hdrOutput=${main.shellValue("hdrOutputForTest")} " +
            "picture={${main.shellValue("pictureStateForTest")}} diagnostics={${main.shellValue("diagnosticsForTest")}}"
    }

    private fun <T> onMain(block: () -> T): T {
        var result: Result<T>? = null
        instrumentation.runOnMainSync { result = runCatching(block) }
        return result!!.getOrThrow()
    }

    private fun waitUntil(
        what: String,
        timeoutMs: Long = TIMEOUT_MS,
        detail: () -> String = { "" },
        condition: () -> Boolean,
    ) {
        val deadline = SystemClock.uptimeMillis() + timeoutMs
        while (!condition()) {
            if (SystemClock.uptimeMillis() > deadline) throw AssertionError("timed out waiting until $what ${detail()}")
            SystemClock.sleep(POLL_MS)
        }
    }

    private companion object {
        const val TIMEOUT_MS = 10_000L
        const val SHELL_TIMEOUT_MS = 60_000L // the first QML load on a cold emulator
        const val POLL_MS = 20L
        const val SETTLE_MS = 500L
        const val M1_WATCH_MS = 3_000L
        const val PQ_CLIP = "pq_patches_1000.mp4" // 1920x1080 HEVC Main 10, BT.2020 PQ, 3 frames, CC0
        const val CLIP_ASPECT = 16.0 / 9.0
        const val M1_CODE = 2048 // 12-bit limited PQ, mid level; refused before it is drawn
        const val GREY_SPREAD = 40
        const val MIN_STEP = 20
        const val TAG = "OVT"
    }
}
