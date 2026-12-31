// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.app.UiAutomation
import android.content.ComponentName
import android.content.Context
import android.content.pm.PackageManager
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.net.Uri
import android.opengl.EGL14
import android.os.ParcelFileDescriptor
import android.os.SystemClock
import android.provider.DocumentsContract
import android.util.Log
import android.view.KeyEvent
import android.view.View
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import androidx.test.runner.lifecycle.ActivityLifecycleMonitorRegistry
import androidx.test.runner.lifecycle.Stage
import org.junit.After
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File
import kotlin.math.abs

/**
 * WI-A.454 (§11.5.5): the HDR sibling as PictureHost's NATIVE target. Runs on the emulator (SDR) with the display's
 * HDR state forced through [MainActivity.forceHdrDisplayForTest] (kept over a rotation); the HDR pixels themselves need the Lenovo Googlebook
 * (chapter 14 §14.9.2, docs/acceptance/wi/WI-A.454.md).
 *
 * The Picture panel shows PictureHost only with a file open, so each test opens a document from the debug
 * TestDocumentsProvider first (as SafFlowsTest does): AT1 the real 10-bit PQ HEVC clip pq_patches_1000.mp4, decoded
 * by libovt-core's built-in decoder and checked by its pixels; M1 a Y4M stream with a synthetic 12-bit picture.
 *
 * The app's DisplayCaps is forced to an HDR display too ([MainActivity.forceHdrDisplayForTest]): View ▸ HDR output is
 * enabled only on an HDR display, and WI-4.458's probe reports the emulator's display as SDR (§11.10 WI-A.454 notes).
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
    private var blackShots = 0
    private var invalidFirstFrames = 0 // first=assumed-invalid, counted in the log (Reviewer D)
    private var firstFrameChecks = 0 // requireFirstFrameKnown calls where the extension is listed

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
            SiblingWindow.forceDisplayForTest(null) // the real display state again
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
        // The hand-over, also on a GPU without a 10-bit window config (the emulators): an SDR NATIVE start stays on the
        // window (Reviewer D's conditions on #1826); tearDown's resetHdr() clears the switch.
        onMain { OvtNativeTest.allowSdrNativeForTest(true) }
        TestLaunch.scenario().use { scenario ->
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
            waitUntil("HDR output is on", detail = { state(main) }) { main.shellValueNow("hdrOutputForTest") == true }
            waitUntil("PictureHost claims the sibling's window", detail = { state(main) }) {
                onMain { SiblingWindow.claimed && main.hdrSurfaceView.hostHoldsWindow }
            }
            waitUntil("the renderer presents the picture to the sibling", detail = { state(main) }) {
                SiblingWindow.nativeRendererHoldsWindow() && SiblingWindow.nativeRendererPresented()
            }
            waitUntil("the hole is cut over the sibling", detail = { state(main) }) {
                main.shellValueNow("pictureStateForTest").toString().contains("nativeActive=true")
            }
            requirePqPatches(main, screenshot("native"), "NATIVE")

            // A popup: the sibling goes, and the renderer leaves the window (EMBEDDED, the item draws the picture).
            keys.type(KeyEvent.KEYCODE_SLASH, KeyEvent.KEYCODE_SHIFT_LEFT, KeyInjector.SHIFT)
            waitUntil("the Keyboard map is open") { main.shellValueNow("dialogOpen") == true }
            waitUntil("the sibling is GONE", detail = { state(main) }) {
                onMain { main.hdrSurfaceView.visibility == View.GONE && !main.hdrSurfaceView.hostHoldsWindow }
            }
            waitUntil("the renderer left the window", detail = { state(main) }) {
                !SiblingWindow.nativeRendererHoldsWindow()
            }
            screenshot("popup") // the dialog covers the middle of the picture: by eye only

            // Closed: the sibling returns and NATIVE resumes on its new window.
            keys.type(KeyEvent.KEYCODE_ESCAPE)
            waitUntil("the Keyboard map is closed") { main.shellValueNow("dialogOpen") == false }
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

    /**
     * #1986 (Reviewer D): the hole over the sibling is cut only once the compositor shows the sibling's first frame.
     * Before the fix, nativeActive turned true as soon as the first eglSwapBuffers returned, and the picture area could
     * be black over a correctly drawn frame (the Mini's #1968 runs: 5 of 20 for the whole 500 ms, most others at
     * first). Every NATIVE start here, Ctrl+H and then each popup closing (the sibling's new window), is screenshotted
     * from the moment nativeActive is true, without settle time, and no screenshot may show a black picture area.
     */
    @Test
    fun nativeStartsNeverShowABlackPicture() {
        onMain { OvtNativeTest.allowSdrNativeForTest(true) } // as AT1: an SDR NATIVE start stays on the window
        TestLaunch.scenario().use { scenario ->
            var activity: MainActivity? = null
            scenario.onActivity { activity = it }
            val main = activity!!
            openDecoded(main, PQ_CLIP)
            forceHdrDisplay(main)
            keys.awaitFocus(main)
            requireHdrOutput(main, on = false)
            val keyboardMapRows = keyboardMapRows(main)
            requireNoBlackStart(main, "Ctrl+H") {
                keys.type(KeyEvent.KEYCODE_H, KeyEvent.KEYCODE_CTRL_LEFT, KeyInjector.CTRL)
            }
            // The sibling's rect while NATIVE: a withdrawn sibling is GONE, its own size no longer to be trusted.
            val area = siblingArea(main)
            val popup = popupFor(main, rowClearOf(keyboardMapRows, area))
            for (start in 1..POPUP_STARTS) {
                requireNoBlackLeave(main, "${popup.name} opens $start", popup.row, area) { popup.open() }
                waitUntil("the ${popup.name} is open ($start)") { popup.isOpen() }
                SystemClock.sleep(SETTLE_MS) // EMBEDDED draws the picture again under the popup
                requireNoBlackStart(main, "${popup.name} closed $start") { popup.close() }
            }
            requireCleanQuickPopup(main, popup, area)
            // The way back with no dialog over the picture: HDR output off (the middle row, as the starts).
            requireNoBlackLeave(main, "Ctrl+H off", MIDDLE_ROW, area) {
                keys.type(KeyEvent.KEYCODE_H, KeyEvent.KEYCODE_CTRL_LEFT, KeyInjector.CTRL)
            }
            Log.i(
                TAG,
                "OVT: SiblingSurfaceTest no-black PASS fallback hides ${main.shellValueNow("fallbackHidesForTest")} " +
                    state(main),
            )
            waitUntil("the claim is dropped", detail = { state(main) }) { onMain { !SiblingWindow.claimed } }
            onMain { main.forceHdrDisplayForTest(false) }
        }
    }

    /**
     * #1986 (Reviewer D): while a NATIVE start waits for frame 1 to be shown, the item draws the EMBEDDED picture it
     * held. A picture change in that wait (a seek) may show the old picture for a few frames, but the hole must then
     * show the new one. Uniform synthetic 10-bit PQ pictures of two levels, on a Y4M stream (no decoder replaces them).
     * Both levels are judged against reference captures of each one shown NATIVE through the same path (the Fold's
     * capture of its Pq10 sibling is far brighter than the SDR picture: the Mini's run, 251-254 vs 158), never
     * against EMBEDDED values, and neither reference may clip.
     */
    @Test
    fun aPictureChangeWhileNativeStartsIsWhatTheHoleShows() {
        onMain { OvtNativeTest.allowSdrNativeForTest(true) } // as AT1: an SDR NATIVE start stays on the window
        TestLaunch.scenario().use { scenario ->
            var activity: MainActivity? = null
            scenario.onActivity { activity = it }
            val main = activity!!
            openWithTestPicture(main, "levels.y4m", bits = 10, code = OLD_CODE)
            forceHdrDisplay(main)
            keys.awaitFocus(main)
            requireHdrOutput(main, on = false)

            // References: each level shown NATIVE, settled (the same capture path as the check below).
            keys.type(KeyEvent.KEYCODE_H, KeyEvent.KEYCODE_CTRL_LEFT, KeyInjector.CTRL)
            awaitNative(main, "(references)")
            val oldLuma = nativeReference(main, OLD_CODE)
            val newLuma = nativeReference(main, NEW_CODE)
            Log.i(TAG, "OVT: SiblingSurfaceTest picture change: NATIVE references old $oldLuma new $newLuma")
            if (maxOf(oldLuma, newLuma) >= CLIP_LUMA) {
                throw AssertionError(
                    "a NATIVE reference clips (old $oldLuma new $newLuma, limit $CLIP_LUMA): a stale picture could " +
                        "hide there; pick lower test levels ${state(main)}",
                )
            }
            if (abs(newLuma - oldLuma) < LEVEL_GAP) {
                throw AssertionError("the two levels are too close NATIVE: old $oldLuma new $newLuma ${state(main)}")
            }
            keys.type(KeyEvent.KEYCODE_H, KeyEvent.KEYCODE_CTRL_LEFT, KeyInjector.CTRL) // EMBEDDED again
            waitUntil("the claim is dropped (references)", detail = { state(main) }) {
                onMain { !SiblingWindow.claimed }
            }
            onMain { main.showTestPictureForTest(10, OLD_CODE) }
            SystemClock.sleep(SETTLE_MS) // EMBEDDED draws the old picture: the one the start holds

            keys.type(KeyEvent.KEYCODE_H, KeyEvent.KEYCODE_CTRL_LEFT, KeyInjector.CTRL)
            waitUntil("PictureHost claims the sibling's window", detail = { state(main) }) {
                onMain { SiblingWindow.claimed }
            }
            onMain { main.showTestPictureForTest(10, NEW_CODE) } // the seek, while frame 1 is on its way
            awaitNative(main, "(after the picture change)")
            // The Mini's 0008 run, 1 of 5: the hole showed the old level 500 ms after nativeActive. Told apart here:
            // the renderer must present the new picture (a stale NATIVE frame otherwise), then the display must show
            // it within PICTURE_SHOWN_MS of that, sampled with no redraws (an early sample otherwise, timed).
            val generations = awaitNativePictureCurrent(main, "the new picture")
            val presentedAt = SystemClock.uptimeMillis()
            // Each capture's start and end after presentedAt: screencap itself takes hundreds of ms on a phone, so
            // the time to the display is at most the start of the capture that showed the new picture plus its length.
            val timings = mutableListOf<String>()

            fun timedLuma(): Int {
                val start = SystemClock.uptimeMillis() - presentedAt
                val value = centreLuma(main)
                timings += "$start-${SystemClock.uptimeMillis() - presentedAt}ms:$value"
                return value
            }
            var luma = timedLuma()
            while (!showsNew(luma, newLuma, oldLuma) && SystemClock.uptimeMillis() < presentedAt + PICTURE_SHOWN_MS) {
                luma = timedLuma()
            }
            val after = SystemClock.uptimeMillis() - presentedAt
            Log.i(
                TAG,
                "OVT: SiblingSurfaceTest picture change: old $oldLuma new $newLuma NATIVE shows $luma " +
                    "(${timings.size} capture(s) ${timings.joinToString(" ")}, ${after}ms after the item learned " +
                    "the renderer presented it; $generations)",
            )
            if (!showsNew(luma, newLuma, oldLuma)) {
                throw AssertionError(
                    "the hole shows $luma, not the new picture ($newLuma; the old one was $oldLuma, both NATIVE " +
                        "references), ${after}ms after the renderer presented it ($generations) ${state(main)}",
                )
            }
            requireFirstFrameKnown(main, "picture change")

            keys.type(KeyEvent.KEYCODE_H, KeyEvent.KEYCODE_CTRL_LEFT, KeyInjector.CTRL) // HDR output off again
            waitUntil("the claim is dropped", detail = { state(main) }) { onMain { !SiblingWindow.claimed } }
            onMain { main.forceHdrDisplayForTest(false) }
        }
    }

    /**
     * Shows a uniform 10-bit [code] picture while NATIVE, waits until the renderer presented it, and returns the
     * median centre luma of [REFERENCE_CAPTURES] captures after [SETTLE_MS].
     */
    private fun nativeReference(
        main: MainActivity,
        code: Int,
    ): Int {
        onMain { main.showTestPictureForTest(10, code) }
        awaitNativePictureCurrent(main, "the reference $code")
        SystemClock.sleep(SETTLE_MS)
        val took = mutableListOf<Long>()
        val lumas =
            List(REFERENCE_CAPTURES) {
                val start = SystemClock.uptimeMillis()
                centreLuma(main).also { took += SystemClock.uptimeMillis() - start }
            }
        Log.i(TAG, "OVT: SiblingSurfaceTest reference $code: lumas $lumas, screencap took ${took.joinToString()} ms")
        return lumas.sorted()[REFERENCE_CAPTURES / 2]
    }

    /** Waits until the last NATIVE present drew the picture shown (picture= equals nativePicture=); returns both. */
    private fun awaitNativePictureCurrent(
        main: MainActivity,
        what: String,
    ): String {
        var generations = ""
        waitUntil("the renderer presents $what NATIVE", detail = { "$generations ${state(main)}" }) {
            val picture = main.shellValueNow("pictureStateForTest").toString()
            val current = Regex(" picture=(\\d+)").find(picture)?.groupValues?.get(1)
            val drawn = Regex("nativePicture=(\\d+)").find(picture)?.groupValues?.get(1)
            generations = "picture=$current nativePicture=$drawn"
            current != null && current != "0" && current == drawn
        }
        return generations
    }

    // AT2: in NATIVE HDR mode a rotation keeps Selection.frame and the zoom, and the sibling re-attaches: PictureHost
    // claims the resized (or new) window again, the renderer presents to it and the hole is cut again. MainActivity
    // handles the rotation itself (configChanges), so the Activity stays and the Surface only resizes.
    @Test
    fun at2RotationKeepsFrameAndZoomAndTheSiblingReattaches() {
        // The hand-over, also on a GPU without a 10-bit window config (the emulators): an SDR NATIVE start stays on the
        // window (Reviewer D's conditions on #1826); tearDown's resetHdr() clears the switch.
        onMain { OvtNativeTest.allowSdrNativeForTest(true) }
        TestLaunch.scenario().use { scenario ->
            var activity: MainActivity? = null
            scenario.onActivity { activity = it }
            val main = activity!!
            openDecoded(main, PQ_CLIP)
            forceHdrDisplay(main)
            keys.awaitFocus(main)
            keys.leaveTouchMode(main) // Right is a DPAD key: in touch mode the first one is consumed
            requireHdrOutput(main, on = false)
            keys.type(KeyEvent.KEYCODE_H, KeyEvent.KEYCODE_CTRL_LEFT, KeyInjector.CTRL)
            waitUntil("HDR output is on", detail = { state(main) }) { main.shellValueNow("hdrOutputForTest") == true }
            awaitNative(main, "before the rotation")

            // A frame and a zoom that are not the defaults: the next frame (Right) and 200 % (Ctrl+2). The values are
            // compared as the shell reports them (the zoom is in device pixels per sample, so it depends on the DPR).
            val initial = main.shellValueNow("viewStateForTest").toString()
            keys.type(KeyEvent.KEYCODE_DPAD_RIGHT)
            keys.type(KeyEvent.KEYCODE_2, KeyEvent.KEYCODE_CTRL_LEFT, KeyInjector.CTRL)
            val (initialFrame, initialZoom) = viewParts(initial)
            waitUntil("another frame, zoomed in", detail = { "was $initial, ${state(main)}" }) {
                val (frame, zoom) = viewParts(main.shellValueNow("viewStateForTest").toString())
                frame != null && zoom != null && frame != initialFrame && zoom != initialZoom
            }
            awaitNative(main, "at the new frame and zoom")
            val view = main.shellValueNow("viewStateForTest").toString()
            val claims = onMain { SiblingWindow.claimsForTest }
            val orientation = onMain { main.resources.configuration.orientation }
            val rotation = onMain { main.hdrSurfaceView.display.rotation }
            try {
                // The display itself: API 36 ignores requestedOrientation on large screens (HdrSurfaceGeometryTest).
                if (!instrumentation.uiAutomation.setRotation((rotation + 1) % 4)) throw AssertionError("rotate the display")
                waitUntil("the configuration change completed", SHELL_TIMEOUT_MS) {
                    onMain { main.resources.configuration.orientation } != orientation
                }
                screenshot("rotated")
                if (onMain { main.hdrSurfaceView.pictureVisible }) {
                    awaitNative(main, "after the rotation")
                } else {
                    // A phone in landscape may leave the Picture panel no room (#1616): the sibling is GONE and the
                    // host lets the window go. The re-attach is then checked after rotating back.
                    val sw = onMain { main.resources.configuration.smallestScreenWidthDp }
                    if (sw >= PHONE_SW_DP) throw AssertionError("the sibling is hidden on a large screen ${state(main)}")
                    waitUntil("the host lets the hidden sibling's window go", detail = { state(main) }) {
                        !SiblingWindow.nativeRendererHoldsWindow()
                    }
                }
                checkView(main, view, "after the rotation")
                if (onMain { resumedMainActivity() } !== main) throw AssertionError("the Activity was recreated by the rotation")

                if (!instrumentation.uiAutomation.setRotation(rotation)) throw AssertionError("rotate back")
                waitUntil("the configuration change back completed", SHELL_TIMEOUT_MS) {
                    onMain { main.resources.configuration.orientation } == orientation
                }
                awaitNative(main, "after rotating back")
                checkView(main, view, "after rotating back")
            } finally {
                instrumentation.uiAutomation.setRotation(UiAutomation.ROTATION_UNFREEZE)
            }
            val reclaims = onMain { SiblingWindow.claimsForTest } - claims
            Log.i(TAG, "OVT: SiblingSurfaceTest AT2 PASS $view reclaims=$reclaims ${state(main)}")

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
        TestLaunch.scenario().use { scenario ->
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
            waitUntil("HDR output is on", detail = { state(main) }) { main.shellValueNow("hdrOutputForTest") == true }
            // The claim, the render error and the release, from the transitions themselves: on the emulator the claim
            // lasts about 50 ms, too short to be seen by polling.
            val end = SystemClock.uptimeMillis() + M1_WATCH_MS
            while (SystemClock.uptimeMillis() < end) {
                if (SiblingWindow.nativeRendererPresented()) {
                    throw AssertionError("a frame was presented to the sibling from a picture NATIVE cannot draw ${state(main)}")
                }
                if (main.shellValueNow("pictureStateForTest").toString().contains("nativeActive=true")) {
                    throw AssertionError("the hole was cut over a picture NATIVE cannot draw ${state(main)}")
                }
                SystemClock.sleep(POLL_MS)
            }
            waitUntil("the host lets the window go after the render error", detail = { state(main) }) {
                onMain { !SiblingWindow.claimed } && !SiblingWindow.nativeRendererHoldsWindow()
            }
            val claims = onMain { SiblingWindow.claimsForTest } - claimsBefore
            if (claims < 1) throw AssertionError("the host never claimed the sibling ${state(main)}")
            val picture = main.shellValueNow("pictureStateForTest").toString()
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
        waitUntil("the shell is ready", SHELL_TIMEOUT_MS) { main.shellValueNow("dialogOpen") == false }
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
        waitUntil("the shell is ready", SHELL_TIMEOUT_MS) { main.shellValueNow("dialogOpen") == false }
        waitUntil("the natives are registered") { SiblingWindow.nativesReady }
        onMain { main.filePicker.open(document(name), persist = false) }
        waitUntil("the document is open", SHELL_TIMEOUT_MS) { OvtSession.current?.displayName == name }
        waitUntil("the sibling is shown over the picture area", SHELL_TIMEOUT_MS) {
            onMain { main.hdrSurfaceView.pictureVisible }
        }
        // The shell applies the test picture only to a host that exists (run 4: a picture set before the main panel's
        // PictureHost was made went nowhere, "test picture 12:2048 host=false no host").
        waitUntil("the Picture panel has its host", SHELL_TIMEOUT_MS, detail = { state(main) }) {
            main.shellValueNow("pictureStateForTest").toString().startsWith("hasPicture=")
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

    /** NATIVE is on: PictureHost holds the sibling's window, the renderer presents to it and the hole is cut. */
    private fun awaitNative(
        main: MainActivity,
        what: String,
    ) {
        waitUntil("PictureHost claims the sibling's window $what", SHELL_TIMEOUT_MS, detail = { state(main) }) {
            onMain { SiblingWindow.claimed && main.hdrSurfaceView.hostHoldsWindow }
        }
        waitUntil("the renderer presents to the sibling $what", detail = { state(main) }) {
            SiblingWindow.nativeRendererHoldsWindow() && SiblingWindow.nativeRendererPresented()
        }
        waitUntil("the hole is cut over the sibling $what", detail = { state(main) }) {
            main.shellValueNow("pictureStateForTest").toString().contains("nativeActive=true")
        }
    }

    /** The frame and zoom parts of viewStateForTest ("frame=<n> zoom=<z>"), null where one is missing. */
    private fun viewParts(view: String): Pair<String?, String?> {
        val fields = view.split(' ').mapNotNull { it.split('=', limit = 2).takeIf { kv -> kv.size == 2 } }.associate { it[0] to it[1] }
        return fields["frame"] to fields["zoom"]
    }

    private fun checkView(
        main: MainActivity,
        expected: String,
        what: String,
    ) {
        val now = main.shellValueNow("viewStateForTest").toString()
        if (now != expected) throw AssertionError("frame and zoom $what: $now, was $expected ${state(main)}")
    }

    private fun resumedMainActivity(): MainActivity? =
        ActivityLifecycleMonitorRegistry
            .getInstance()
            .getActivitiesInStage(Stage.RESUMED)
            .filterIsInstance<MainActivity>()
            .firstOrNull()

    private fun hasPicture(main: MainActivity): Boolean {
        main.shellValueNow("pictureStateForTest") // a fresh read; the value below may be one poll old
        SystemClock.sleep(POLL_MS)
        return main.shellValueNow("pictureStateForTest").toString().contains("hasPicture=true")
    }

    /**
     * The display as HDR PQ, for both sides: the app's DisplayCaps (View ▸ HDR output is enabled only on an HDR display,
     * and the emulator's is SDR, §11.10 WI-A.454 notes) and the sibling's (Kotlin DisplayCaps, which the host reads),
     * which the rotation's display change keeps (AT2; run 2 lost the claim there to the real SDR display).
     */
    private fun forceHdrDisplay(main: MainActivity) {
        onMain { main.forceHdrDisplayForTest(true) }
        waitUntil("View ▸ HDR output is enabled") { main.shellValueNow("hdrCapable") == true }
    }

    /** HDR output must start off (a test before this one must not have left it on), so Ctrl+H turns it on. */
    private fun requireHdrOutput(
        main: MainActivity,
        on: Boolean,
    ) {
        waitUntil("HDR output is ${if (on) "on" else "off"} before Ctrl+H", detail = { state(main) }) {
            main.shellValueNow("hdrOutputForTest") == on
        }
    }

    /**
     * #1986: runs [start] (a NATIVE start: Ctrl+H, or the popup closing), then captures the screen through `screencap`
     * as fast as it goes, from the start until [NO_BLACK_WATCH_MS] after the hole is cut (nativeActive), and fails on a
     * black picture area (all six patches darker than [BLACK_LUMA]), whose capture is kept as sibling-black-<n>.png.
     * Before the hole the item must show the held EMBEDDED picture, after it the sibling's frame. `screencap`, not
     * UiAutomation's screenshot, which on the Pixel Fold returns black for the PQ sibling (#1968 v6, Reviewer D).
     */
    private fun requireNoBlackStart(
        main: MainActivity,
        what: String,
        start: () -> Unit,
    ) {
        watchForBlack(main, what, "nativeActive turned true", start, MIDDLE_ROW) {
            main.shellValueNow("pictureStateForTest").toString().contains("nativeActive=true")
        }
        requireFirstFrameKnown(main, what)
    }

    /**
     * #1986, the way back: [start] withdraws NATIVE (a popup opens), and until [NO_BLACK_WATCH_MS] after the renderer
     * left the window and the hole is gone, no capture may show a black picture area. The hole must go with the
     * request, not frames later while the sibling is already hidden. Captures under the opened dialog show the dialog.
     */
    private fun requireNoBlackLeave(
        main: MainActivity,
        what: String,
        row: Double,
        area: IntArray,
        start: () -> Unit,
    ) {
        val leavesBefore = leaves(main)
        watchForBlack(main, what, "EMBEDDED again", start, row, area) {
            !SiblingWindow.nativeRendererHoldsWindow() &&
                !main.shellValueNow("pictureStateForTest").toString().contains("nativeActive=true")
        }
        // Reviewer D: what the item drew in the frame that left NATIVE, from the renderer itself (PictureHost's
        // nativeLeaves): the hole goes in that frame, so it must have drawn the picture, not its bare background.
        var after = leaves(main)
        waitUntil("the leave is reported ($what)", detail = { state(main) }) {
            after = leaves(main)
            after.second > leavesBefore.second
        }
        Log.i(TAG, "OVT: SiblingSurfaceTest $what: leaves ${after.first}/${after.second} drawn (row $row)")
        val holeOff =
            Regex("hole_off_while_native=(\\d+)")
                .find(main.shellValueNow("pictureStateForTest").toString())
                ?.groupValues
                ?.get(1)
        if (holeOff != "0") {
            throw AssertionError(
                "$what: hole_off_while_native=$holeOff, frames with the hole off while the surface was still " +
                    "NATIVE (#1986, Reviewer D) ${state(main)}",
            )
        }
        if (after.second != leavesBefore.second + 1 || after.first != after.second) {
            throw AssertionError(
                "$what: the frame that left NATIVE drew ${after.first - leavesBefore.first} of " +
                    "${after.second - leavesBefore.second} (#1986, the way back) ${state(main)}",
            )
        }
    }

    /**
     * #1986 (Reviewer D): a popup opened and closed at once, within the sibling's hide delay (AndroidShell reports a
     * hide six swapped frames late). The show cancels the hide, and NATIVE must start again through the first-frame
     * gate: no black capture, and frame 1 known as shown, never the old buffer taken as current. On a fast device the
     * two keys may land after the hide went out; the log says which (cancelled hides before and after).
     */
    private fun requireCleanQuickPopup(
        main: MainActivity,
        popup: PopupDriver,
        area: IntArray,
    ) {
        val cancelled = main.shellValueNow("cancelledHidesForTest")
        val leavesBefore = leaves(main).second
        val startAt = SystemClock.uptimeMillis()
        val start = {
            popup.open()
            SystemClock.sleep(QUICK_POPUP_GAP_MS) // long enough to withdraw NATIVE, short of the hide delay
            popup.close()
        }
        // NATIVE again: one snapshot of pictureStateForTest (its fields come from one renderer report) after the leave,
        // with the hole cut and frame 1 settled. The Mini's 0011 run read nativeActive and leaves= in two reads, so a
        // pre-leave nativeActive=true passed with the restart still pending. A restart that never settles fails at the
        // watch's timeout. A popup too quick to withdraw NATIVE at all settles without a leave after a while.
        watchForBlack(main, "${popup.name} opened and closed at once", "NATIVE again", start, popup.row, area) {
            val picture = main.shellValueNow("pictureStateForTest").toString()
            val left = (leavesIn(picture)?.second ?: 0) > leavesBefore
            !popup.isOpen() &&
                picture.contains("nativeActive=true") &&
                FIRST_SETTLED.containsMatchIn(picture) &&
                (left || SystemClock.uptimeMillis() > startAt + QUICK_POPUP_LEAVE_MS)
        }
        Log.i(
            TAG,
            "OVT: SiblingSurfaceTest quick popup: cancelled hides $cancelled -> " +
                "${main.shellValueNow("cancelledHidesForTest")}, leaves $leavesBefore -> ${leaves(main).second}",
        )
        requireFirstFrameKnown(main, "popup opened and closed at once")
    }

    /** PictureHost's "<drawn>/<leaves>" from pictureStateForTest's leaves=. */
    private fun leaves(main: MainActivity): Pair<Int, Int> =
        leavesIn(main.shellValueNow("pictureStateForTest").toString())
            ?: throw AssertionError("pictureStateForTest has no leaves= ${state(main)}")

    private fun leavesIn(picture: String): Pair<Int, Int>? =
        Regex("leaves=(\\d+)/(\\d+)").find(picture)?.let { it.groupValues[1].toInt() to it.groupValues[2].toInt() }

    /**
     * Reviewer D: the Keyboard map covers the middle of the picture, the row the starts sample. Opens it once while
     * EMBEDDED and reads how far it reaches over the Picture area (AndroidShell's popupRowsForTest: "top,bottom" as
     * fractions of the area's height, "" when it isn't over it).
     */
    private fun keyboardMapRows(main: MainActivity): String {
        keys.type(KeyEvent.KEYCODE_SLASH, KeyEvent.KEYCODE_SHIFT_LEFT, KeyInjector.SHIFT)
        waitUntil("the Keyboard map is open (scouting)") { main.shellValueNow("dialogOpen") == true }
        SystemClock.sleep(SETTLE_MS) // its enter transition
        val rows = main.shellValueNow("popupRowsForTest").toString()
        keys.type(KeyEvent.KEYCODE_ESCAPE)
        waitUntil("the Keyboard map is closed (scouting)") { main.shellValueNow("dialogOpen") == false }
        return rows
    }

    /**
     * A row of the picture (a fraction of its shown height) at least [ROW_MARGIN] of the area clear of the popup's
     * [rows]: near the top or near the bottom, whichever is farther from it.
     */
    private fun rowClearOf(
        rows: String,
        area: IntArray,
    ): Double? {
        val (top, bottom) = if (rows.contains(",")) rows.split(",").map { it.toDouble() } else listOf(2.0, -1.0)
        val row =
            listOf(EDGE_ROW, 1 - EDGE_ROW)
                .filter { row ->
                    val at = areaFraction(area, row)
                    at < top - ROW_MARGIN || at > bottom + ROW_MARGIN
                }.maxByOrNull { row ->
                    val at = areaFraction(area, row)
                    minOf(kotlin.math.abs(at - top), kotlin.math.abs(at - bottom))
                }
        Log.i(TAG, "OVT: SiblingSurfaceTest Keyboard map over Picture area rows $rows: clear row ${row ?: "none"}")
        return row
    }

    /** What the way-back loop opens and closes, and the picture row its captures sample. */
    private class PopupDriver(
        val name: String,
        val row: Double,
        val open: () -> Unit,
        val close: () -> Unit,
        val isOpen: () -> Boolean,
    )

    /**
     * The Keyboard map, sampled on [clearRow], where one is clear of it. On a screen where it covers the whole picture
     * (CI's 320x640 emulator), AndroidShell's 8x8 test popup in the window's corner instead: any popup withdraws
     * NATIVE on Android (§11.5.5 item 3), and the middle row stays in view. Logged either way, never skipped.
     */
    private fun popupFor(
        main: MainActivity,
        clearRow: Double?,
    ): PopupDriver {
        val driver =
            if (clearRow != null) {
                PopupDriver(
                    "Keyboard map",
                    clearRow,
                    open = { keys.type(KeyEvent.KEYCODE_SLASH, KeyEvent.KEYCODE_SHIFT_LEFT, KeyInjector.SHIFT) },
                    close = { keys.type(KeyEvent.KEYCODE_ESCAPE) },
                    isOpen = { main.shellValueNow("dialogOpen") == true },
                )
            } else {
                PopupDriver(
                    "test popup",
                    MIDDLE_ROW,
                    open = { onMain { main.testPopupForTest(true) } },
                    close = { onMain { main.testPopupForTest(false) } },
                    isOpen = { main.shellValueNow("testPopupOpenForTest") == true },
                )
            }
        Log.i(TAG, "OVT: SiblingSurfaceTest way-back popup: ${driver.name}, sampled on picture row ${driver.row}")
        return driver
    }

    /** The sibling's on-screen rect, "left, top, width, height" in pixels. */
    private fun siblingArea(main: MainActivity): IntArray =
        onMain {
            val at = IntArray(2)
            main.hdrSurfaceView.getLocationOnScreen(at)
            intArrayOf(at[0], at[1], main.hdrSurfaceView.width, main.hdrSurfaceView.height)
        }

    /** A row of the shown picture (a fraction of its height) as a fraction of the sibling's (Picture area's) height. */
    private fun areaFraction(
        area: IntArray,
        row: Double,
    ): Double {
        val width = area[2]
        val height = area[3]
        val shownHeight = minOf(width.toDouble(), height * CLIP_ASPECT) / CLIP_ASPECT
        return ((height - shownHeight) / 2 + shownHeight * row) / height
    }

    /**
     * Runs [start], then captures the screen as fast as it goes until [NO_BLACK_WATCH_MS] after [settled] first held,
     * and fails on a black picture area (all six patches darker than [BLACK_LUMA]), kept as sibling-black-<n>.png.
     */
    private fun watchForBlack(
        main: MainActivity,
        what: String,
        settledName: String,
        start: () -> Unit,
        row: Double = MIDDLE_ROW,
        area: IntArray? = null,
        settled: () -> Boolean,
    ) {
        start()
        val timeout = SystemClock.uptimeMillis() + TIMEOUT_MS
        var settledAt = 0L
        var shots = 0
        var before = 0
        while (settledAt == 0L || SystemClock.uptimeMillis() < settledAt + NO_BLACK_WATCH_MS) {
            if (SystemClock.uptimeMillis() > timeout) {
                throw AssertionError("timed out waiting until $settledName ($what) ${state(main)}")
            }
            val shot = screencap() ?: throw AssertionError("screencap gave no picture ($what)")
            ++shots
            if (settledAt == 0L) ++before
            val luma = patchesIn(main, shot, row, area).map { (r, g, b) -> (r + g + b) / 3 }
            if (luma.max() < BLACK_LUMA) {
                save(shot, "black-${++blackShots}")
                throw AssertionError(
                    "$what: the picture area is black in capture $shots (screencap; " +
                        "${if (settledAt == 0L) "before" else "after"} $settledName, #1986): luma $luma " +
                        state(main),
                )
            }
            if (settledAt == 0L && settled()) settledAt = SystemClock.uptimeMillis()
        }
        Log.i(
            TAG,
            "OVT: SiblingSurfaceTest $what: $shots captures (screencap, row $row), $before before $settledName, " +
                "none black",
        )
    }

    /**
     * #1986 (Reviewer D): how frame 1 counted as shown (pictureStateForTest's first=). Where the EGL display lists
     * EGL_ANDROID_get_frame_timestamps, only "shown" (its composition time) passes: any fallback there means our own
     * timestamp setup failed, the race this check must catch. "assumed-invalid" (the compositor cannot tell) is
     * accepted but counted in the log; if it shows up in normal runs, the wait is too long. Without the extension,
     * "assumed-no-timestamps" (the 4-present fallback) passes.
     */
    private fun requireFirstFrameKnown(
        main: MainActivity,
        what: String,
    ) {
        val first =
            main
                .shellValueNow("pictureStateForTest")
                .toString()
                .substringAfter(" first=", "")
                .substringBefore(' ')
        val ext = eglListsFrameTimestamps()
        if (ext) ++firstFrameChecks
        if (first == "assumed-invalid") ++invalidFirstFrames
        Log.i(
            TAG,
            "OVT: SiblingSurfaceTest $what: first=$first ext=$ext assumed-invalid so far $invalidFirstFrames of " +
                "$firstFrameChecks",
        )
        if (ext && 2 * invalidFirstFrames > firstFrameChecks) {
            // Reviewer D (#2002): an occasional assumed-invalid is the compositor's own answer, but most starts coming
            // out invalid means the timestamps are not working here, and the present-count fallback would hide that.
            throw AssertionError(
                "$what: $invalidFirstFrames of $firstFrameChecks NATIVE starts counted frame 1 as assumed-invalid " +
                    "with EGL_ANDROID_get_frame_timestamps listed: more than half ${state(main)}",
            )
        }
        val accepted = if (ext) setOf("shown", "assumed-invalid") else setOf("assumed-no-timestamps")
        if (first !in accepted) {
            throw AssertionError(
                "$what: frame 1 counted as shown by '$first' with EGL_ANDROID_get_frame_timestamps " +
                    "${if (ext) "listed" else "not listed"} ${state(main)}",
            )
        }
    }

    /** Whether the default EGL display lists EGL_ANDROID_get_frame_timestamps (the app's process, its EGL). */
    private fun eglListsFrameTimestamps(): Boolean {
        val display = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY)
        val version = IntArray(2)
        if (display == EGL14.EGL_NO_DISPLAY || !EGL14.eglInitialize(display, version, 0, version, 1)) {
            throw AssertionError("no EGL display to read the extensions from")
        }
        // No eglTerminate: the display is the process's, shared with Qt and the renderer.
        val extensions = EGL14.eglQueryString(display, EGL14.EGL_EXTENSIONS).orEmpty().split(' ')
        return "EGL_ANDROID_get_frame_timestamps" in extensions
    }

    /** The luma at the centre of the sibling's on-screen rectangle, through `screencap`. */
    private fun showsNew(
        luma: Int,
        newLuma: Int,
        oldLuma: Int,
    ) = abs(luma - newLuma) <= LEVEL_TOLERANCE && abs(luma - newLuma) < abs(luma - oldLuma)

    private fun centreLuma(main: MainActivity): Int {
        val shot = screencap() ?: throw AssertionError("screencap gave no picture")
        val (x, y) =
            onMain {
                val at = IntArray(2)
                main.hdrSurfaceView.getLocationOnScreen(at)
                (at[0] + main.hdrSurfaceView.width / 2) to (at[1] + main.hdrSurfaceView.height / 2)
            }
        val p = shot.getPixel(x.coerceIn(0, shot.width - 1), y.coerceIn(0, shot.height - 1))
        return (((p shr 16) and 0xFF) + ((p shr 8) and 0xFF) + (p and 0xFF)) / 3
    }

    /** The screen through `screencap -p` (SurfaceFlinger's capture, run by the shell). */
    private fun screencap(): Bitmap? =
        runCatching {
            val fd = instrumentation.uiAutomation.executeShellCommand("screencap -p")
            ParcelFileDescriptor.AutoCloseInputStream(fd).use { BitmapFactory.decodeStream(it) }
        }.getOrNull()

    /** The six patch centres of the fitted pq_patches_1000 picture in [shot], on the middle row, as (r, g, b). */
    private fun patchesIn(
        main: MainActivity,
        shot: Bitmap,
        row: Double = MIDDLE_ROW,
        fixedArea: IntArray? = null,
    ): List<Triple<Int, Int, Int>> {
        val area = fixedArea ?: siblingArea(main)
        val (left, top, width, height) = area.toList()
        val shown = minOf(width.toDouble(), height * CLIP_ASPECT)
        val x0 = left + (width - shown) / 2
        val y = (top + height * areaFraction(area, row)).toInt().coerceIn(0, shot.height - 1)
        return (0 until 6).map { i ->
            val x = (x0 + shown * (2 * i + 1) / 12).toInt().coerceIn(0, shot.width - 1)
            val p = shot.getPixel(x, y)
            Triple((p shr 16) and 0xFF, (p shr 8) and 0xFF, p and 0xFF)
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
        val patches = patchesIn(main, shot)
        Log.i(TAG, "OVT: SiblingSurfaceTest $what patches: $patches")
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
        save(bitmap, name)
        return bitmap
    }

    private fun save(
        bitmap: Bitmap,
        name: String,
    ) {
        val dir = context.getExternalFilesDir(null) ?: return
        File(dir, "sibling-$name.png").outputStream().use { bitmap.compress(Bitmap.CompressFormat.PNG, 100, it) }
        Log.i(TAG, "OVT: SiblingSurfaceTest screenshot ${File(dir, "sibling-$name.png")}")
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
        return "$sibling hdrCapable=${main.shellValueNow("hdrCapable")} hdrOutput=${main.shellValueNow("hdrOutputForTest")} " +
            "picture={${main.shellValueNow("pictureStateForTest")}} diagnostics={${main.shellValueNow("diagnosticsForTest")}} " +
            "view={${main.shellValueNow("viewStateForTest")}} allow_sdr_native=${if (OvtNativeTest.sdrNativeAllowedForTest()) 1 else 0}"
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
        const val PHONE_SW_DP = 600 // below it, a landscape phone may give the Picture panel no room (#1616)
        const val PQ_CLIP = "pq_patches_1000.mp4" // 1920x1080 HEVC Main 10, BT.2020 PQ, 3 frames, CC0
        const val CLIP_ASPECT = 16.0 / 9.0
        const val M1_CODE = 2048 // 12-bit limited PQ, mid level; refused before it is drawn
        const val GREY_SPREAD = 40
        const val MIN_STEP = 20
        const val TAG = "OVT"
        const val POPUP_STARTS = 4 // each closing popup is a NATIVE start on a new window
        const val NO_BLACK_WATCH_MS = 500L
        const val QUICK_POPUP_GAP_MS = 150L
        val FIRST_SETTLED = Regex(" first=(shown|assumed-[a-z-]+) ") // frame 1 known: not "", "none" or "pending"
        const val QUICK_POPUP_LEAVE_MS = 2_000L // a quick popup that never withdrew NATIVE: settled without a leave
        const val MIDDLE_ROW = 0.5 // the patches' row in the picture, as a fraction of its shown height
        const val EDGE_ROW = 0.05 // the way back under a popup: near the top (or 1 - this, near the bottom)
        const val ROW_MARGIN = 0.03 // of the Picture area's height, between the sampled row and the popup
        const val OLD_CODE = 300 // 10-bit limited PQ levels (about 10 and 140 cd/m²), apart and below a capture's clip
        const val NEW_CODE = 520
        const val CLIP_LUMA = 250 // a NATIVE reference at or above it may be clipped
        const val REFERENCE_CAPTURES = 3
        const val LEVEL_GAP = 40
        const val PICTURE_SHOWN_MS = 1_000L // from the renderer's present of the new picture to the display (#1986)
        const val LEVEL_TOLERANCE = 16 // EMBEDDED and NATIVE draw the same level within this (#1968's rows: ±1)
        const val BLACK_LUMA = 8 // the six patches' darkest is 1 cd/m², well above it on every tone mapping
    }
}
