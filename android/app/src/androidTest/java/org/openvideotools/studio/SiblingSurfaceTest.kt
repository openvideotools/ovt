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
import android.os.Build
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
import org.junit.Assume.assumeTrue
import org.junit.Before
import org.junit.Rule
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
    // WI-A.464's player hides the system bars, and Android's one-time "Viewing full screen" hint then takes the
    // focus (CI's first alone-2 run). The rule keeps it away for each test and puts the setting back afterwards.
    @get:Rule
    val immersiveHint = ImmersiveHintRule()

    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val keys = KeyInjector(instrumentation)
    private val context: Context = instrumentation.targetContext
    private val provider = ComponentName(context, TestDocumentsProvider::class.java)
    private val documents = File(context.cacheDir, TestDocumentsProvider.DIR_NAME)
    private var blackShots = 0
    private val referenceReadbacks = mutableMapOf<Int, String>() // nativeReference's readback per code (#2051's red)
    private var startedAt = 0L // #2061: when watchForBlack's start ran, for requireFirstFrameKnown's failure
    private var invalidFirstFrames = 0 // first=assumed-invalid, counted in the log (Reviewer D)
    private var firstFrameChecks = 0 // requireFirstFrameKnown calls where the extension is listed

    @Before
    fun setUp() {
        // #2061, #1989: a probe or diagnostic left on by a test that died (Reviewer D).
        for (prop in DEBUG_PROPS) shellOutput("setprop $prop 0")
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
        // #2061 (Reviewer D): debug.* properties last until the device reboots, so the probe and #1989's diagnostic
        // are off after every test.
        for (prop in DEBUG_PROPS) {
            shellOutput("setprop $prop 0")
            val value = shellOutput("getprop $prop").trim()
            Log.i(TAG, "OVT: SiblingSurfaceTest $prop=$value after the test")
            if (value != "0") throw AssertionError("$prop is '$value' after the test, not 0")
        }
    }

    /**
     * #1989: on an emulator AT1 must run in an instrumentation call of its own (its `<class>#<method>` line in
     * tools/android/instrumented_classes.txt), so in a fresh app process before anything has rotated. The Mini's
     * #1989 run 5 (issue-1989-result-7): after a rotation and back, the emulator (SwiftShader) drew 40 of 255 frames of
     * one app process wrong, every one [18-19, 128, 137, 206, 221, 255], through fresh renderers and 20 cache flushes,
     * then it cleared by itself; 0 of 250 in another rotating process, 0 of 200 without rotation, and the Pixel Fold
     * 0 of 500 (300 rotating). AT1 alone passed 20 of 20. So the class run (at2 first, by JUnit's method order) can
     * hand AT1 that fault: it keeps its full reference row, and runs where the fault does not reach it.
     */
    @Test
    fun at1PopupHidesTheSiblingAndClosingItBringsNativeBack() {
        if (isEmulator()) {
            val asked = InstrumentationRegistry.getArguments().getString("class").orEmpty()
            if (asked != "${SiblingSurfaceTest::class.java.name}#at1PopupHidesTheSiblingAndClosingItBringsNativeBack") {
                throw AssertionError(
                    "#1989: on an emulator AT1 runs only in an instrumentation call of its own " +
                        "(-e class <class>#<method>, as instrumented_classes.txt lists it), not with -e class '$asked'",
                )
            }
        }
        // The hand-over, also on a GPU without a 10-bit window config (the emulators): an SDR NATIVE start stays on the
        // window (Reviewer D's conditions on #1826); tearDown's resetHdr() clears the switch.
        onMain { OvtNativeTest.allowSdrNativeForTest(true) }
        TestLaunch.scenario().use { scenario ->
            var activity: MainActivity? = null
            scenario.onActivity { activity = it }
            val main = activity!!
            withoutDebugOverlay(main) { withSplineToneMap(main) { at1(main) } }
        }
    }

    private fun at1(main: MainActivity) {
        openDecoded(main, PQ_CLIP)
        forceHdrDisplay(main)
        keys.awaitFocus(main)

        // #1968 (Reviewer D): libovt-render reads every NATIVE frame back at the screenshot's sample points.
        val points = samplePoints(main)
        // #1989 (log only): the first NATIVE draw after frame 1 adds its passes, source planes and offscreen twins to
        // the readback lines from then on (render/src/surface/native_diag.h), so CI's failure message ("last frame")
        // says where patches drop out of the draw. Frame 1 itself is never delayed by it (Reviewer D).
        shellOutput("setprop $NATIVE_DIAG_PROP 1")
        onMain { OvtNativeTest.nativeReadbackPointsForTest(points.window) }
        pointsSize = "size=${points.sibling[2]}x${points.sibling[3]} " // the window the points are for (#1989)

        // NATIVE HDR mode: View ▸ HDR output (Ctrl+H).
        requireHdrOutput(main, on = false)
        // awaitFocus() above is the window focus; a rare lost Ctrl+H right after a busy Activity start is #1782.
        val nativeFrom = System.nanoTime() // CLOCK_MONOTONIC, as SurfaceFlinger's timestamps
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
        requirePqPatches(main, "native", "NATIVE", nativeFrom)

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
        val closedFrom = System.nanoTime()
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
        waitUntil("the hole is cut over the sibling again", detail = { state(main) }) {
            main.shellValueNow("pictureStateForTest").toString().contains("nativeActive=true")
        }
        requirePqPatches(main, "closed", "NATIVE after the popup", closedFrom)
        Log.i(TAG, "OVT: SiblingSurfaceTest AT1 PASS ${state(main)}")

        keys.type(KeyEvent.KEYCODE_H, KeyEvent.KEYCODE_CTRL_LEFT, KeyInjector.CTRL) // HDR output off again
        waitUntil("the claim is dropped", detail = { state(main) }) { onMain { !SiblingWindow.claimed } }
        onMain { main.forceHdrDisplayForTest(false) }
    }

    /**
     * WI-A.464 (§11.5.5 item 2, §11.5.8): in the player layout with NATIVE HDR on, the controls, each sheet (Info, Layers,
     * More) and the pinned cards are plain Qt Items over the sibling, so the sibling stays shown, PictureHost keeps
     * NATIVE (no leave), and on HDR hardware the output stays Pq10. AT2: each patch under a sheet is the sheet's blend
     * over the live picture ([SheetBlend], Reviewer D's accepted answer of #2055). Each state is held for the
     * `a464HoldMs` instrumentation argument (default 0) after its "OVT: A464 HOLD <state> start" line, for the device
     * run's `dumpsys SurfaceFlinger` (AT1's manual record, docs/acceptance/wi/WI-A.464.md). The emulator runs it with
     * allowSdrNativeForTest (SDR NATIVE, Srgb8).
     */
    @Test
    fun a464PlayerChromeKeepsNative() {
        onMain { OvtNativeTest.allowSdrNativeForTest(true) }
        TestLaunch.scenario(TestLaunch.PLAYER).use { scenario ->
            var activity: MainActivity? = null
            scenario.onActivity { activity = it }
            val main = activity!!
            withoutDebugOverlay(main) { withSplineToneMap(main) { withDarkTheme(main) { a464(main, broken = false) } } }
        }
    }

    /**
     * WI-A.464 (coordinator): AT2's checks must fail when the picture under a sheet is not the live sibling. Runs only
     * when asked (`-e a464Broken 1`), see [brokenVariants]. Logs "OVT: A464 BROKEN <variant> caught: <reason>".
     */
    @Test
    fun a464BrokenSheetIsCaught() {
        assumeTrue(
            "only with -e a464Broken 1",
            InstrumentationRegistry.getArguments().getString("a464Broken") == "1",
        )
        onMain { OvtNativeTest.allowSdrNativeForTest(true) }
        TestLaunch.scenario(TestLaunch.PLAYER).use { scenario ->
            var activity: MainActivity? = null
            scenario.onActivity { activity = it }
            val main = activity!!
            withoutDebugOverlay(main) { withSplineToneMap(main) { withDarkTheme(main) { a464(main, broken = true) } } }
        }
    }

    private fun a464(
        main: MainActivity,
        broken: Boolean,
    ) {
        val widthDp = onMain { main.resources.configuration.screenWidthDp }
        assumeTrue("the player layout applies below 1200 dp (window $widthDp dp)", widthDp < TestLaunch.PLAYER_MAX_DP)
        openDecoded(main, PQ_CLIP)
        waitUntil("the player holds the Picture panel", detail = { state(main) }) {
            main.shellValueNow("playerActive") == true
        }
        forceHdrDisplay(main)
        requireHdrOutput(main, on = false)
        onMain { main.setHdrOutputForTest(true) } // no key: the player's chrome is what this test is about
        waitUntil("HDR output is on", detail = { state(main) }) { main.shellValueNow("hdrOutputForTest") == true }
        // The Mini's first run: the Fold slept at its 60 s timeout during "cards" (a NATIVE leave). The run is long.
        onMain { main.window.addFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON) }
        val expectPq = !isEmulator() // the Pixel Fold's real HDR panel; the emulator's SDR NATIVE is Srgb8
        val hold = InstrumentationRegistry.getArguments().getString("a464HoldMs")?.toLongOrNull() ?: 0L
        try {
            player(main, "hidden")
            awaitNative(main, "in the player")
            requireNativeKept(main, "hidden", expectPq, leaves(main).second)
            val leavesBefore = leaves(main).second
            keys.awaitFocus(main) // closes the 16 KB App Compatibility dialog, whose dim halved the emulator's reference
            val clean = screenshot("a464-hidden") ?: throw AssertionError("no screenshot without the chrome")
            val cleanPatches = patchesIn(main, clean)
            Log.i(TAG, "OVT: A464 patches without the chrome $cleanPatches")
            if (!showsPqPatches(cleanPatches, null)) {
                throw AssertionError("A464: the reference screenshot does not show the PQ patches: $cleanPatches ${state(main)}")
            }
            if (broken) {
                brokenVariants(main, clean, expectPq, leavesBefore)
                return
            }
            val judged = mutableListOf<String>()
            for (s in A464_STATES) {
                player(main, s)
                judgeState(main, s, clean, expectPq, leavesBefore, judged)
                Log.i(TAG, "OVT: A464 HOLD $s start ${state(main)}")
                if (hold > 0) {
                    SystemClock.sleep(hold)
                    requireNativeKept(main, "$s, after the hold", expectPq, leavesBefore)
                }
                Log.i(TAG, "OVT: A464 HOLD $s end")
            }
            if (judged.isEmpty()) throw AssertionError("A464 AT2: no sheet covered a patch of the picture")
            player(main, "hidden")
            requireNativeKept(main, "after the sheets", expectPq, leavesBefore)
            Log.i(TAG, "OVT: SiblingSurfaceTest A464 PASS (AT2 judged: $judged) ${state(main)}")
        } finally {
            runCatching { player(main, "restore") }
            onMain { main.setHdrOutputForTest(false) }
            waitUntil("the claim is dropped", detail = { state(main) }) { onMain { !SiblingWindow.claimed } }
            onMain { main.forceHdrDisplayForTest(false) }
            onMain { main.window.clearFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON) }
        }
    }

    /**
     * The coordinator's and Reviewer D's proof (#2055) that AT2 fails on a picture that is not live under the sheet,
     * with the Info sheet open at full height (it covers the picture in every posture): "black", the sibling shows a flat black PQ picture (10-bit code 64) through the real
     * NATIVE path, and the blend check must fail; "hidden", the sibling is made INVISIBLE behind PictureHost's back, and
     * the NATIVE checks or the blend check must fail.
     */
    private fun brokenVariants(
        main: MainActivity,
        clean: Bitmap,
        expectPq: Boolean,
        leavesBefore: Int,
    ) {
        player(main, "infofull")
        val judged = mutableListOf<String>()
        judgeState(main, "infofull", clean, expectPq, leavesBefore, judged) // the real picture passes first
        if (judged.isEmpty()) throw AssertionError("A464: the Info sheet at full height covers no patch here")

        fun generation() = Regex(" picture=(\\d+)").find(main.shellValueNow("pictureStateForTest").toString())?.groupValues?.get(1)
        val before = generation()
        onMain { main.showTestPictureForTest(10, BLACK_CODE) }
        waitUntil("the black test picture is shown", detail = { state(main) }) { generation() != before && hasPicture(main) }
        SystemClock.sleep(2 * SETTLE_MS)
        onMain { main.redrawPictureForTest() }
        val black = screenshot("a464-broken-black") ?: throw AssertionError("no screenshot of the black variant")
        val blackVerdict = sheetBlend(main, "infofull (black picture)", clean, black)
        if (blackVerdict.isNullOrEmpty()) throw AssertionError("A464: a black picture under the Info sheet passed AT2")
        Log.i(TAG, "OVT: A464 BROKEN black caught: $blackVerdict")

        onMain { main.hdrSurfaceView.visibility = View.INVISIBLE }
        try {
            SystemClock.sleep(2 * SETTLE_MS)
            val hidden = screenshot("a464-broken-hidden") ?: throw AssertionError("no screenshot of the hidden variant")
            val reasons =
                listOfNotNull(
                    runCatching { requireNativeKept(main, "infofull (hidden sibling)", expectPq, leavesBefore) }
                        .exceptionOrNull()
                        ?.message,
                    runCatching { sheetBlend(main, "infofull (hidden sibling)", clean, hidden) }
                        .fold({ it?.takeIf { v -> v.isNotEmpty() } }, { it.message }),
                )
            if (reasons.isEmpty()) throw AssertionError("A464: a hidden sibling under the Info sheet passed")
            Log.i(TAG, "OVT: A464 BROKEN hidden caught: $reasons")
        } finally {
            onMain { main.hdrSurfaceView.visibility = View.VISIBLE }
        }
        Log.i(TAG, "OVT: SiblingSurfaceTest A464 BROKEN PASS (both variants caught)")
    }

    /** One chrome state: NATIVE kept (AT1's automated half), a screenshot, and for a sheet AT2's blend check. */
    private fun judgeState(
        main: MainActivity,
        s: String,
        clean: Bitmap,
        expectPq: Boolean,
        leavesBefore: Int,
        judged: MutableList<String>,
    ) {
        keys.awaitFocus(main) // no system dialog over the picture
        SystemClock.sleep(2 * SETTLE_MS) // the chrome's 150 ms fade, then a frame or two
        onMain { main.redrawPictureForTest() }
        val shot = screenshot("a464-$s") ?: throw AssertionError("no screenshot with $s")
        requireNativeKept(main, s, expectPq, leavesBefore)
        if (s !in A464_SHEETS.keys) return
        val verdict = sheetBlend(main, s, clean, shot) ?: return
        judged += s
        if (verdict.isNotEmpty()) throw AssertionError("A464 AT2, $s sheet: $verdict ${state(main)}")
    }

    /** "<state>:<seq>" into AndroidShell.playerRequestForTest, then waits until the chrome shows that state. */
    private fun player(
        main: MainActivity,
        s: String,
    ) {
        onMain { main.writeShellForTest("playerRequestForTest", "$s:${++playerRequests}") }
        val sheet = A464_SHEETS[s] ?: ""
        waitUntil("the player shows $s", detail = { "${main.shellValueNow("playerChromeForTest")} ${state(main)}" }) {
            val chrome = main.shellValueNow("playerChromeForTest").toString()
            chrome.startsWith("sheet=$sheet ") &&
                when (s) {
                    "hidden", "restore" -> chrome.contains("controls=false")
                    "cards" -> chrome.contains("controls=false") && chrome.endsWith("cards=frame,bitrate,issues,probe")
                    else -> chrome.contains("controls=true")
                } &&
                (sheet.isEmpty() || main.shellValueNow("playerSheetRectForTest").toString().isNotEmpty())
        }
    }

    private var playerRequests = 0

    /** AT1 (automated half): the sibling shown and held, the renderer presenting, the hole cut, no leave, Pq10. */
    private fun requireNativeKept(
        main: MainActivity,
        what: String,
        expectPq: Boolean,
        leavesBefore: Int,
    ) {
        val shown = onMain { main.hdrSurfaceView.visibility == View.VISIBLE && main.hdrSurfaceView.hostHoldsWindow }
        if (!shown) throw AssertionError("A464 $what: the sibling is not shown and held ${state(main)}")
        if (!SiblingWindow.claimed || !SiblingWindow.nativeRendererHoldsWindow() || !SiblingWindow.nativeRendererPresented()) {
            throw AssertionError("A464 $what: the renderer does not present to the sibling ${state(main)}")
        }
        val picture = main.shellValueNow("pictureStateForTest").toString()
        if (!picture.contains("nativeActive=true")) throw AssertionError("A464 $what: NATIVE is off ${state(main)}")
        if (expectPq && !picture.contains("encoding=Pq10")) throw AssertionError("A464 $what: not Pq10 ${state(main)}")
        val left = leavesIn(picture)?.second ?: -1
        if (left != leavesBefore) {
            throw AssertionError("A464 $what: NATIVE left and came back ($leavesBefore → $left leaves) ${state(main)}")
        }
    }

    /**
     * AT2 for the open sheet (blend, span and clipped patches, §11.10): null when the sheet
     * covers no patch column of the picture, "" when the blend holds, else why not. Each patch is read at its centre
     * column, on the rows where only the sheet's fill lies over the picture: inside the sheet (away from its rounded
     * edge), inside the picture, and clear of everything else the sheet draws (its texts' painted lines, its controls,
     * any opaque Rectangle: AndroidShell.sheetOccupiedForTest, from the items' own rectangles), as the median of those
     * rows in [shot] and at the same pixels in [clean]. The Mini's run 2 sampled the Layers chips (a +30 "blend").
     */
    private fun sheetBlend(
        main: MainActivity,
        s: String,
        clean: Bitmap,
        shot: Bitmap,
    ): String? {
        // The rectangle once it has settled: the same value twice, a few frames apart.
        var read = main.shellValueNow("playerSheetRectForTest").toString()
        waitUntil("the $s sheet's rectangle has settled", detail = { read }) {
            SystemClock.sleep(RECT_SETTLE_MS)
            val again = main.shellValueNow("playerSheetRectForTest").toString()
            (again == read).also { read = again }
        }
        val rect = read.split(",").mapNotNull { it.toDoubleOrNull() }
        if (rect.size != 6) throw AssertionError("A464 $s: no sheet rect ($read)")
        val occupied = sheetOccupied(main, s)
        val (left, top, width, height) = siblingArea(main).toList()
        val k = width / rect[4] // px per dp of the Picture panel's item
        val sheet = SheetBlend.Box(left + rect[0] * k, top + rect[1] * k, rect[2] * k, rect[3] * k)
        val shown = minOf(width.toDouble(), height * CLIP_ASPECT)
        val picture = SheetBlend.Box(left + (width - shown) / 2, top + (height - shown / CLIP_ASPECT) / 2, shown, shown / CLIP_ASPECT)
        val boxes = occupied.map { SheetBlend.Box(left + it.x * k, top + it.y * k, it.w * k, it.h * k) }
        // A bottom sheet (folded, below 600 dp) spans the picture's width. Pulled over the picture (Info at full height,
        // Layers, More) it must judge at least 3 patches, 2 of them unclipped (Reviewer D on #2059). Where it stays below
        // the picture (the 540 dp emulator's Layers and More) there is nothing to judge, but on the Fold, the HDR
        // device, it must always judge: the rule cannot switch itself off there.
        val overlapDp = (minOf(sheet.bottom, picture.bottom) - maxOf(sheet.y, picture.y)) / k
        val mustJudge = rect[2] >= rect[4] - 1 && s != "info" && (overlapDp >= MIN_OVERLAP_DP || !isEmulator())
        val reads =
            SheetBlend.patchReads(
                sheet,
                picture,
                boxes,
                edgeX = SHEET_EDGE_X_DP * k,
                edgeY = SHEET_EDGE_Y_DP * k,
                pad = OCCUPIED_PAD_DP * k,
                step = RUN_STEP_PX,
            )

        fun at(
            bitmap: Bitmap,
            x: Int,
            ys: List<Int>,
        ) = SheetBlend.median(
            ys.map { y ->
                val p = bitmap.getPixel(x.coerceIn(0, bitmap.width - 1), y.coerceIn(0, bitmap.height - 1))
                SheetBlend.Rgb((p shr 16) and 0xFF, (p shr 8) and 0xFF, p and 0xFF)
            },
        )
        val judged = reads.filter { it.rows.size >= RUN_MIN_SAMPLES }
        val geometry =
            "sheet $rect dp, picture y ${picture.y.toInt()}..${picture.bottom.toInt()} px, overlap ${overlapDp.toInt()} dp, " +
                "${occupied.size} occupied boxes, rows per patch ${reads.map { "${it.index + 1}:${it.rows.size}" }}"
        if (judged.isEmpty()) {
            if (mustJudge) throw AssertionError("A464 AT2, $s bottom sheet: no free fill over any patch ($geometry)")
            Log.i(TAG, "OVT: A464 AT2 $s: the sheet covers no patch where only its fill is ($geometry)")
            return null
        }
        val covered = judged.map { at(shot, it.x, it.rows) }
        val uncovered = judged.map { at(clean, it.x, it.rows) }
        val unclipped = uncovered.count { it.luma < SheetBlend.CLIP }
        Log.i(TAG, "OVT: A464 AT2 $s geometry: $geometry")
        if (mustJudge && (judged.size < 3 || unclipped < 2)) {
            throw AssertionError(
                "A464 AT2, $s bottom sheet: judged ${judged.size} patches, $unclipped unclipped, fewer than 3 and 2 " +
                    "($geometry)",
            )
        }
        val verdict = SheetBlend.verdict(uncovered, covered)
        // Reviewer D: the record needs, for each sheet, a run that judged at least 3 patches with at least 2 unclipped.
        Log.i(TAG, "OVT: A464 AT2 $s judged ${judged.size} patches, $unclipped unclipped")
        Log.i(
            TAG,
            "OVT: A464 AT2 $s patches ${judged.map { it.index + 1 }} without the sheet $uncovered, under it $covered, " +
                "expected ${uncovered.map { SheetBlend.blend(it) }}: " + (verdict ?: "blend OK"),
        )
        return verdict ?: ""
    }

    /** What the open sheet draws besides its fill (AndroidShell.sheetOccupiedForTest), in dp in the Picture panel's item. */
    private fun sheetOccupied(
        main: MainActivity,
        s: String,
    ): List<SheetBlend.Box> {
        fun measure(): String {
            val seq = "${++sheetMeasures}"
            onMain { main.writeShellForTest("sheetMeasureForTest", seq) }
            var value = ""
            waitUntil("the $s sheet's items are measured", detail = { value }) {
                value = main.shellValueNow("sheetOccupiedForTest").toString()
                value.startsWith("$seq|")
            }
            return value.substringAfter('|')
        }
        var last = measure()
        waitUntil("the $s sheet's items have settled", detail = { last }) {
            SystemClock.sleep(RECT_SETTLE_MS)
            val again = measure()
            (again == last).also { last = again }
        }
        return last.split(';').filter { it.isNotEmpty() }.map { box ->
            val v = box.split(',').map { it.toDouble() }
            SheetBlend.Box(v[0], v[1], v[2], v[3])
        }
    }

    private var sheetMeasures = 0

    /** Runs [block] in the dark theme (the sheets' fill AT2 assumes), the System theme again afterwards. */
    private fun withDarkTheme(
        main: MainActivity,
        block: () -> Unit,
    ) {
        waitUntil("the shell is ready", SHELL_TIMEOUT_MS) { main.shellValueNow("dialogOpen") == false }
        try {
            onMain { main.setThemeForTest("dark") }
            waitUntil("the dark theme") { main.shellValueNow("darkTheme") == true }
            block()
        } finally {
            onMain { main.setThemeForTest("system") } // the default (Settings "theme"), as WindowInsetsTest leaves it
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
     * show the new one. Uniform synthetic 10-bit PQ pictures of two levels, on a one-frame Y4M stream
     * whose own decoded picture is shown first (see [openWithTestPicture]).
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
            // #2061: the renderer reads every NATIVE frame back at the sibling's centre (centreLuma's point), so a
            // wrong level in the check below says whether it was drawn so or shown so. Each NATIVE frame waits for its
            // readback (debug-only and synchronous, as in AT1); resetHdr() in tearDown clears the points (Reviewer D).
            val centre = onMain { intArrayOf(main.hdrSurfaceView.width / 2, main.hdrSurfaceView.height / 2) }
            onMain { OvtNativeTest.nativeReadbackPointsForTest(centre) }

            // References: each level shown NATIVE, settled (the same capture path as the check below).
            keys.type(KeyEvent.KEYCODE_H, KeyEvent.KEYCODE_CTRL_LEFT, KeyInjector.CTRL)
            awaitNative(main, "(references)")
            val oldLuma = nativeReference(main, OLD_CODE)
            val newLuma = nativeReference(main, NEW_CODE)
            Log.i(TAG, "OVT: SiblingSurfaceTest picture change: NATIVE references old $oldLuma new $newLuma")
            if (maxOf(oldLuma, newLuma) >= CLIP_LUMA) {
                throw AssertionError(
                    "a NATIVE reference clips (old $oldLuma new $newLuma, limit $CLIP_LUMA): a stale picture could " +
                        "hide there; pick lower test levels; the renderer read back old " +
                        "'${referenceReadbacks[OLD_CODE]}' new '${referenceReadbacks[NEW_CODE]}' ${state(main)}",
                )
            }
            if (abs(newLuma - oldLuma) < LEVEL_GAP) {
                throw AssertionError(
                    "the two levels are too close NATIVE: old $oldLuma new $newLuma; the renderer read back " +
                        "old '${referenceReadbacks[OLD_CODE]}' new '${referenceReadbacks[NEW_CODE]}' (#2051's red) " +
                        state(main),
                )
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
            requireTestPictureDrawn(main, OvtNativeTest.nativeReadbackForTest().orEmpty(), "the new picture")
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
                        "references), ${after}ms after the renderer presented it ($generations); the renderer read " +
                        "back '${OvtNativeTest.nativeReadbackForTest().orEmpty()}' (#2061) ${state(main)}",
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
        // #2051's red (old 142 against the usual 60): what the renderer drew for this reference, next to what was shown.
        val drawn = OvtNativeTest.nativeReadbackForTest().orEmpty()
        referenceReadbacks[code] = drawn
        requireTestPictureDrawn(main, drawn, "the reference $code")
        Log.i(
            TAG,
            "OVT: SiblingSurfaceTest reference $code: lumas $lumas, screencap took ${took.joinToString()} ms, " +
                "the renderer read back '$drawn'",
        )
        return lumas.sorted()[REFERENCE_CAPTURES / 2]
    }

    /**
     * #2071: the renderer's readback [drawn] must name the test picture's inputs (BT.2020 primaries, PQ: src=6/12), so a
     * picture that is not the test's (the stream's own, src=3/1) fails as itself, never as a wrong level.
     */
    private fun requireTestPictureDrawn(
        main: MainActivity,
        drawn: String,
        what: String,
    ) {
        if (!drawn.contains("in{src=$TEST_PICTURE_SRC ")) {
            throw AssertionError(
                "$what: the renderer did not draw the test picture (in{src=$TEST_PICTURE_SRC ...} expected): '$drawn' " +
                    state(main),
            )
        }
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
        // As AT1 and AT2: on a GPU without a 10-bit window config (the emulators) the Srgb8 fallback (RND-0051) could
        // come before the first NATIVE render, and the r16 error would never happen (#2084). With SDR NATIVE allowed
        // the 12-bit picture always reaches NATIVE and is refused; tearDown's resetHdr() clears the switch.
        onMain { OvtNativeTest.allowSdrNativeForTest(true) }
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
     * Opens [name], a one-frame Y4M stream (the Picture panel shows PictureHost only with a file open), and gives the
     * main panel's host a synthetic PQ picture that no file gives (M1: a 12-bit one). Since WI-1.132 (#2007) the stream
     * has a decoder, and its own picture (8-bit grey, untagged: drawn as BT.709) replaced a test picture set before it
     * arrived (#2071: the "old" reference read back src=3/1 at 130). So the stream's picture is awaited first; the one
     * frame brings no other, and the test picture must then stay.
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
        waitUntil("the stream's own picture is decoded", SHELL_TIMEOUT_MS, detail = { state(main) }) { hasPicture(main) }
        showTestPicture(main, bits, code)
    }

    /**
     * Shows the synthetic [bits]-bit PQ picture of [code] and waits until the Picture panel has it (a new generation),
     * then requires that nothing replaced it within 2 [SETTLE_MS] (#2071).
     */
    private fun showTestPicture(
        main: MainActivity,
        bits: Int,
        code: Int,
    ) {
        val before = pictureGeneration(main)
        onMain { main.showTestPictureForTest(bits, code) }
        waitUntil("the Picture panel has the test picture $bits:$code", detail = { state(main) }) {
            pictureGeneration(main).let { it != null && it != before } && hasPicture(main)
        }
        val shown = pictureGeneration(main)
        SystemClock.sleep(2 * SETTLE_MS)
        if (pictureGeneration(main) != shown || !hasPicture(main)) {
            throw AssertionError("the test picture $bits:$code was replaced or cleared (generation $shown) ${state(main)}")
        }
    }

    /** The Picture panel's picture generation (pictureStateForTest's picture=), null when it has none to say. */
    private fun pictureGeneration(main: MainActivity): String? {
        main.shellValueNow("pictureStateForTest") // a fresh read; the value below may be one poll old
        SystemClock.sleep(POLL_MS)
        return Regex(" picture=(\\d+)").find(main.shellValueNow("pictureStateForTest").toString())?.groupValues?.get(1)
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
        // #2061 (Reviewer D): the renderer logs what the item samples in every frame of this watch (debug APKs only).
        shellOutput("setprop $EMBEDDED_PROBE_PROP $EMBEDDED_PROBE_LEVEL")
        try {
            start()
            startedAt = SystemClock.uptimeMillis()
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
                    val n = ++blackShots
                    save(shot, "black-$n")
                    val look = blackOrTorn(main, shot, row, area)
                    // #2061: one more capture at once. Still torn or black: the texture itself is; clean: a buffer was
                    // shown before its drawing had finished. Evidence only; this capture already fails.
                    val again = screencap()
                    if (again != null) save(again, "black-$n-again")
                    val next =
                        if (again == null) {
                            "no second capture"
                        } else {
                            "a capture right after: ${blackOrTorn(main, again, row, area)}"
                        }
                    throw AssertionError(
                        "$what: the picture area is $look in capture $shots ($next; screencap; " +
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
        } catch (e: AssertionError) {
            throw AssertionError("${e.message}; ${embeddedProbeLines()}", e)
        } finally {
            shellOutput("setprop $EMBEDDED_PROBE_PROP 0")
        }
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
                    "${if (ext) "listed" else "not listed"}, checked " +
                    "${if (startedAt == 0L) "?" else SystemClock.uptimeMillis() - startedAt} ms after the start " +
                    "(#2061) ${state(main)}",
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

    /**
     * #2051/#2061: how a capture whose six sample points are all black looks around them. "torn" (partly drawn, or a
     * whole picture shifted vertically: the saved -again capture tells them apart): in the rows within
     * [TORN_BAND] of the sampled one, at the x of patches 2 to 4 (clear of the label above and the debug button below
     * right), some rows show a patch and others are black, as a half-drawn texture does (#2051's sibling-black-1.png).
     * "black": none does. Only the words of the failure change; both fail.
     */
    private fun blackOrTorn(
        main: MainActivity,
        shot: Bitmap,
        row: Double,
        fixedArea: IntArray?,
    ): String {
        val area = fixedArea ?: siblingArea(main)
        val (left, top, width, height) = area.toList()
        val shown = minOf(width.toDouble(), height * CLIP_ASPECT)
        val x0 = left + (width - shown) / 2
        val shownHeight = shown / CLIP_ASPECT
        val y = (top + height * areaFraction(area, row)).toInt()
        val band = (shownHeight * TORN_BAND).toInt().coerceAtLeast(1)
        val xs = (1..3).map { i -> (x0 + shown * (2 * i + 1) / 12).toInt().coerceIn(0, shot.width - 1) }
        var drawn = 0
        var rows = 0
        for (yy in (y - band)..(y + band)) {
            if (yy < 0 || yy >= shot.height) continue
            ++rows
            val bright =
                xs.any { x ->
                    val p = shot.getPixel(x, yy)
                    (((p shr 16) and 0xFF) + ((p shr 8) and 0xFF) + (p and 0xFF)) / 3 >= BLACK_LUMA
                }
            if (bright) ++drawn
        }
        return if (drawn > 0) {
            "torn or shifted ($drawn of $rows rows near the sampled one show a patch, #2061)"
        } else {
            "black"
        }
    }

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
     * The picture area shows the decoded pq_patches_1000 picture: six vertical patches of 1, 100, 203, 1000, 4000
     * and 10000 cd/m² (tests/corpora/patterns/pq_patches_1000.expected.json), neutral. Whatever the tone mapping (SDR
     * fallback on the emulator, PQ on an HDR display), the 1 cd/m² patch is darker than the 100 one, no patch is
     * darker than the one before it, the 4000 and 10000 cd/m² patches are near white, and none is coloured. A hole
     * over an undrawn window, or no picture, is uniform and fails. The picture is fitted into the sibling's on-screen
     * rectangle (16:9 in the picture area).
     *
     * #1968 (Reviewer D): the FIRST NATIVE frame must be right, as a user sees it. With the debug overlay hidden
     * ([withoutDebugOverlay]) and no redraw, screenshots are taken for up to [FIRST_FRAME_MS] (compositor time) while
     * pictureStateForTest's presented= stays where it was; the first one that shows the patches passes. Otherwise
     * the test fails with "first NATIVE frame wrong", and names what libovt-render read back from that frame before its
     * swap (drawn wrong, or shown wrong by the compositor) and, as evidence only, a later frame after redraws.
     */
    private fun requirePqPatches(
        main: MainActivity,
        name: String,
        what: String,
        since: Long,
    ) {
        requireDebugOverlayHidden(main, what)
        pickReference(main)
        val start = presented(main)
        val deadline = SystemClock.uptimeMillis() + FIRST_FRAME_MS
        var shots = 0
        var first: List<Triple<Int, Int, Int>>? = null
        var firstReadback = ""
        var caught = true
        var shown = false
        var recordedBlack = false
        while (true) {
            val patches = patchesIn(main, screenshot(name, settleMs = 0), "$what, first frame shot ${++shots}")
            if (!recordedBlack && patches.all { (r, g, b) -> (r + g + b) / 3 < BLACK_LUMA }) {
                recordedBlack = true // once per check: the dump takes a while
                recordBlack(main, what)
            }
            val readback = OvtNativeTest.nativeReadbackForTest().orEmpty()
            val same = presented(main) == start
            if (shots == 1 && !same) {
                // Another frame came before the first screenshot: the screenshots judge that one, and the first
                // frame is judged by its readback below.
                caught = false
                missedFirstFrames++
                Log.i(
                    TAG,
                    "OVT: SiblingSurfaceTest $what: first frame not caught by a screenshot, $missedFirstFrames so far",
                )
            }
            if (same || !caught) {
                first = patches
                firstReadback = readback
                if (showsPqPatches(patches, screenReference)) {
                    shown = true
                    break
                }
            }
            if (!same || SystemClock.uptimeMillis() > deadline) break
            SystemClock.sleep(FIRST_FRAME_POLL_MS)
        }
        requireFirstFrameDrawn(main, what)
        requireNoSuspectDiag(main, what, firstReadback)
        requireSiblingShownFirst(main, what, since)
        if (shown) return
        val drawn = readbackPatches(firstReadback)
        val drawnVerdict =
            when {
                drawn == null -> "no readback"
                drawnRight(firstReadback, what) -> "drawn right, shown wrong"
                else -> "drawn wrong"
            }
        val later =
            runCatching {
                awaitFreshPresents(main, "$what, a later frame")
                val patches = patchesIn(main, screenshot("$name-later"), "$what, a later frame")
                val readback = OvtNativeTest.nativeReadbackForTest().orEmpty()
                Triple(patches, showsPqPatches(patches, screenReference), readback)
            }.getOrNull()
        val verdict =
            if (caught && later?.second == true) {
                "first NATIVE frame wrong"
            } else {
                "the picture area does not show the PQ patches"
            }
        throw AssertionError(
            "$what: $verdict: $first after $shots screenshots ($drawnVerdict; readback {$firstReadback}); " +
                "later frame: " +
                (later?.let { "${it.first} readback {${it.third}}" } ?: "none") + " ${state(main)}",
        )
    }

    /**
     * Reviewer D: the first NATIVE frame on the window (the readback's frame=1, which libovt-render keeps beside the
     * last line) is always judged, also when no screenshot caught it. It must show the patches as drawn, and the
     * readback's window must have the sibling's on-screen size and the size its points were taken for ([pointsSize]),
     * or its points would be elsewhere (#1989 run 4: points taken before a relayout sampled two patch widths off).
     */
    private fun requireFirstFrameDrawn(
        main: MainActivity,
        what: String,
    ) {
        val firstLine = OvtNativeTest.nativeFirstReadbackForTest().orEmpty()
        val lastLine = OvtNativeTest.nativeReadbackForTest().orEmpty()
        Log.i(TAG, "OVT: SiblingSurfaceTest $what readback first {$firstLine} last {$lastLine}")
        val sibling = samplePoints(main).sibling
        val onScreen = "size=${sibling[2]}x${sibling[3]} "
        for (line in listOf(firstLine, lastLine)) {
            if (!line.contains(" $onScreen")) {
                throw AssertionError(
                    "$what: the readback {$line} is not of the sibling's on-screen $onScreen${state(main)}",
                )
            }
            if (!line.contains(" $pointsSize")) {
                throw AssertionError(
                    "$what: the readback {$line} is not of the window its points were taken for, $pointsSize" +
                        state(main),
                )
            }
        }
        requireSameInputs(main, what, firstLine, lastLine)
        if (!drawnRight(firstLine, what)) {
            throw AssertionError(
                "$what: first NATIVE frame wrong: drawn wrong on frame 1 {$firstLine}; last frame {$lastLine} " +
                    state(main),
            )
        }
    }

    /**
     * #1989 (Reviewer D): the diag's twin of the live renderer's draw was far from a fresh renderer's ("suspect"), so it
     * ran lowbit, which changes the live renderer; later frames drawn right then prove nothing. Fails on the word in any
     * readback line: frame 1's, the one judged here ([readback]) and the last.
     */
    private fun requireNoSuspectDiag(
        main: MainActivity,
        what: String,
        readback: String,
    ) {
        val lines =
            listOf(OvtNativeTest.nativeFirstReadbackForTest().orEmpty(), readback, OvtNativeTest.nativeReadbackForTest().orEmpty())
        val suspect = lines.firstOrNull { it.contains(" suspect ") } ?: return
        throw AssertionError(
            "$what: the #1989 diag saw a suspect draw (the live renderer's twin off a fresh one's): {$suspect} ${state(main)}",
        )
    }

    /**
     * Reviewer D (#1968), the check for a black flash on every device: the sibling's first frame since [since] is
     * presented no later than the app window frame that cuts the hole. That frame is the first window frame finished
     * after PictureHost reported nativeActive (pictureStateForTest's activeAt=, the synchronize() that let QML cut it),
     * so a window frame already being drawn then makes the check stricter, never looser.
     *
     * Both sides are DISPLAY PRESENT times (the present fence), CLOCK_MONOTONIC ns like System.nanoTime. First choice
     * for each is SurfaceFlinger's `dumpsys SurfaceFlinger --latency` ("actual present"). The Pixel Fold (API 37) gives
     * no rows for the sibling's layer (#1986's record), and no window rows came to this test there either (v9 run), so
     * each side falls back on its own record of the same step: the sibling's frame 1 from the renderer's
     * EGL_DISPLAY_PRESENT_TIME_ANDROID, the window's frame from `dumpsys gfxinfo <pkg> framestats` (DisplayPresentTime,
     * FrameCompleted as its "ready"). The log line names both sources.
     */
    private fun requireSiblingShownFirst(
        main: MainActivity,
        what: String,
        since: Long,
    ) {
        val activeAt =
            main
                .shellValueNow("pictureStateForTest")
                .toString()
                .substringAfter(" activeAt=", "")
                .substringBefore(' ')
                .toLongOrNull() ?: 0L
        if (activeAt <= since) {
            throw AssertionError("$what: no nativeActive time after the start (activeAt=$activeAt) ${state(main)}")
        }
        val pkg = context.packageName
        val deadline = SystemClock.uptimeMillis() + ORDER_WAIT_MS
        while (true) {
            val siblingLayers = layerFrames { it.contains("SurfaceView[$pkg/") && it.contains("(BLAST)") }
            val windowLayers = layerFrames { it.contains("$pkg/org.openvideotools.studio.MainActivity#") }
            val sibling =
                siblingLayers.values
                    .flatten()
                    .filter { it.present in (since + 1) until PENDING_PRESENT }
                    .minByOrNull { it.present }
            val eglPresent = OvtNativeTest.nativeFirstPresentNsForTest()
            val siblingAt = sibling?.present ?: eglPresent.takeIf { it > since }
            val sfWindow =
                windowLayers.values
                    .flatten()
                    .filter { it.ready > activeAt }
                    .sortedBy { it.ready }
            val window = sfWindow.ifEmpty { gfxinfoFrames(pkg).filter { it.ready > activeAt }.sortedBy { it.ready } }
            val hole = window.firstOrNull()
            val known = siblingAt != null && hole != null && hole.present != PENDING_PRESENT
            if (known || SystemClock.uptimeMillis() > deadline) {
                val sources =
                    "sibling from " + (if (sibling != null) "SurfaceFlinger" else "EGL display present") +
                        ", window from " + (if (sfWindow.isNotEmpty()) "SurfaceFlinger" else "gfxinfo framestats")
                val line =
                    "since=$since activeAt=$activeAt sibling first=$sibling egl present=$eglPresent " +
                        "composition=${OvtNativeTest.nativeFirstCompositionNsForTest()} hole frame=$hole " +
                        "next=${window.drop(1).take(2)} ($sources; layers ${rowCounts(siblingLayers + windowLayers)})"
                Log.i(TAG, "OVT: SiblingSurfaceTest $what order $line")
                when {
                    siblingAt == null ->
                        throw AssertionError(
                            "$what: no present time of the sibling's first frame, from SurfaceFlinger or EGL ($line)",
                        )
                    hole == null || hole.present == PENDING_PRESENT ->
                        throw AssertionError(
                            "$what: no presented window frame after nativeActive, from SurfaceFlinger or gfxinfo " +
                                "($line)",
                        )
                    siblingAt > hole.present ->
                        throw AssertionError(
                            "$what: the hole frame was presented " +
                                "${(siblingAt - hole.present) / 1_000_000.0} ms " +
                                "before the sibling's first frame (black flash) ($line) ${state(main)}",
                        )
                }
                return
            }
            // EGL knows frame 1's present only a frame or so after its composition: a still picture needs one more.
            if (sibling == null && eglPresent == 0L) onMain { main.redrawPictureForTest() }
            SystemClock.sleep(FIRST_FRAME_POLL_MS)
        }
    }

    /** One frame's times (ns): desired present, actual present, frame ready (`--latency`'s columns, or gfxinfo's). */
    private data class LayerFrame(
        val desired: Long,
        val present: Long,
        val ready: Long,
    )

    /**
     * The frames SurfaceFlinger keeps for every layer whose `--list` name passes [match], by layer name (an empty list
     * for a layer that lists none). Layer names hold spaces, which UiAutomation's shell splits, so the --latency calls
     * go through a script in the external files directory. A line counts with three or more numbers (the first three
     * are the columns), so that a release adding a column still reads.
     */
    private fun layerFrames(match: (String) -> Boolean): Map<String, List<LayerFrame>> {
        val names =
            shellOutput("dumpsys SurfaceFlinger --list")
                .lines()
                .map { layerName(it) }
                .filter(match)
                .distinct()
        if (names.isEmpty()) return emptyMap()
        val dir = context.getExternalFilesDir(null) ?: return emptyMap()
        val script = File(dir, "sf-latency.sh")
        script.writeText(names.joinToString("") { "echo '=== $it'; dumpsys SurfaceFlinger --latency '$it'\n" })
        val frames = names.associateWith { mutableListOf<LayerFrame>() }
        var layer: String? = null
        for (line in shellOutput("sh ${script.absolutePath}").lines()) {
            if (line.startsWith("=== ")) {
                layer = line.removePrefix("=== ")
                continue
            }
            val words = line.trim().split(Regex("\\s+"))
            val v = words.mapNotNull { it.toLongOrNull() }
            if (v.size >= 3 && v.size == words.size && v[1] != 0L) frames[layer]?.add(LayerFrame(v[0], v[1], v[2]))
        }
        return frames
    }

    /** The number in [values] under the [columns] heading [name] (gfxinfo's CSV), null when there is none. */
    private fun csvLong(
        columns: List<String>,
        values: List<String>,
        name: String,
    ): Long? = columns.indexOf(name).takeIf { it >= 0 }?.let { values.getOrNull(it)?.toLongOrNull() }

    /** "name=rows" per layer, for the order line: which candidates there were and which listed frames. */
    private fun rowCounts(layers: Map<String, List<LayerFrame>>): String =
        layers.entries.joinToString(", ", "[", "]") { (name, rows) -> "$name=${rows.size}" }

    /**
     * The app window's frames from `dumpsys gfxinfo <pkg> framestats` (the frames HWUI drew, with FrameCompleted and
     * DisplayPresentTime), only those of the MainActivity window where the dump names windows, and only valid ones
     * (Flags 0). [LayerFrame.desired] is IntendedVsync.
     */
    private fun gfxinfoFrames(pkg: String): List<LayerFrame> {
        val frames = mutableListOf<LayerFrame>()
        var columns: List<String> = emptyList()
        var ours = true
        var inData = false
        for (raw in shellOutput("dumpsys gfxinfo $pkg framestats").lines()) {
            val line = raw.trim()
            when {
                line.startsWith("Window:") -> ours = line.contains("MainActivity")
                line == "---PROFILEDATA---" -> inData = !inData
                inData && line.startsWith("Flags,") -> columns = line.split(',')
                inData && ours && columns.isNotEmpty() -> {
                    val v = line.split(',')

                    fun at(name: String): Long? = csvLong(columns, v, name)
                    val present = at("DisplayPresentTime") ?: continue
                    val ready = at("FrameCompleted") ?: continue
                    if (at("Flags") == 0L && present > 0) {
                        frames.add(LayerFrame(at("IntendedVsync") ?: 0L, present, ready))
                    }
                }
            }
        }
        return frames
    }

    /**
     * A `--list` line's layer name: on API 36 the lines read `RequestedLayerState{<name> parentId=<id>}` (the Mini's
     * #1968 v6 run), earlier ones are the bare name.
     */
    private fun layerName(line: String): String {
        val trimmed = line.trim()
        if (!trimmed.startsWith("RequestedLayerState{")) return trimmed
        return trimmed.removePrefix("RequestedLayerState{").substringBeforeLast(" parentId=").removeSuffix("}")
    }

    /**
     * #2061: the last [EMBEDDED_PROBE_TAIL] "OVT: embedded probe" lines of the log (picture_host_android.h's
     * EmbeddedProbe), for a failure message; all of them stay in the job's logcat.
     */
    private fun embeddedProbeLines(): String {
        val lines =
            runCatching { shellOutput("logcat -d -v brief -s OVT:I").lines() }
                .getOrDefault(emptyList())
                .filter { "embedded probe" in it }
                .map { it.substringAfter("OVT: embedded probe") }
        return if (lines.isEmpty()) {
            "no embedded probe lines (#2061)"
        } else {
            "embedded probe, last ${minOf(lines.size, EMBEDDED_PROBE_TAIL)} of ${lines.size} (#2061):" +
                lines.takeLast(EMBEDDED_PROBE_TAIL).joinToString(" |")
        }
    }

    private fun shellOutput(command: String): String {
        val fd = instrumentation.uiAutomation.executeShellCommand(command)
        return ParcelFileDescriptor.AutoCloseInputStream(fd).bufferedReader().use { it.readText() }
    }

    /**
     * #1968 (the coordinator's question): whether a black screenshot is the capture path's. On a black one, the same
     * moment through `screencap` (SurfaceFlinger's capture from the shell, not UiAutomation's) and SurfaceFlinger's
     * layer dump (each layer's buffer, visibility, alpha and crop) go to sibling-black-<n>.png / .txt and the log.
     */
    private fun recordBlack(
        main: MainActivity,
        what: String,
    ) {
        val n = ++blackShots
        val dir = context.getExternalFilesDir(null)
        val cap =
            runCatching {
                val fd = instrumentation.uiAutomation.executeShellCommand("screencap -p")
                ParcelFileDescriptor.AutoCloseInputStream(fd).use { BitmapFactory.decodeStream(it) }
            }.getOrNull()
        val capPatches =
            cap?.let { runCatching { patchesIn(main, it, "$what, screencap at black shot $n") }.getOrNull() }
        if (cap != null && dir != null) {
            File(dir, "sibling-black-$n-screencap.png").outputStream().use {
                cap.compress(Bitmap.CompressFormat.PNG, 100, it)
            }
        }
        val dump = runCatching { shellOutput("dumpsys SurfaceFlinger") }.getOrDefault("")
        if (dir != null) File(dir, "sibling-black-$n-surfaceflinger.txt").writeText(dump)
        Log.i(TAG, "OVT: SiblingSurfaceTest $what black shot $n: screencap $capPatches (dump ${dump.length} chars)")
    }

    /** The screenshot's six sample points: on the screen, and in the sibling's window (the readback's points). */
    private class SamplePoints(
        val y: Int,
        val xs: List<Int>,
        val sibling: List<Int>,
        val window: IntArray,
    )

    private fun samplePoints(main: MainActivity): SamplePoints {
        val area =
            onMain {
                val at = IntArray(2)
                main.hdrSurfaceView.getLocationOnScreen(at)
                intArrayOf(at[0], at[1], main.hdrSurfaceView.width, main.hdrSurfaceView.height)
            }
        val (left, top, width, height) = area.toList()
        val shown = minOf(width.toDouble(), height * CLIP_ASPECT)
        val x0 = left + (width - shown) / 2
        val y = top + height / 2
        val xs = (0 until 6).map { i -> (x0 + shown * (2 * i + 1) / 12).toInt() }
        return SamplePoints(y, xs, area.toList(), xs.flatMap { listOf(it - left, y - top) }.toIntArray())
    }

    /** The six patch colours of [shot] at the middle row of the sibling's fitted picture, also in the log. */
    private fun patchesIn(
        main: MainActivity,
        shot: Bitmap?,
        what: String,
    ): List<Triple<Int, Int, Int>> {
        if (shot == null) throw AssertionError("no screenshot for $what")
        val points = samplePoints(main)
        val y = points.y.coerceIn(0, shot.height - 1)
        val patches =
            points.xs.map { x ->
                val p = shot.getPixel(x.coerceIn(0, shot.width - 1), y)
                Triple((p shr 16) and 0xFF, (p shr 8) and 0xFF, p and 0xFF)
            }
        Log.i(TAG, "OVT: SiblingSurfaceTest $what patches at y=$y x=${points.xs} sibling=${points.sibling}: $patches")
        return patches
    }

    /** The six colours of a readback line ("... <x>,<y>=<r>,<g>,<b> ..."), null unless all six are there. */
    private fun readbackPatches(line: String): List<Triple<Int, Int, Int>>? {
        val values =
            Regex("""\d+,\d+=(\d+),(\d+),(\d+)""")
                .findAll(line)
                .map { m ->
                    Triple(m.groupValues[1].toInt(), m.groupValues[2].toInt(), m.groupValues[3].toInt())
                }.toList()
        return values.takeIf { it.size == 6 }
    }

    /**
     * The rules (neutral, rising, bright end) and, where this device, output encoding and tone mapping have one, the
     * recorded reference row [ref] within [REFERENCE_TOLERANCE] per patch (Reviewer D, #1968): the Mini's run 2 of v1
     * passed the rules with a far too bright [40, 170, 208, 255, 255, 255]. Screenshots and readbacks have rows of
     * their own ([SCREEN_REFERENCE_LUMA], [READBACK_REFERENCE_LUMA]): the same frame reads back darker than it is
     * captured.
     */
    private fun showsPqPatches(
        patches: List<Triple<Int, Int, Int>>,
        ref: List<Int>?,
        brightEnd: Boolean = true,
    ): Boolean {
        val luma = patches.map { (r, g, b) -> (r + g + b) / 3 }
        val neutral = patches.all { (r, g, b) -> maxOf(r, g, b) - minOf(r, g, b) <= GREY_SPREAD }
        val rising = luma[0] + MIN_STEP <= luma[1] && luma.zipWithNext().all { (a, b) -> b + ROUNDING >= a }
        // The bright end only in screen space: the Fold's Pq10 readback ends at 190 (its row covers it).
        val bright = !brightEnd || (luma[4] >= NEAR_WHITE && luma[5] >= NEAR_WHITE)
        val matches = ref == null || luma.zip(ref).all { (l, r) -> abs(l - r) <= REFERENCE_TOLERANCE }
        return neutral && rising && bright && matches
    }

    private fun isEmulator(): Boolean = Build.FINGERPRINT.contains("generic") || Build.HARDWARE == "ranchu"

    /** The reference rows of this run's device, output encoding and tone mapping (null: none, the rules alone). */
    private var screenReference: List<Int>? = null
    private var readbackReference: ReadbackRow? = null
    private var pointsSize = "" // "size=WxH ": the sibling size the readback points were taken for

    /** A recorded readback row: [luma] holds for lines whose in{...} contains every part of [inputs]. */
    data class ReadbackRow(
        val inputs: List<String>,
        val luma: List<Int>,
    )

    private fun pickReference(main: MainActivity) {
        val encoding =
            main
                .shellValueNow("pictureStateForTest")
                .toString()
                .substringAfter(" encoding=", "")
                .substringBefore(' ')
        val emulator = isEmulator()
        val tm = TONE_MAP_NAMES.getOrElse(toneMap(main) ?: -1) { "?" }
        val key = "${if (emulator) "emulator" else Build.MODEL}/$encoding/$tm"
        screenReference = SCREEN_REFERENCE_LUMA[key]
        readbackReference = READBACK_REFERENCE_LUMA[key]
        for ((space, row) in listOf("screenshot" to screenReference, "readback" to readbackReference)) {
            if (row == null) {
                Log.i(TAG, "OVT: SiblingSurfaceTest no $space reference for $key: the rules alone, no reference pass")
            } else {
                Log.i(TAG, "OVT: SiblingSurfaceTest $space reference for $key: $row ±$REFERENCE_TOLERANCE")
            }
        }
    }

    /**
     * Reviewer D (#1968): the renderer's inputs for slot A (the readback's in{...}: source and target colour space,
     * HDR metadata, target peak and min, tone mapping) are the same on frame 1 as on the last frame. Different inputs
     * on a bad frame are a product bug in how the parameters settle. Peak detection must be off (pd=0, R-TM-1).
     */
    private fun requireSameInputs(
        main: MainActivity,
        what: String,
        firstLine: String,
        lastLine: String,
    ) {
        val first = inputsOf(firstLine)
        val last = inputsOf(lastLine)
        if (first == null || first == "in{}" || last == null || !first.contains(" pd=0 ") || !last.contains(" pd=0 ")) {
            throw AssertionError(
                "$what: no renderer inputs, or peak detection on (R-TM-1), on frame 1 {$firstLine} or the last frame " +
                    "{$lastLine} ${state(main)}",
            )
        }
        // Reviewer D: frames drawn with the same inputs read back the same (±SAME_INPUTS_TOLERANCE). Inputs may move
        // only by the display's headroom (the Fold's peak= and min= ramp after a start); anything else is a bug in how
        // the parameters settle.
        if (first == last) {
            val a = readbackPatches(firstLine)?.map { (r, g, b) -> (r + g + b) / 3 }
            val b = readbackPatches(lastLine)?.map { (r, g, b) -> (r + g + b) / 3 }
            if (a == null || b == null || a.zip(b).any { (x, y) -> abs(x - y) > SAME_INPUTS_TOLERANCE }) {
                throw AssertionError(
                    "$what: frame 1 and the last frame have the same inputs but read back $a and $b " +
                        "(±$SAME_INPUTS_TOLERANCE) ${state(main)}",
                )
            }
        } else if (first != last && withoutHeadroom(first) != withoutHeadroom(last)) {
            throw AssertionError(
                "$what: the renderer's inputs differ between frame 1 {$firstLine} and the last frame {$lastLine} by " +
                    "more than the headroom ${state(main)}",
            )
        } else if (first != last) {
            Log.i(TAG, "OVT: SiblingSurfaceTest $what: inputs moved by the headroom only: $first -> $last")
        }
    }

    private fun inputsOf(line: String): String? = Regex("""in\{[^}]*\}""").find(line)?.value

    private fun withoutHeadroom(inputs: String): String = inputs.replace(Regex(""" (peak|min)=[^ }]*"""), "")

    /**
     * Reviewer D (#1968): a readback is judged by the rules (neutral, rising) and, where this device, encoding and
     * tone mapping have a recorded row whose inputs equal the line's, by that row within [REFERENCE_TOLERANCE]. Lines
     * with other inputs (a ramped headroom) are judged by the rules alone, and say so in the log.
     */
    private fun drawnRight(
        line: String,
        what: String,
    ): Boolean {
        val patches = readbackPatches(line) ?: return false
        val row = readbackReference
        val inputs = inputsOf(line)
        val ref = row?.takeIf { r -> inputs != null && r.inputs.all { inputs.contains(it) } }?.luma
        if (row != null && ref == null) {
            Log.i(TAG, "OVT: SiblingSurfaceTest $what: inputs $inputs lack the row's ${row.inputs}: rules only")
        }
        return showsPqPatches(patches, ref, brightEnd = false)
    }

    /**
     * #1968: runs [block] with the debug overlay of the debuggable build hidden. It sits bottom-end over the shell and
     * passes 37% of what is under it (black at alpha 160), so over the right of the picture on CI's 320x640 emulator it
     * turned the 4000 and 10000 cd/m² patches grey. Shown again afterwards, also when [block] fails. A test seam only:
     * the overlay exists in debuggable builds alone ([MainActivity.debugOverlayForTest] is null otherwise).
     */
    private fun withoutDebugOverlay(
        main: MainActivity,
        block: () -> Unit,
    ) {
        val overlay = onMain { main.debugOverlayForTest }
        val before = onMain { overlay?.visibility }
        try {
            onMain { overlay?.visibility = View.GONE }
            block()
        } finally {
            onMain { if (before != null) overlay?.visibility = before }
        }
    }

    /**
     * #1968 (Reviewer D, §10.3.4 R-TM-1: peak detection is off in tests): runs [block] with View ▸ Tone mapping on
     * Spline: Auto's curve without its contrast recovery and peak detection, whose peak depends on earlier frames (none
     * on frame 1). Auto again afterwards, also when [block] fails.
     */
    private fun withSplineToneMap(
        main: MainActivity,
        block: () -> Unit,
    ) {
        waitUntil("Qt has started", SHELL_TIMEOUT_MS) { main.qtStarted }
        waitUntil("the shell is ready", SHELL_TIMEOUT_MS) { main.shellValueNow("dialogOpen") == false }
        try {
            onMain { main.setToneMapForTest(TONE_MAP_SPLINE) }
            waitUntil("tone mapping is Spline") { toneMap(main) == TONE_MAP_SPLINE }
            block()
        } finally {
            onMain { main.setToneMapForTest(TONE_MAP_AUTO) }
        }
    }

    /** HdrView.toneMap from its own shell property: pictureStateForTest is "no host" until a file is open. */
    private fun toneMap(main: MainActivity): Int? = (main.shellValueNow("toneMapForTest") as? Number)?.toInt()

    /** The debug overlay is really off the screen: GONE, not shown, and its handle not in the window's node tree. */
    private fun requireDebugOverlayHidden(
        main: MainActivity,
        what: String,
    ) {
        waitUntil("the debug overlay is hidden before the $what screenshot", detail = { state(main) }) {
            val viewHidden =
                onMain { main.debugOverlayForTest.let { it == null || (it.visibility == View.GONE && !it.isShown) } }
            viewHidden && !handleOnScreen()
        }
    }

    private fun handleOnScreen(): Boolean {
        val root = instrumentation.uiAutomation.rootInActiveWindow ?: return false
        return root.findAccessibilityNodeInfosByText(DebugInfoOverlay.HANDLE_LABEL).any {
            it.contentDescription?.toString() == DebugInfoOverlay.HANDLE_DESCRIPTION && it.isVisibleToUser
        }
    }

    /**
     * Evidence after a failed first frame only: the renderer presents [FRESH_PRESENTS] more NATIVE frames
     * (pictureStateForTest's presented=, which the renderer reports one frame late), each asked for with a redraw: a
     * still picture brings no frame of its own.
     */
    private fun awaitFreshPresents(
        main: MainActivity,
        what: String,
    ) {
        val start = presented(main)
        val deadline = SystemClock.uptimeMillis() + TIMEOUT_MS
        while (presented(main) < start + FRESH_PRESENTS) {
            if (SystemClock.uptimeMillis() > deadline) {
                throw AssertionError("timed out waiting for $FRESH_PRESENTS more NATIVE presents, $what ${state(main)}")
            }
            onMain { main.redrawPictureForTest() }
            SystemClock.sleep(REDRAW_MS)
        }
        if (!SiblingWindow.nativeRendererPresented()) {
            throw AssertionError("$what: the last NATIVE frame failed ${state(main)}")
        }
    }

    private fun presented(main: MainActivity): Int =
        main
            .shellValueNow("pictureStateForTest")
            .toString()
            .substringAfter(" presented=", "")
            .substringBefore(' ')
            .toIntOrNull() ?: -1

    /** For the by-eye record (docs/acceptance/wi/WI-A.454.md): <external files dir>/sibling-<name>.png. */
    private fun screenshot(
        name: String,
        settleMs: Long = SETTLE_MS,
    ): Bitmap? {
        SystemClock.sleep(settleMs) // a frame or two after the state change
        val bitmap = screencap() ?: return null // UiAutomation's screenshot is black for the Fold's PQ sibling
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
        const val ROUNDING = 1 // luma is the integer mean of R, G and B
        const val REFERENCE_TOLERANCE = 12
        const val SAME_INPUTS_TOLERANCE = 2 // Reviewer D: frames with the same inputs read back the same

        // Recorded rows of the six patches' luma, by "<emulator|Build.MODEL>/<output encoding>/<tone map>" (Reviewer
        // D, #1968), one map per space: the screenshot and the readback before the swap differ for the same frame.
        // AT1 runs on Spline (peak detection off, R-TM-1); the rows under Spline are still to be recorded (the Mac
        // Mini's run of this version): until then every device uses the rules alone and logs so. For the record,
        // under Auto the Mini's ovt-api36-arm64 emulator (-gpu swiftshader_indirect, 320x640 at 160 dpi, CI's screen)
        // captured [35, 140, 164, 211, 239, 255] and read back [19, 128, 155, 206, 237, 255] (#1968 PR 2 v1 to v3,
        // 2026-12-30).
        val SCREEN_REFERENCE_LUMA = emptyMap<String, List<Int>>()

        // Mac Mini runs of #1989 (2026-12-30), readback space, Spline, peak detection off. The emulator's inputs are
        // fixed; the Fold's row is its frame 1 at the panel's 1000 cd/m² peak (later frames ramp the headroom).
        val READBACK_REFERENCE_LUMA =
            mapOf(
                "emulator/Srgb8/Spline" to
                    ReadbackRow(
                        listOf("src=6/12 ", " tgt=3/2 ", " peak=203 ", " tm=spline ", " cr=0 ", " pd=0 ", " enc=Srgb8"),
                        listOf(19, 128, 155, 206, 238, 255),
                    ),
                "Pixel Fold/Pq10/Spline" to
                    ReadbackRow(
                        listOf(" peak=1000 ", " tm=spline ", " cr=0 ", " pd=0 ", " enc=Pq10"),
                        listOf(32, 115, 131, 159, 179, 190),
                    ),
            )
        val TONE_MAP_NAMES = listOf("Auto", "BT2390", "BT2446A", "Spline", "Clip", "None") // §10.2.3 ToneMap
        const val TONE_MAP_AUTO = 0
        const val TONE_MAP_SPLINE = 3
        const val NEAR_WHITE = 200 // the 4000 and 10000 cd/m² patches: Mini emulator and Pixel Fold read 240 and 255
        const val FRESH_PRESENTS = 2 // presented= is one frame late, so two make sure one came after the last change
        const val REDRAW_MS = 100L
        const val FIRST_FRAME_MS = 1_000L // compositor time for the first NATIVE frame, with no redraw (Reviewer D)
        const val EMBEDDED_PROBE_PROP = "debug.ovt.embedded_probe" // #2061: picture_host_android.h's EmbeddedProbe
        const val NATIVE_DIAG_PROP = "debug.ovt.native_diag" // #1989: libovt-render's native_diag.h, AT1 only
        val DEBUG_PROPS = listOf(EMBEDDED_PROBE_PROP, NATIVE_DIAG_PROP)
        const val EMBEDDED_PROBE_LEVEL = 2 // counters, sync status and the readback of the sampled texture
        const val EMBEDDED_PROBE_TAIL = 12 // probe lines in a failure message
        const val TORN_BAND = 0.15 // #2061: rows looked at for a torn capture, each side, as a fraction of the shown height
        const val BLACK_LUMA = 8 // a black picture area: all six patches darker (the 1 cd/m² one is well above)
        const val ORDER_WAIT_MS = 1_000L // for the hole frame's present time to be known
        const val PENDING_PRESENT = Long.MAX_VALUE // SurfaceFlinger's "not presented yet"
        const val FIRST_FRAME_POLL_MS = 50L

        /** How often the first NATIVE frame was gone before the first screenshot, over this process (#1968). */
        var missedFirstFrames = 0

        var blackShots = 0 // sibling-black-<n> files, over the whole run
        const val TAG = "OVT"
        val A464_STATES = listOf("controls", "info", "infofull", "layers", "more", "cards") // WI-A.464, in AT1's order
        val A464_SHEETS = mapOf("info" to "info", "infofull" to "info", "layers" to "layers", "more" to "more")
        const val SHEET_EDGE_X_DP = 16.0 // in from a sheet's left and right: its 16 dp corner radius and border
        const val SHEET_EDGE_Y_DP = 4.0 // in from its top and bottom: its 1 px border
        const val OCCUPIED_PAD_DP = 3.0 // around each text line, control and Rectangle the sheet draws
        const val RUN_STEP_PX = 2.0
        const val RUN_MIN_SAMPLES = 5 // free-fill rows a patch needs to be judged
        const val MIN_OVERLAP_DP = 48.0 // a bottom sheet this far over the picture is pulled over it
        const val RECT_SETTLE_MS = 100L
        const val BLACK_CODE = 64 // 10-bit limited-range black, for a464BrokenSheetIsCaught
        const val POPUP_STARTS = 4 // each closing popup is a NATIVE start on a new window
        const val NO_BLACK_WATCH_MS = 500L
        const val QUICK_POPUP_GAP_MS = 150L
        val FIRST_SETTLED = Regex(" first=(shown|assumed-[a-z-]+) ") // frame 1 known: not "", "none" or "pending"
        const val QUICK_POPUP_LEAVE_MS = 2_000L // a quick popup that never withdrew NATIVE: settled without a leave
        const val MIDDLE_ROW = 0.5 // the patches' row in the picture, as a fraction of its shown height
        const val EDGE_ROW = 0.05 // the way back under a popup: near the top (or 1 - this, near the bottom)
        const val ROW_MARGIN = 0.03 // of the Picture area's height, between the sampled row and the popup
        const val TEST_PICTURE_SRC = "6/12" // the readback's in{src=<primaries>/<transfer>} of PictureHost's test picture
        const val OLD_CODE = 300 // 10-bit limited PQ levels (about 10 and 140 cd/m²), apart and below a capture's clip
        const val NEW_CODE = 520
        const val CLIP_LUMA = 250 // a NATIVE reference at or above it may be clipped
        const val REFERENCE_CAPTURES = 3
        const val LEVEL_GAP = 40
        const val PICTURE_SHOWN_MS = 1_000L // from the renderer's present of the new picture to the display (#1986)
        const val LEVEL_TOLERANCE = 16 // EMBEDDED and NATIVE draw the same level within this (#1968's rows: ±1)
    }
}
