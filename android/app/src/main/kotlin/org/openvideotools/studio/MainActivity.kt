// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.content.Intent
import android.content.pm.ActivityInfo
import android.content.pm.ApplicationInfo
import android.content.res.Configuration
import android.os.Build
import android.os.Bundle
import android.os.SystemClock
import android.system.Os
import android.util.Log
import android.view.Display
import android.view.KeyEvent
import android.view.View
import android.view.ViewGroup
import android.view.ViewTreeObserver
import android.view.accessibility.AccessibilityNodeInfo
import android.widget.FrameLayout
import androidx.activity.OnBackPressedCallback
import androidx.annotation.VisibleForTesting
import androidx.appcompat.app.AppCompatActivity
import androidx.core.graphics.Insets
import androidx.core.view.ViewCompat
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import androidx.core.view.doOnAttach
import androidx.lifecycle.Lifecycle
import org.json.JSONArray
import org.json.JSONObject
import org.qtproject.qt.android.OvtQtKeys
import org.qtproject.qt.android.OvtQtResume
import org.qtproject.qt.android.OvtQtSurface
import org.qtproject.qt.android.QtQmlStatus
import org.qtproject.qt.android.QtQuickView
import org.qtproject.qt.android.QtSignalListener
import java.util.function.Consumer
import kotlin.math.roundToInt

/**
 * The single Activity of OVT Studio (chapter 13 §13.4.4; WI-0.050). A plain Android Activity that embeds Qt Quick
 * through [QtQuickView] (ADR-004), not Qt's own QtActivity, so that it can own the HDR SurfaceView sibling
 * (ADR-014). WI-0.050 sets up the layout of item 1 and the JNI library, WI-0.052 the HDR output of item 2; the later
 * items arrive with WI-0.051 (files), WI-0.053 (plugins) and WI-0.054 (ChromeOS configuration changes).
 *
 * The open file is not owned here: [OvtSession] keeps the core handles for the life of the process, and every
 * instance of this Activity binds to it in [onCreate] (WI-A.450, chapter 11 §11.5.7), so a recreated Activity shows
 * the same file without opening or indexing it again.
 *
 * What the user looks at (project files, selection, ViewState, layout, panel state) lives in the QML engine, which
 * every QtQuickView builds afresh. It goes into the saved instance state as one JSON document (WI-A.455, §11.5.7;
 * app/src/platform/android_state.cpp): the QML root publishes it after every change and this Activity keeps the latest
 * one, so [onSaveInstanceState] only copies a string and never waits on the Qt thread.
 */
class MainActivity : AppCompatActivity() {
    private lateinit var hdrSurface: HdrSurfaceView
    private lateinit var qtView: QtQuickView

    /** Opening documents (WI-0.051) and the recent list (WI-A.452); internal for SafFlowsTest. */
    internal lateinit var filePicker: FilePicker
        private set
    internal lateinit var recentFiles: RecentFiles
        private set

    /** The `GUI-AND-0001` prompt and its copy action (WI-A.452); internal for SafFlowsTest. */
    internal lateinit var copyPrompt: CopyPrompt
        private set
    private lateinit var exporter: ExportDocument
    private var overlay: DebugInfoOverlay? = null

    /** dp from the bottom inset to the debug handle: the shell's `debugHandleLift` once READY (#1567). */
    private var debugHandleLiftDp = STATUS_BAR_DP.toDouble()
    private var shellDark = false
    private var systemBarsMode = SYSTEM_BARS_PANELS

    /** What the display could show when the surface was configured; compared on a colour-mode change. */
    private var displayCaps: DisplayCaps? = null

    /** Changes of the window's display, watched while started (WI-0.054, §13.4.7 external displays). */
    private val displayWatcher by lazy {
        DisplayWatcher(this, { currentDisplay().displayId }) {
            reevaluateDisplay("display changed", onlyIfChanged = true)
        }
    }
    private var lastFontScale = 0f
    private lateinit var surfaceParams: FrameLayout.LayoutParams

    /** This instance's binding to [OvtSession]: shows the open file in the debug overlay. */
    private val sessionListener =
        OvtSession.Listener { file -> overlay?.show(file?.let { OvtNative.infoJson(it.handle) }) }
    private val recentListener =
        RecentFiles.Listener { entries ->
            overlay?.showRecent(entries)
            pushRecentToShell(entries)
        }

    /** WI-A.452b: the last document opened before the QML root was READY, handed over once it is. */
    private var pendingShellDocument: String? = null
    private var shellDocumentSeq = 0
    private var shellExportSeq = 0
    private val headroomListener =
        Consumer<Display> { changed ->
            OvtNative.setHeadroom(hdrSurface.session, changed.hdrSdrRatio)
            hdrSurface.onHdrSdrRatio(changed.hdrSdrRatio) // WI-A.404b: the `hdr:` line
        }
    private var headroomDisplay: Display? = null

    // Spec rc124 (#1392): §11.5.1 disables the callback with nothing open; it stays enabled (below).

    /**
     * §11.5.1 Back (WI-A.453d, #1252). While the shell has something Back closes (`backConsumable`), Back goes to the
     * shell's handleBack(); otherwise this moves the task to the background itself. The callback is always enabled:
     * the system backgrounds a task root by itself only when the home app launched it (ActivityClientController
     * shouldMoveTaskToBack: launch source HOME and a MAIN intent), which the Activity cannot see, and finishes it in
     * every other case (a shortcut or notification of another app, `am start`, a test; Fold run, 2026-12-23). The
     * price is the predictive back-to-home animation. Back never finishes the Activity (§11.5.7).
     */
    private val backCallback =
        object : OnBackPressedCallback(true) {
            override fun handleOnBackPressed() {
                if (shellBackConsumable) {
                    backRequests += 1
                    Log.i(TAG, "OVT: Back goes to the shell")
                    shell.write(SHELL_BACK_PROPERTY, backRequests)
                } else {
                    val moved = moveTaskToBack(true)
                    Log.i(TAG, "OVT: Back moves the task to the background (moved=$moved)")
                }
            }
        }
    private var shellBackConsumable = false
    private var backRequests = 0

    /** Whether Back goes to the shell's handleBack() now (the shell has a popup or the drawer open); for tests. */
    internal val backGoesToShell: Boolean
        get() = shellBackConsumable

    /** Whether the Back callback is enabled; always true (#1392), for tests. */
    internal val backCallbackEnabled: Boolean
        get() = backCallback.isEnabled

    /** True once Qt's start-up actions have run (OvtQtResume.whenStartupActionsRan); [finish] waits for it. */
    internal var qtStarted = false
        private set
    private var finishWhenQtStarted = false

    /** True once this Activity has created its QtQuickView (addQtView). */
    internal val hasQtView: Boolean
        get() = ::qtView.isInitialized

    /** Short identity of this instance for the #1464 diagnostic lines. */
    private val diagId: String
        get() = Integer.toHexString(System.identityHashCode(this))

    /**
     * Debuggable builds only: `am start --ez ovt_no_race_fix true` switches off the #1464 fix (no skip of the Qt view
     * of a finishing Activity, no unregister in onDestroy), so relaunch_race.sh can compare with and without it.
     */
    private val raceFixOff: Boolean
        get() = logKeys && intent?.getBooleanExtra("ovt_no_race_fix", false) == true

    /** True only inside a finishing onDestroy (issue #614). */
    private var keepQtAlive = false

    /** True once [hideQtWindowWhenGoingAway] has hidden the Qt window (issue #1650). */
    private var qtWindowHidden = false

    /**
     * Issue #1652: [activityStops] when this instance created its Qt view. A MainActivity stopped since then (this one
     * or another: any onStop can suspend Qt, process-wide) is what lets a window that never drew rebuild itself.
     */
    @Volatile
    private var stopsAtViewCreation = 0

    /** Issue #1652: true once this instance has asked to rebuild for a lost scene graph (at most once). */
    @Volatile
    private var rebuildAsked = false

    /** Issue #1652: the rebuild waits for the next onResume (UI thread). */
    private var rebuildWhenResumed = false

    /** Issue #1652 test seam: the next MainActivity onStop replayed this Activity's held expose with Qt stopped. */
    @Volatile
    private var exposeReplayedForTest = false

    /**
     * The root's properties, written and read on the Qt thread (#1255): never QtQuickView.setProperty/getProperty,
     * which run the root's QML handlers on the calling (UI) thread.
     */
    private val shell = ShellBridge()

    /** True once the QML root is READY: the property writes need the root (WI-A.451). */
    @Volatile
    private var shellReady = false

    /** The last system-bar, cutout and keyboard insets (px), applied by [applyInsets]. */
    private var windowInsets = Insets.NONE

    /** #1713: the insets listener has delivered (or the fallback gave up waiting), so the root may show the picture. */
    private var insetsReceived = false

    /**
     * The GUI state to save (WI-A.455): the saved instance state this Activity was created with until the QML root
     * publishes its own, then the latest the root published. Written by the Qt signal listener, read on the UI thread.
     */
    @Volatile
    private var uiState: String? = null

    /** The saved state still to hand to the QML root once it is READY, or null when there is none. */
    private var pendingRestore: String? = null

    /** True when this instance was created with a saved GUI state. */
    private var createdWithState = false

    /** True once this instance's QML root has published its state (after taking the saved one). */
    @Volatile
    private var publishedState = false

    /** uptimeMillis of onCreate when a saved state is being restored (for the record of WI-A.455 AT1), else 0. */
    @Volatile
    private var restoreStartedAt = 0L

    override fun onCreate(savedInstanceState: Bundle?) {
        // WI-A.454 (§11.5.5 item 2): the HDR sibling shows through a transparent hole in the Qt picture area only while
        // Qt draws into a non-opaque TextureView inside this window (Qt 6.8 picks one for an embedded QtQuickView by
        // a window-count heuristic; a SurfaceView of its own would stack against the sibling in an undefined order).
        // Asked for explicitly, before Qt reads it once per process. OvtQtSurface (#1386) also relies on it.
        Os.setenv("QT_ANDROID_SURFACE_CONTAINER_TYPE", "1", true)
        // Debuggable builds: Qt logs each key a window gets (ovt.keys, #1366), also in the RelWithDebInfo native build
        // of the debug APK. Read once, when Qt's logging starts; it is the first Activity of the process that counts.
        if (logKeys) Os.setenv("QT_LOGGING_RULES", "ovt.keys*.info=true", false)
        // Debuggable builds: `am start --ez ovt_no_expose_fix true` switches off the #1583 repair (display_density.cpp
        // reexposeChildWindow, which reads this variable), so screen_off_launch.sh can compare with and without it.
        if (logKeys && intent?.getBooleanExtra("ovt_no_expose_fix", false) == true) {
            Os.setenv("OVT_NO_EXPOSE_FIX", "1", true)
        }
        super.onCreate(savedInstanceState)
        synchronized(liveInstances) { liveInstances.add(this) }
        if (logKeys && !statesTraced) {
            statesTraced = true
            OvtQtResume.traceStates("OVT_QT")
        }
        // Issue #1464: the two lines of a recreation differ in the field that caused it.
        // WI-0.054 AT1/AT3: the count stays 1 while a free-form window is resized (configChanges, no recreation).
        createCount += 1
        Log.i(
            TAG,
            "OVT: lifecycle onCreate count=$createCount recreated=${savedInstanceState != null} " +
                "config=${resources.configuration}",
        )
        // WI-A.455: the GUI state of the Activity this one replaces; kept as the state to save until the QML root has
        // taken it and published its own, so a second recreation before that loses nothing.
        pendingRestore = savedInstanceState?.getString(KEY_UI_STATE)
        uiState = pendingRestore
        createdWithState = pendingRestore != null
        if (createdWithState) restoreStartedAt = SystemClock.uptimeMillis()
        setContentView(R.layout.activity_main)
        onBackPressedDispatcher.addCallback(this, backCallback)

        // §13.4.4 item 6 (WI-0.053): bundled, codec pack and user plugin directories, in search order.
        try {
            PluginStore.forContext(this).scanAndRegister(OvtNative::addPluginPath)
        } catch (e: UnsatisfiedLinkError) {
            Log.e(TAG, "plugin paths not registered: ${e.message}")
        }
        val host = findViewById<FrameLayout>(R.id.ovt_host)
        keepInsideSystemBars(host)

        // Item 2: what the display can show decides the encoding. COLOR_MODE_HDR before the surface exists (§10.4.3).
        val caps = DisplayCaps.query(currentDisplay())
        displayCaps = caps
        Log.i(TAG, "OVT: $caps")
        if (caps.hdrCapable) {
            window.colorMode = ActivityInfo.COLOR_MODE_HDR
        }

        // Bottom child: the HDR picture surface with the PQ test pattern of WI-0.052. WI-A.400: it follows the Picture
        // panel's picture area as the QML root reports it (onShellStatus), and stays GONE until the first report.
        hdrSurface = HdrSurfaceView(this)
        hdrSurface.configure(caps)
        surfaceParams =
            FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT)
        host.addView(hdrSurface, surfaceParams) // HdrSurfaceView sets the margins and size from the picture area
        lastFontScale = resources.configuration.fontScale
        host.addOnLayoutChangeListener { _, left, top, right, bottom, oldLeft, oldTop, oldRight, oldBottom ->
            if (right - left != oldRight - oldLeft || bottom - top != oldBottom - oldTop) {
                hdrSurface.relayout() // the clip to the window changed
            }
        }

        // Top child: the Qt Quick UI, created once the window's decor view is attached (see addQtView).
        window.decorView.doOnAttach {
            // Issue #1464: a CLEAR_TASK relaunch (SystemUI after `adb install -r`) can finish this Activity before its
            // window attaches. A QtQuickView made now would be a second Qt view and delegate in the same process, and
            // the native QML root could bind to this dead one, leaving the live Activity's UI blank.
            if (!raceFixOff && (isFinishing || isDestroyed)) {
                Log.i(TAG, "OVT: not creating the Qt view, finishing=$isFinishing destroyed=$isDestroyed")
            } else {
                addQtView(host)
            }
        }

        // File opening (WI-0.051): picker, VIEW/SEND intents, drag-and-drop; the debug overlay on debuggable builds
        // (addQtView brings it back in front of the Qt view, which is added later). A newly opened file goes to
        // OvtSession, which closes the one before it. WI-A.452 (§11.5.6): the recent list, GUI-AND-0001 with the
        // copy action for a provider that cannot seek, and export through ACTION_CREATE_DOCUMENT.
        ContentFds.init(this)
        recentFiles = RecentFiles(this)
        copyPrompt = CopyPrompt(this, CopyToAppStorage(this)) { file, name -> filePicker.openCopy(file, name) }
        filePicker =
            FilePicker(
                this,
                recentFiles,
                onOpened = { opened ->
                    OvtSession.adopt(opened.session, opened.displayName)
                    showInShell(opened)
                },
                onNotSeekable = copyPrompt::show,
            )
        filePicker.attachDropTarget(host)
        exporter = ExportDocument(this)
        if (applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE != 0) {
            val debugOverlay = DebugInfoOverlay(this, filePicker::pick, ::exportInfo, filePicker::reopen)
            overlay = debugOverlay
            // Bottom-end, above the shell's status bar: out of the menu bar and the Welcome page. applyInsets adds the
            // system-bar margins.
            host.addView(debugOverlay, debugOverlay.bottomEndParams(0))
            applyInsets()
        }
        recentFiles.addListener(recentListener)

        // Re-bind to the handles of the process (WI-A.450). The launch intent is handled on a fresh start only: a
        // recreated Activity gets the same intent again, and opening it would replace (and re-index) the file that
        // OvtSession still holds, or open it twice while the first open is still running (#1652: the rebuild after
        // Home during the launch comes that early). A new Activity (no saved state) always opens its intent, also in
        // a process Android kept after Back. After process death OvtSession is empty and nothing has handled an intent
        // in the new process, so the intent's file is opened again.
        OvtSession.bind(sessionListener)
        if (savedInstanceState == null || (OvtSession.current == null && !launchIntentHandled)) {
            filePicker.handleIntent(intent)
        }
        launchIntentHandled = true

        Log.i(TAG, "OVT: native ${OvtNative.version()}")
    }

    /**
     * Keeps the UI out of the system bars, the display cutout and the on-screen keyboard. With `targetSdk 36` Android
     * always lays the window out edge-to-edge (API 35 made it the default, API 36 removed the opt-out), so without this
     * the status bar icons covered the menu bar and toolbar (Pixel Fold run, 2026-12-21).
     *
     * The Qt view itself stays at the window's origin and the QML root pads its header, content and footer by the
     * insets (AndroidShell.qml `insetTop` and friends, in dp). Moving the view instead (host padding, #1182) broke
     * every tap: Qt 6.8's touch path (androidjniinput.cpp touchAdd) maps a touch point with
     * `QWindow::mapToGlobal(QPointF(x, y))`, which adds the window's position in device-independent pixels to a
     * position in device pixels, so with a device pixel ratio of 2.625 and the view 110 px down every tap landed
     * 26 dp above the finger (mouse events, mapped through the platform window, were right). The debug overlay and
     * the HDR surface take the insets as margins. The insets are consumed so that Qt does not shrink its own available
     * geometry a second time. Until the QML root is READY the area behind the bars shows the window background
     * (black, Theme.OVT), so the bar icons start light; from then on the root paints that area in its theme's window
     * colour and the icons follow the theme ([followShellTheme], #1864).
     */
    private fun keepInsideSystemBars(host: FrameLayout) {
        setSystemBarIconsDark(false)
        ViewCompat.setOnApplyWindowInsetsListener(host) { _, insets ->
            val bars =
                insets.getInsets(
                    WindowInsetsCompat.Type.systemBars() or WindowInsetsCompat.Type.displayCutout() or
                        WindowInsetsCompat.Type.ime(),
                )
            if (dropInsetsForTest) return@setOnApplyWindowInsetsListener WindowInsetsCompat.CONSUMED
            if (bars != windowInsets || !insetsReceived) {
                Log.i(TAG, "OVT: window insets l=${bars.left} t=${bars.top} r=${bars.right} b=${bars.bottom}")
                windowInsets = bars
                insetsReceived = true // zero insets count too (Chromebook, freeform, immersive)
                applyInsets()
            }
            WindowInsetsCompat.CONSUMED
        }
    }

    /** Puts the debug overlay bottom-end, above the bottom inset by [debugHandleLiftDp] (WI-A.452b, #1567). */
    private fun placeDebugOverlay() {
        val bars = windowInsets
        overlay?.let { view ->
            val params = view.layoutParams as? FrameLayout.LayoutParams ?: return@let
            // Bottom-end (WI-A.452b): above the navigation bar, the shell's status bar and, in the single-pane layout,
            // its bottom navigation (#1567: the handle covered the folded Fold's More tab).
            params.leftMargin = bars.left
            params.rightMargin = bars.right
            params.bottomMargin = bars.bottom + (debugHandleLiftDp * resources.displayMetrics.density).toInt()
            view.layoutParams = params
        }
    }

    /** Hands [windowInsets] to the QML root (dp) and to the native siblings of the Qt view (margins in px). */
    private fun applyInsets() {
        val bars = windowInsets
        placeDebugOverlay()
        if (shellReady) {
            val density = resources.displayMetrics.density.toDouble()
            shell.write(SHELL_INSET_LEFT_PROPERTY, bars.left / density)
            shell.write(SHELL_INSET_TOP_PROPERTY, bars.top / density)
            shell.write(SHELL_INSET_RIGHT_PROPERTY, bars.right / density)
            shell.write(SHELL_INSET_BOTTOM_PROPERTY, bars.bottom / density)
            // After the insets, which the Qt thread applies first; only real ones, or READY's zeros would jump (#1713).
            if (insetsReceived) shell.write(SHELL_INSETS_KNOWN_PROPERTY, true)
        }
    }

    /**
     * #1713, at READY: when the insets listener has not delivered yet, asks for a dispatch, and after
     * [INSETS_FALLBACK_MS] shows the picture anyway, so a window that never dispatches insets is not left without it.
     */
    private fun awaitInsets() {
        if (insetsReceived) return
        val host = findViewById<FrameLayout>(R.id.ovt_host)
        ViewCompat.requestApplyInsets(host)
        host.postDelayed({
            if (!isDestroyed && !isFinishing && !insetsReceived) {
                Log.w(TAG, "OVT: no window insets after $INSETS_FALLBACK_MS ms; showing the picture without them (#1713)")
                insetsReceived = true
                applyInsets()
            }
        }, INSETS_FALLBACK_MS)
    }

    /**
     * Adds the Qt Quick UI. Constructing QtQuickView loads the Qt libraries and libovt_studio_<abi>.so, runs its
     * main() (which only starts the event loop on Android) and then loads the QML root.
     *
     * Not done in onCreate: as soon as Qt's platform plugin is ready, Qt 6.8's QtEmbeddedDelegate posts
     * QtDisplayManager.setApplicationDisplayMetrics() to the UI thread, which dereferences the decor view's
     * getRootWindowInsets() without a null check. Before the first traversal attaches the window those insets are
     * null, so a QtQuickView built in onCreate crashed with a NullPointerException in about half the emulator runs.
     * After attachment the insets are never null.
     *
     * The window attaches after the first onResume, so Qt's own resume callback has already been missed: OvtQtResume
     * sets the Qt application state to Active at once (Qt's start-up waits for UI-thread runnables that a Suspended
     * state parks), which runs the actions Qt queued (display metrics).
     *
     * The view joins the hierarchy only once Qt's start-up actions have run (OvtQtResume.whenStartupActionsRan, after
     * the native plugin is ready): attaching it queues QtView's createRootWindow, whose native side calls
     * QMetaObject::invokeMethod(qApp, ...), a silent no-op while main() has not yet created the QGuiApplication. An
     * early attach therefore lost the root window, and the QML root never loaded, whenever Qt started slowly (#581).
     */
    private fun addQtView(host: FrameLayout) {
        // Debuggable builds: Qt also logs the right-clicks and wheel events a window gets (ovt.pointer, WI-0.054 AT2),
        // next to the rules set in onCreate. Before the first QtQuickView: Qt reads the rules when it starts.
        if (logKeys) {
            val rules = Os.getenv("QT_LOGGING_RULES").orEmpty()
            if (!rules.contains(POINTER_LOG_RULE)) {
                val joined = if (rules.isEmpty()) POINTER_LOG_RULE else "$rules;$POINTER_LOG_RULE"
                Os.setenv("QT_LOGGING_RULES", joined, true)
            }
        }
        stopsAtViewCreation = activityStops
        // Issue #1652 test seam, debuggable builds only: the native side holds the window's exposes until the next
        // onStop of any MainActivity (this one at Home, or the previous one finishing after a CLEAR_TASK launch). A
        // test arms it for the next Qt view only: an intent extra would also arm the Activity that recreate() rebuilds.
        if (logKeys && holdNextQtExposesForTest) {
            holdNextQtExposesForTest = false
            heldExposeOwner = java.lang.ref.WeakReference(this)
            ShellBridgeNative.holdExposesForTest = true
            gateFirstDrawForTest()
        }
        val view = QtQuickView(this, SHELL_QML, QT_APP_LIBRARY)
        qtView = view
        hdrSurface.qtOrigin = view // the QML window pixels start at the Qt view's corner
        // Qt 6.8 can drop its first window surface and then never draw (#1386); this hands it over again. The test
        // extras act in debuggable builds only (QtSurfaceSwitches).
        val surface = QtSurfaceSwitches.from(logKeys) { intent?.getBooleanExtra(it, false) == true }
        OvtQtSurface.watch(view, surface.recover, surface.dropFirstForTest)
        if (logKeys) Log.i(TAG, "OVT: diag Qt view created id=$diagId ${OvtQtResume.describe()}")
        afterQtViewCreatedForTest?.invoke(this)
        // A status change after onDestroy finds the native QQuickView gone (SIGSEGV in rootObject()): drop it.
        view.setStatusChangeListener { status -> deliverShellStatus(view, status) }
        // Otherwise Qt's ActivityLifecycleCallbacks set the state at the next onResume.
        if (lifecycle.currentState.isAtLeast(Lifecycle.State.RESUMED)) OvtQtResume.activityAlreadyResumed()
        OvtQtResume.whenStartupActionsRan {
            qtStarted = true
            if (finishWhenQtStarted) {
                finishWhenQtStarted = false
                Log.i(TAG, "OVT: Qt started, finishing now")
                super.finish()
            } else if (!isFinishing && !isDestroyed) {
                Log.i(TAG, "OVT: Qt started, attaching the QtQuickView id=$diagId")
                host.addView(
                    view,
                    FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT),
                )
                overlay?.bringToFront() // the WI-0.051 debug overlay stays above the Qt view
            }
        }
    }

    /**
     * Issue #1687 test seam (QtViewWindowRaceTest), debuggable builds: when the Qt thread is held just before Qt calls
     * this Activity's QtView.addQtWindow (the view has no window reference yet), lets it go and waits, 2 s at most,
     * until addQtWindow has stored the window and posted its runnable. The destroy that follows then detaches the view
     * before that runnable runs, as when an Activity is destroyed while Qt builds its window.
     */
    private fun releaseHeldQtWindowForTest() {
        if (QtViewNative.windowSeamStateForTest() != QtViewNative.HELD || OvtQtResume.windowReferenceOf(qtView) != 0L) {
            return
        }
        QtViewNative.releaseWindowForTest()
        val deadline = SystemClock.uptimeMillis() + SEAM_ADD_WINDOW_WAIT_MS
        while (OvtQtResume.windowReferenceOf(qtView) == 0L && SystemClock.uptimeMillis() < deadline) Thread.sleep(5L)
        Thread.sleep(30L) // addQtWindow stores the parent's reference and posts its runnable right after
        val added = OvtQtResume.windowReferenceOf(qtView) != 0L
        Log.w(TAG, "OVT: test seam: destroying with addQtWindow's runnable pending, window added=$added")
    }

    /**
     * Issue #1652 test seam: holds this Activity's first draw until its QML root is ready and its held Qt window is
     * shown (exposable), DRAW_GATE_CAP_MS at most. Android stops (and destroys) the Activity a CLEAR_TASK launch
     * replaces only once the new one's window has drawn, so the older Activity's onStop comes after this window can
     * race, however slowly the machine loads the QML. The UI thread is never blocked: a pre-draw that returns false
     * only puts the draw off to the next frame.
     */
    private fun gateFirstDrawForTest() {
        val decor = window.decorView
        val since = SystemClock.uptimeMillis()
        val gate =
            object : ViewTreeObserver.OnPreDrawListener {
                override fun onPreDraw(): Boolean {
                    val waited = SystemClock.uptimeMillis() - since
                    val ready = isShellReady && ShellBridgeNative.heldWindowReadyForTest()
                    if (!ready && waited < DRAW_GATE_CAP_MS && !isFinishing) return false
                    decor.viewTreeObserver.removeOnPreDrawListener(this)
                    Log.w(TAG, "OVT: test seam: first draw let through after $waited ms, window ready=$ready (#1652)")
                    return true
                }
            }
        decor.viewTreeObserver.addOnPreDrawListener(gate)
    }

    /**
     * A status of [view]'s QML root. Not acted on once this Activity is finishing (#1712): its READY handler writes the
     * width, insets, recent list and any pending document through [ShellBridge], and those go to the process's one
     * shell root, which is the NEW Activity's after a relaunch (CLEAR_TASK), not this dying one's.
     */
    @VisibleForTesting
    internal fun deliverShellStatus(
        view: QtQuickView,
        status: QtQmlStatus,
    ) {
        Log.i(TAG, "OVT: QML root status $status receiver=$diagId current=${view === qtView} destroyed=$isDestroyed")
        if (isFinishing) {
            Log.i(TAG, "OVT: QML root status $status ignored, receiver=$diagId is finishing (#1712)")
        } else if (!isDestroyed && view === qtView) {
            onShellStatus(status)
        }
    }

    /** Test hook (WindowInsetsTest, #1567): the debug overlay of a debuggable build, else null. */
    @VisibleForTesting
    internal val debugOverlayForTest: DebugInfoOverlay?
        get() = overlay

    /** Test hook (FinishingShellStatusTest): [deliverShellStatus] of this Activity's own view. */
    @VisibleForTesting
    internal fun deliverShellStatusForTest(status: QtQmlStatus) = deliverShellStatus(qtView, status)

    /** Test hook (FinishingShellStatusTest): the pushes a width change, new insets and a new recent list make. */
    @VisibleForTesting
    internal fun pushShellStateForTest() {
        pushWindowWidth(resources.configuration)
        applyInsets()
        pushRecentToShell(recentFiles.entries)
    }

    /**
     * Test hook (SiblingSurfaceTest, HdrSurfaceTest; WI-A.454): the display as an HDR PQ display (true), or the real
     * one again (false), for both the app's DisplayCaps (View ▸ HDR output is then enabled on the SDR emulator) and
     * the sibling's NativeSurfaceHost backend ([SiblingWindow.forceDisplayForTest], which a display change such as a
     * rotation does not undo). Debuggable builds only. UI thread.
     */
    @VisibleForTesting
    internal fun forceHdrDisplayForTest(hdr: Boolean) = forceDisplayForTest(if (hdr) "hdr" else "")

    /** Test hook (HdrSurfaceTest): as [forceHdrDisplayForTest], an SDR display, on an HDR panel too. */
    @VisibleForTesting
    internal fun forceSdrDisplayForTest() = forceDisplayForTest("sdr")

    private fun forceDisplayForTest(mode: String) {
        if (applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE == 0) return
        SiblingWindow.forceDisplayForTest(
            when (mode) {
                "hdr" -> true
                "sdr" -> false
                else -> null
            },
        )
        shell.write(SHELL_DISPLAY_FOR_TEST, "$mode:${++displayWritesForTest}")
    }

    private var displayWritesForTest = 0

    /**
     * Test hook (SiblingSurfaceTest): the main Picture panel shows a synthetic 64x36 PQ picture of [bits] bits and luma
     * [code], for a picture no file gives. Debuggable builds only. Every call shows it again, the same values too
     * ("<bits>:<code>:<sequence>", #2071): the stream's own decoded picture may have replaced it since.
     */
    @VisibleForTesting
    internal fun showTestPictureForTest(
        bits: Int,
        code: Int,
    ) {
        if (applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE != 0) {
            shell.write(SHELL_TEST_PICTURE_FOR_TEST, "$bits:$code:${++testPictureWritesForTest}")
        }
    }

    private var testPictureWritesForTest = 0

    /** Test hook (HdrSurfaceTest, WI-A.454 part b): View ▸ HDR output on or off without a key. Debuggable builds only. */
    @VisibleForTesting
    internal fun setHdrOutputForTest(on: Boolean) {
        if (applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE != 0) {
            shell.write(SHELL_HDR_OUTPUT_FOR_TEST, "$on:${++hdrOutputWritesForTest}")
        }
    }

    private var hdrOutputWritesForTest = 0

    /** Test hook (HdrSurfaceTest): the main Picture panel draws one more frame. Debuggable builds only. */
    @VisibleForTesting
    internal fun redrawPictureForTest() {
        if (applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE != 0) {
            shell.write(SHELL_REDRAW_FOR_TEST, ++redrawsForTest)
        }
    }

    private var redrawsForTest = 0

    /**
     * Test hook (SiblingSurfaceTest, #1986): opens or closes AndroidShell's small test popup in the window's top-left
     * corner. Any popup withdraws NATIVE on Android, and this one covers no picture row. Debuggable builds only.
     */
    @VisibleForTesting
    internal fun testPopupForTest(open: Boolean) {
        if (applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE != 0) {
            shell.write(SHELL_TEST_POPUP_FOR_TEST, "${if (open) "open" else "close"}:${++testPopupWritesForTest}")
        }
    }

    private var testPopupWritesForTest = 0

    /**
     * Test hook (SiblingSurfaceTest AT1, #1968): HdrView's tone mapping (§10.2.3 ToneMap: 0 Auto ... 3 Spline), so a
     * pixel check can run with peak detection off (§10.3.4 R-TM-1: off in tests). Not kept: the app starts with Auto.
     * Debuggable builds only.
     */
    @VisibleForTesting
    internal fun setToneMapForTest(toneMap: Int) {
        if (applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE != 0) {
            shell.write(SHELL_TONE_MAP_FOR_TEST, "$toneMap:${++toneMapWritesForTest}")
        }
    }

    private var toneMapWritesForTest = 0

    /**
     * Test hook (HdrSurfaceTest, WI-A.454 part b, D's P6): the main Picture panel shows the WI-0.052 PQ (or HLG) test
     * pattern as a decoded picture. Debuggable builds only.
     */
    @VisibleForTesting
    internal fun showPatternPictureForTest(hlg: Boolean) {
        if (applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE != 0) {
            shell.write(SHELL_TEST_PICTURE_FOR_TEST, "pattern:${if (hlg) "hlg" else "pq"}:${++testPictureWritesForTest}")
        }
    }

    /** Test hook (FinishingShellStatusTest): how many property writes this Activity has handed to the shell root. */
    @VisibleForTesting
    internal val shellWritesForTest: Int
        get() = shell.writes

    /** Called on the UI thread whenever the QML root's status changes (QtQmlStatusChangeListener). */
    private fun onShellStatus(status: QtQmlStatus) {
        when (status) {
            QtQmlStatus.READY -> {
                exposeShellTitle()
                shellReady = true
                pushWindowWidth(resources.configuration) // a resize while the QML loaded
                applyInsets() // insets that arrived while the QML loaded
                awaitInsets()
                bindPictureSurface()
                bindUiState()
                bindFiles()
                pushNightMode(resources.configuration)
                // The test layout first: the reads below then start after its write on the Qt thread (round 7 of
                // WI-A.460 on the emulator).
                applyLayoutForTest()
                followShellTheme()
                followDebugHandleLift()
                followSystemBars()
            }
            QtQmlStatus.ERROR -> Log.e(TAG, "OVT-FATAL: the QML root $SHELL_QML failed to load")
            else -> Unit
        }
    }

    /**
     * Gives the Qt view an accessibility node that carries the product name the loaded QML root shows.
     *
     * Qt 6.8 exposes the Qt Quick accessibility tree only through its own QtActivity: QtEmbeddedDelegate, which
     * backs QtQuickView, registers no QtAccessibilityInterface (nor in Qt 6.9 or 6.10), so TalkBack and UI Automator
     * see the embedded view as one opaque node (issue #547). Until Qt supports it, the view itself carries the root's
     * `productName` property as its text and content description. The value is read from the QML root once it is
     * READY, so the node appears only after the QML has loaded, and it holds what the QML shows, not a copy of the
     * Android string resource.
     */
    private fun exposeShellTitle() {
        shell.read(SHELL_TITLE_PROPERTY) { value -> runOnUiThread { if (!isDestroyed) exposeShellTitle(value as? String) } }
    }

    private fun exposeShellTitle(title: String?) {
        if (title.isNullOrEmpty()) {
            Log.w(TAG, "OVT: the QML root has no '$SHELL_TITLE_PROPERTY' property; no accessibility title")
            return
        }
        qtView.importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_YES
        qtView.contentDescription = title
        qtView.accessibilityDelegate =
            object : View.AccessibilityDelegate() {
                override fun onInitializeAccessibilityNodeInfo(
                    host: View,
                    info: AccessibilityNodeInfo,
                ) {
                    super.onInitializeAccessibilityNodeInfo(host, info)
                    info.text = title
                }
            }
        Log.i(TAG, "OVT: QML root ready, title '$title'")
    }

    /** WI-A.400 (§11.5.5 items 1, 3): the HDR surface follows the root's `pictureSurfaceChanged(string)`. */
    private fun bindPictureSurface() {
        qtView.connectSignalListener(
            SHELL_PICTURE_SIGNAL,
            String::class.java,
            QtSignalListener<String> { _, text ->
                val geometry = PictureGeometry.parse(text)
                if (geometry == null) {
                    Log.w(TAG, "OVT: bad picture geometry '$text'")
                } else {
                    pictureGeometry = geometry
                    hdrSurface.onPictureGeometry(geometry)
                }
            },
        )
    }

    /** The last picture area the QML root reported (WI-A.400); written on the Qt thread. */
    @Volatile
    private var pictureGeometry: PictureGeometry? = null

    /** Test hook (HdrSurfaceGeometryTest): the last picture area and visibility the QML root reported. */
    @VisibleForTesting
    internal val reportedPictureGeometry: PictureGeometry?
        get() = pictureGeometry

    /** Test hook (HdrSurfaceGeometryTest): the HDR sibling. */
    @VisibleForTesting
    internal val hdrSurfaceView: HdrSurfaceView
        get() = hdrSurface

    /**
     * WI-A.455 (§11.5.7): listens to the root's `uiStateSaved(json)` and hands it the saved state. The root publishes
     * nothing until `restoredState` is set, so this is set even when there is nothing to restore ("{}").
     */
    private fun bindUiState() {
        qtView.connectSignalListener(
            SHELL_STATE_SIGNAL,
            String::class.java,
            QtSignalListener<String> { _, json -> onUiStateSaved(json) },
        )
        val restore = pendingRestore
        pendingRestore = null
        Log.i(TAG, "OVT: restoring saved GUI state: ${restore?.length ?: 0} chars")
        shell.write(SHELL_RESTORE_PROPERTY, restore ?: NO_SAVED_STATE)
    }

    /**
     * WI-A.452b (§11.5.6): the shell's File ▸ Open…, Welcome page, recent entries and export action come here
     * (root signals), and every document opened here goes to the shell's Project by URI ([showInShell]).
     */
    private fun bindFiles() {
        qtView.connectSignalListener(
            SHELL_OPEN_SIGNAL,
            Void::class.java,
            QtSignalListener<Void> { _, _ -> runOnUiThread { onOpenRequested() } },
        )
        qtView.connectSignalListener(
            SHELL_RECENT_SIGNAL,
            String::class.java,
            QtSignalListener<String> { _, uri -> runOnUiThread { onRecentOpenRequested(uri) } },
        )
        qtView.connectSignalListener(
            SHELL_EXPORT_SIGNAL,
            String::class.java,
            QtSignalListener<String> { _, name -> runOnUiThread { onExportRequested(name) } },
        )
        qtView.connectSignalListener(
            SHELL_BACK_SIGNAL,
            Boolean::class.javaObjectType,
            QtSignalListener<Boolean> { _, consumable -> runOnUiThread { onBackConsumable(consumable) } },
        )
        pushRecentToShell(recentFiles.entries)
        pendingShellDocument?.let {
            pendingShellDocument = null
            shell.write(SHELL_DOCUMENT_PROPERTY, it)
        }
    }

    /**
     * #1872: hands Android's night mode to the shell (`systemNight`), which the "System" theme follows. Qt 6.8.3 reports
     * the night mode only for a QtActivity, so an embedded QtQuickView's palette stays light. Calling Qt's own native
     * (QtDisplayManager.handleUiDarkModeChanged) instead also reloads Qt's Android style: on the Pixel Fold the Menu
     * popups then took the platform's dark palette in the light theme and a font about 2.6 times too large, so Qt's
     * colour scheme is left alone and only OVT's theme follows.
     */
    private fun pushNightMode(config: Configuration) {
        val night = (config.uiMode and Configuration.UI_MODE_NIGHT_MASK) == Configuration.UI_MODE_NIGHT_YES
        shell.write(SHELL_SYSTEM_NIGHT_PROPERTY, night)
    }

    /**
     * #1864: the system bar icons stay readable over the root's inset area, which is light grey in the light theme
     * (OvtStyle.window): dark icons there, light icons in the dark theme. The root's `darkTheme` is read once at READY
     * and followed through `darkThemeReported`.
     */
    private fun followShellTheme() =
        followShellValue(SHELL_DARK_THEME_PROPERTY, SHELL_DARK_THEME_SIGNAL, Boolean::class.javaObjectType, { it as? Boolean }) {
            onShellTheme(it)
        }

    private fun followDebugHandleLift() {
        if (overlay == null) return // a release build has no debug overlay
        followShellValue(
            SHELL_DEBUG_HANDLE_LIFT_PROPERTY,
            SHELL_DEBUG_HANDLE_LIFT_SIGNAL,
            Double::class.javaObjectType,
            { (it as? Number)?.toDouble() },
        ) { onDebugHandleLift(it) }
    }

    /** UI thread: the generation of the newest read that [followShellValue] started, per property. */
    private val shellFollowGenerations = HashMap<String, Int>()

    /**
     * Follows `root.<property>` through its change [signal] and hands each value to [apply] on the UI thread, the
     * last state winning. A read and a signal come back on different paths, so they can arrive out of order: on the
     * emulator the READY read of the bar mode, started before the test layout's write, answered "player" after the
     * switch to panels had been signalled, so the window kept the player's bars and light icons over the panel layout
     * (round 7 of WI-A.460). Now every signal starts a fresh read, and only the newest read's answer is applied.
     */
    private fun <T : Any> followShellValue(
        property: String,
        signal: String,
        type: Class<T>,
        convert: (Any?) -> T?,
        apply: (T?) -> Unit,
    ) {
        fun readNow() {
            val generation = (shellFollowGenerations[property] ?: 0) + 1
            shellFollowGenerations[property] = generation
            shell.read(property) { value ->
                runOnUiThread { if (shellFollowGenerations[property] == generation) apply(convert(value)) }
            }
        }
        qtView.connectSignalListener(
            signal,
            type,
            QtSignalListener<T> { _, value ->
                runOnUiThread {
                    apply(value)
                    readNow()
                }
            },
        )
        readNow()
    }

    private fun onDebugHandleLift(lift: Double?) {
        if (isDestroyed || lift == null || lift.isNaN() || lift == debugHandleLiftDp) return
        debugHandleLiftDp = lift
        placeDebugOverlay()
    }

    private fun onShellTheme(dark: Boolean?) {
        if (isDestroyed || dark == null) return
        shellDark = dark
        setSystemBarIconsDark(!dark && systemBarsMode == SYSTEM_BARS_PANELS)
    }

    /**
     * §11.5.8 item 1 (WI-A.460b): in the player layout the system bars hide while the player's controls do, and come
     * back for a swipe from the edge or with the controls. The root reports "panels", "player" (controls shown) or
     * "immersive" (`systemBarsModeReported`). The window keeps its size, so no configuration change follows; only the
     * insets do (applyInsets). Over the player's black picture and dark scrims the icons are light in either theme.
     */
    private fun followSystemBars() =
        followShellValue(SHELL_SYSTEM_BARS_PROPERTY, SHELL_SYSTEM_BARS_SIGNAL, String::class.java, { it as? String }) {
            onSystemBarsMode(it)
        }

    private fun onSystemBarsMode(mode: String?) {
        if (isDestroyed || mode == null || mode == systemBarsMode) return
        systemBarsMode = mode
        WindowCompat.getInsetsController(window, window.decorView).apply {
            systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            if (mode == SYSTEM_BARS_IMMERSIVE) {
                hide(WindowInsetsCompat.Type.systemBars())
            } else {
                show(WindowInsetsCompat.Type.systemBars())
            }
        }
        setSystemBarIconsDark(!shellDark && mode == SYSTEM_BARS_PANELS)
        Log.i(TAG, "OVT: system bars $mode")
        // WI-A.404 (§10.4.3): the player fills the window, controls shown or hidden; the panel layout is mixed SDR/HDR.
        if (::hdrSurface.isInitialized) hdrSurface.setPictureFillsWindow(mode != SYSTEM_BARS_PANELS)
    }

    /**
     * Instrumented runs choose the layout (§11.5.2 panels, §11.5.8 player, WI-A.460) with the launch intent's
     * [EXTRA_LAYOUT_FOR_TEST], which only a debuggable build reads: androidTest's TestLaunch sets it, "panels" for the
     * tests written for the panel layout, "player" for those of the player. The intent survives recreation, so a
     * recreated Activity keeps its layout. Without it the user's setting applies (`android.layout`, player by default).
     * The setting itself is not touched.
     */
    private fun applyLayoutForTest() {
        if (applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE == 0) return
        val layout = intent?.getStringExtra(EXTRA_LAYOUT_FOR_TEST) ?: return
        Log.i(TAG, "OVT: layout for test $layout")
        shell.write(SHELL_LAYOUT_FOR_TEST, layout)
    }

    /**
     * Test hook (PlayerLayoutTest, WI-A.460b): whether the status bar and the navigation bar are shown now, in that
     * order. Each type on its own: `isVisible(systemBars())` is true only when every type in the mask is, and that mask
     * also holds the caption bar, which a full-screen window does not have (the Fold's round 3 never saw it true).
     * WI-A.460b acceptance test 3 asks for exactly this (§11.5.8, spec pass 107).
     */
    @VisibleForTesting
    internal fun systemBarsShownForTest(): Pair<Boolean, Boolean> {
        val insets = ViewCompat.getRootWindowInsets(window.decorView)
        return Pair(
            insets?.isVisible(WindowInsetsCompat.Type.statusBars()) ?: true,
            insets?.isVisible(WindowInsetsCompat.Type.navigationBars()) ?: true,
        )
    }

    private fun setSystemBarIconsDark(darkIcons: Boolean) {
        WindowCompat.getInsetsController(window, window.decorView).apply {
            isAppearanceLightStatusBars = darkIcons
            isAppearanceLightNavigationBars = darkIcons
        }
    }

    /** Test hook (WindowInsetsTest, #1864): whether the status and navigation bars draw dark icons, in that order. */
    @VisibleForTesting
    internal fun systemBarIconsDarkForTest(): Pair<Boolean, Boolean> =
        WindowCompat.getInsetsController(window, window.decorView).let {
            it.isAppearanceLightStatusBars to it.isAppearanceLightNavigationBars
        }

    /** Test hook (WindowInsetsTest, #1864): runs View ▸ Theme ▸ [theme] ("light", "dark", "system"). Debuggable only. */
    @VisibleForTesting
    internal fun setThemeForTest(theme: String) {
        if (applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE != 0) {
            shell.write(SHELL_THEME_FOR_TEST, "")
            shell.write(SHELL_THEME_FOR_TEST, theme)
        }
    }

    private fun onBackConsumable(consumable: Boolean) {
        if (isDestroyed) return
        shellBackConsumable = consumable
    }

    @VisibleForTesting
    internal fun onOpenRequested() {
        if (isFinishing || isDestroyed) return
        Log.i(TAG, "OVT: shell asks for the document picker")
        filePicker.pick()
    }

    @VisibleForTesting
    internal fun onRecentOpenRequested(uri: String?) {
        if (isFinishing || isDestroyed || uri == null) return
        val entry = recentFiles.entries.firstOrNull { it.uri.toString() == uri }
        if (entry != null) filePicker.reopen(entry) else Log.w(TAG, "OVT: no recent entry for $uri")
    }

    @VisibleForTesting
    internal fun onExportRequested(suggestedName: String? = null) {
        if (isFinishing || isDestroyed) return
        Log.i(TAG, "OVT: shell asks to export the container JSON")
        exportContainerJson(suggestedName)
    }

    /**
     * WI-A.452c (#1322): File ▸ Export ▸ Container as JSON…. `ACTION_CREATE_DOCUMENT` picks the document, the URI goes
     * back to the shell ([SHELL_EXPORT_TARGET_PROPERTY]) and the app's export job writes the core's ContainerTree JSON
     * to a write descriptor of it (`ContentFds.openWriteFd`), the bytes the desktop writes.
     */
    private fun exportContainerJson(suggestedName: String?) {
        val name = suggestedName?.takeIf { it.isNotBlank() } ?: "container.json"
        exporter.export(
            ExportDocument.Request(name, "application/json", onUri = { uri ->
                shellExportSeq += 1
                val json = JSONObject().put("uri", uri.toString()).put("name", name).put("seq", shellExportSeq)
                if (shellReady) shell.write(SHELL_EXPORT_TARGET_PROPERTY, json.toString())
            }),
        )
    }

    /**
     * Tests: a property of the QML root once it is READY (WI-A.452b), else null. Never blocks: it returns the value
     * the last call's read brought back from the Qt thread and starts a new read, so a test polls it (any thread).
     */
    @VisibleForTesting
    internal fun shellValue(name: String): Any? = if (shellReady) shell.refresh(name) else null

    /**
     * Tests: `root.<name>` as it is now. [shellValue] returns the value of the read before (one poll old, or null
     * before the first), which is fine in a polling wait but not for a value read once (HdrSurfaceTest, SiblingSurfaceTest).
     * Not on the UI thread; null after [timeoutMs] or before the shell is READY.
     */
    @VisibleForTesting
    internal fun shellValueNow(
        name: String,
        timeoutMs: Long = 5_000,
    ): Any? {
        if (!shellReady) return null
        val latch = java.util.concurrent.CountDownLatch(1)
        val value =
            java.util.concurrent.atomic
                .AtomicReference<Any?>()
        shell.read(name) {
            value.set(it)
            latch.countDown()
        }
        latch.await(timeoutMs, java.util.concurrent.TimeUnit.MILLISECONDS)
        return value.get()
    }

    /** Tests: [shellValue] of a string property. */
    @VisibleForTesting
    internal fun shellProperty(name: String): String? = shellValue(name) as? String

    /** Hands a document this Activity opened to the shell (now, or once the QML root is READY). */
    private fun showInShell(opened: FilePicker.OpenedFile) {
        // The local copy of GUI-AND-0001 is a file:// URI: the shell takes its path.
        val location = if (opened.uri.scheme == "file") opened.uri.path ?: return else opened.uri.toString()
        shellDocumentSeq += 1
        val json =
            JSONObject()
                .put("uri", location)
                .put("name", opened.displayName)
                .put("seq", shellDocumentSeq)
                .toString()
        if (shellReady) shell.write(SHELL_DOCUMENT_PROPERTY, json) else pendingShellDocument = json
    }

    private fun pushRecentToShell(entries: List<RecentFiles.Entry>) {
        if (!shellReady) return
        val list = JSONArray()
        for (e in entries) {
            list.put(
                JSONObject()
                    .put("uri", e.uri.toString())
                    .put("name", e.displayName)
                    .put("codec", e.codec)
                    .put("lastOpened", e.lastOpened),
            )
        }
        shell.write(SHELL_RECENT_PROPERTY, list.toString())
    }

    /** Called by Qt (any thread) with the state the QML root published. */
    private fun onUiStateSaved(json: String?) {
        if (json.isNullOrEmpty()) return
        uiState = json
        publishedState = true
        val started = restoreStartedAt
        if (started != 0L) {
            restoreStartedAt = 0L
            Log.i(TAG, "OVT: GUI state restored ${SystemClock.uptimeMillis() - started} ms after onCreate")
        }
    }

    override fun onSaveInstanceState(outState: Bundle) {
        super.onSaveInstanceState(outState)
        val state = uiState ?: return
        if (state.length > MAX_UI_STATE_CHARS) {
            Log.w(TAG, "OVT: GUI state of ${state.length} chars not saved (over $MAX_UI_STATE_CHARS)")
            return
        }
        outState.putString(KEY_UI_STATE, state)
    }

    /** Test hook (StateRestoreTest): the GUI state that onSaveInstanceState would save now. */
    @VisibleForTesting
    internal val savedUiState: String?
        get() = uiState

    /** Test hook (StateRestoreTest): true once the QML root is READY and has been handed the saved state. */
    @VisibleForTesting
    internal val isShellReady: Boolean
        get() = shellReady

    /**
     * Test hook (StateRestoreTest): true when this instance was created from a saved GUI state and its own QML root has
     * published since, so [savedUiState] is what the new engine shows rather than the Bundle's copy.
     */
    @VisibleForTesting
    internal val restoredFromBundle: Boolean
        get() = createdWithState && publishedState

    /** Test hook (DecodePictureTest): `root.<name> = value` on the live QML root. */
    @VisibleForTesting
    internal fun writeShellForTest(
        name: String,
        value: Any,
    ) {
        check(shellReady) { "the QML root is not READY" }
        shell.write(name, value)
    }

    /**
     * Test hook (SmokeTest, WI-1.577b, #2053), debuggable builds only: turns on the QML root's debug hooks, which load
     * the debug source set's assets/ovt/TestHooks.qml. A release build ignores the call (and has no such file).
     */
    @VisibleForTesting
    internal fun enableSmokeHooksForTest() {
        if (applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE == 0) return
        check(shellReady) { "the QML root is not READY" }
        shell.write("debugHooks", true)
    }

    /** Test hook (StateRestoreTest): applies a GUI state to the live QML root, as a restore does. */
    @VisibleForTesting
    internal fun applyUiStateForTest(json: String) {
        check(shellReady) { "the QML root is not READY" }
        shell.write(SHELL_RESTORE_PROPERTY, json)
    }

    /**
     * Test hook (WindowInsetsTest, WI-A.451): where the Qt view sits in the window and what the QML root pads, so that
     * a test can check that the view stays full-window at the origin (Qt 6.8 maps touches wrongly otherwise, see
     * [keepInsideSystemBars]) and that the root's insets are the window's.
     */
    @VisibleForTesting
    internal fun shellGeometryForTest(): ShellGeometry {
        check(shellReady) { "the QML root is not READY" }
        val location = IntArray(2).also { qtView.getLocationInWindow(it) }
        val host = qtView.parent as View
        val density = resources.displayMetrics.density.toDouble()

        // The root's insets as the last poll read them (shellValue never blocks the UI thread on the Qt thread).
        fun insetPx(name: String): Int = (((shellValue(name) as? Number)?.toDouble() ?: 0.0) * density).roundToInt()
        return ShellGeometry(
            viewLeft = location[0],
            viewTop = location[1],
            viewWidth = qtView.width,
            viewHeight = qtView.height,
            windowWidth = window.decorView.width,
            windowHeight = window.decorView.height,
            hostPadding = Insets.of(host.paddingLeft, host.paddingTop, host.paddingRight, host.paddingBottom),
            windowInsets = windowInsets,
            shellInsets =
                Insets.of(
                    insetPx(SHELL_INSET_LEFT_PROPERTY),
                    insetPx(SHELL_INSET_TOP_PROPERTY),
                    insetPx(SHELL_INSET_RIGHT_PROPERTY),
                    insetPx(SHELL_INSET_BOTTOM_PROPERTY),
                ),
        )
    }

    /** What [shellGeometryForTest] returns; every value in px. */
    @VisibleForTesting
    internal data class ShellGeometry(
        val viewLeft: Int,
        val viewTop: Int,
        val viewWidth: Int,
        val viewHeight: Int,
        val windowWidth: Int,
        val windowHeight: Int,
        val hostPadding: Insets,
        val windowInsets: Insets,
        val shellInsets: Insets,
    )

    override fun onResume() {
        super.onResume()
        resumedInstance = java.lang.ref.WeakReference(this)
        if (rebuildWhenResumed) {
            rebuildWhenResumed = false
            rebuildForLostSceneGraph()
        }
        if (logKeys) Log.i(TAG, "OVT: diag onResume id=$diagId ${OvtQtResume.describe()}")
    }

    /**
     * Issue #1525: an Activity that is being finished or recreated will be destroyed within ms. When Qt's native plugin
     * becomes ready after this point its delegate would queue setApplicationDisplayMetrics on the dying Activity, and
     * the action can run after onDestroy: null insets, NPE (seen on main's emulator smoke, 11 ms after nativeReady).
     * Drop the delegate's start-up action now, not only in onDestroy. Called from onPause and onStop: an Activity that
     * was paused earlier (notification shade, a dialog) and is finished later gets no second onPause.
     */
    private fun dropQtStartupWhenGoingAway(phase: String) {
        if (::qtView.isInitialized && !qtStarted && (isFinishing || isChangingConfigurations) && !raceFixOff) {
            Log.i(TAG, "OVT: $phase before Qt started and going away, finishing=$isFinishing")
            OvtQtResume.dropStartupActionsOf(this)
        }
    }

    /**
     * Issue #1712: an Activity that is finishing or being recreated writes no more to the shell. Every write goes to the
     * process's one shell root, which from here on is the NEW Activity's (a relaunch, a recreation): a late width,
     * inset, recent-list or document write of this one would land there. Closing the bridge at onPause covers all of
     * them at once; nothing needs it afterwards: the GUI state is saved from the copy the signal listener keeps
     * ([onSaveInstanceState]), not read from the root, and the new Activity writes its own state. [onDestroy] closes it
     * again (a no-op).
     */
    private fun closeShellWhenGoingAway() {
        if (isFinishing || isChangingConfigurations) shell.close()
    }

    override fun onPause() {
        if (resumedInstance?.get() === this) resumedInstance = null
        dropQtStartupWhenGoingAway("pausing")
        hideQtWindowWhenGoingAway("pausing")
        closeShellWhenGoingAway()
        if (logKeys) Log.i(TAG, "OVT: diag onPause id=$diagId finishing=$isFinishing ${OvtQtResume.describe()}")
        super.onPause()
    }

    override fun onStart() {
        super.onStart()
        watchHeadroom(currentDisplay())
        // §13.4.7 external displays (WI-0.054): a change of the display the window is on (its HDR mode, or a move).
        displayWatcher.start()
    }

    override fun onStop() {
        activityStops += 1 // #1652: before super.onStop, where Qt suspends
        dropQtStartupWhenGoingAway("stopping")
        hideQtWindowWhenGoingAway("stopping")
        if (logKeys) Log.i(TAG, "OVT: diag onStop id=$diagId ${OvtQtResume.describe()}")
        displayWatcher.stop()
        unwatchHeadroom()
        // Issue #1652 test seam (debuggable builds, armed by a test): the Qt thread queues the held expose now, while
        // Qt is Inactive, and processes it only after super.onStop has stopped Qt (see shell_bridge_android.cpp). The
        // held window may be another Activity's (the newer one of a relaunch): its render thread then fails in the
        // moment before the #1464 restore below, so the restore waits until the expose has been processed.
        val heldOwner = heldExposeOwner?.get()
        var releaseAfterStop = false
        if (heldOwner != null) {
            heldExposeOwner = null
            releaseAfterStop = ShellBridgeNative.armHeldExposeForTest()
            heldOwner.exposeReplayedForTest = releaseAfterStop
            Log.i(TAG, "OVT: test seam: held Qt expose queued, Qt thread waiting for onStop: $releaseAfterStop")
        }
        super.onStop()
        if (releaseAfterStop) {
            Log.i(TAG, "OVT: test seam: releasing the Qt thread after super.onStop, ${OvtQtResume.describe()}")
            ShellBridgeNative.releaseHeldExposeForTest(OvtQtResume.isSuspended())
            ShellBridgeNative.awaitHeldExposeProcessedForTest()
        }
        // Issue #1464: Qt's delegate of THIS Activity sets the process-wide Qt state to Suspended in its
        // onActivityStopped (inside super.onStop above). When a newer MainActivity has resumed already (a relaunch:
        // the new one resumes before the old one stops) that leaves Qt Suspended under a visible Activity for good: the
        // QML loads but its actions are parked, no status, blank UI. Put the state back to Active.
        // Only when that Activity has its Qt view: one that has not created it yet sets Qt Active itself, from addQtView.
        val current = resumedInstance?.get()
        if (!raceFixOff && current != null && current !== this && current.hasQtView) {
            Log.i(TAG, "OVT: stopped while another MainActivity is resumed, Qt back to Active")
            OvtQtResume.activityAlreadyResumed()
        }
    }

    /** §10.4.3: the live headroom (API 34+) of [display] for DisplayTarget.headroom. */
    private fun watchHeadroom(display: Display) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.UPSIDE_DOWN_CAKE && display.isHdrSdrRatioAvailable) {
            display.registerHdrSdrRatioChangedListener(mainExecutor, headroomListener)
            headroomDisplay = display
            OvtNative.setHeadroom(hdrSurface.session, display.hdrSdrRatio)
            hdrSurface.onHdrSdrRatio(display.hdrSdrRatio)
        }
    }

    private fun unwatchHeadroom() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.UPSIDE_DOWN_CAKE) {
            headroomDisplay?.unregisterHdrSdrRatioChangedListener(headroomListener)
        }
        headroomDisplay = null
    }

    /** The display the Activity is on (Context.getDisplay needs API 30; minSdk is 28). */
    @Suppress("DEPRECATION")
    private fun currentDisplay(): Display =
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            display ?: windowManager.defaultDisplay
        } else {
            windowManager.defaultDisplay
        }

    /**
     * WI-A.451 (§11.5.2): a resize (split-screen, freeform, desktop windowing) changes the Configuration without
     * recreating the Activity (manifest configChanges). The QML root gets the window width in dp from here, when
     * Android reports it, rather than by polling or from a QML item width (device pixels on Android).
     */
    override fun onConfigurationChanged(newConfig: Configuration) {
        super.onConfigurationChanged(newConfig)
        pushWindowWidth(newConfig)
        if (shellReady) pushNightMode(newConfig) // #1872: night mode on or off; uiMode never recreates the Activity
        // WI-0.054: a free-form resize, a split-screen change or a move to another display arrives here, never as a
        // recreation; the Qt view and the HDR surface are MATCH_PARENT children of ovt_host and follow the new size.
        Log.i(
            TAG,
            "OVT: window resized to ${newConfig.screenWidthDp}x${newConfig.screenHeightDp} dp " +
                "without recreation (onCreate count=$createCount, multiWindow=$isInMultiWindowMode)",
        )
        // #1416: locale, layout direction, font scale, mcc/mnc and colour mode no longer recreate the Activity. The
        // line names what arrived, so a crash report shows which change fired.
        Log.i(
            TAG,
            "OVT: configuration changed fontScale=${newConfig.fontScale} locales=${newConfig.locales} " +
                "layoutDirection=${newConfig.layoutDirection} mcc=${newConfig.mcc} mnc=${newConfig.mnc} " +
                "colorMode=0x${Integer.toHexString(newConfig.colorMode)}",
        )
        if (newConfig.fontScale != lastFontScale) {
            lastFontScale = newConfig.fontScale
            overlay?.applyFontScale() // a TextView keeps the pixel size it resolved at creation
        }
        // The shell's strings come from QML and the dialogs use system strings, so a locale change needs nothing more.
        reevaluateDisplay("configuration")
    }

    /**
     * §13.4.7 (WI-0.054): split-screen or free-form windowing switched on or off. Android sends the new
     * Configuration here as well as to [onConfigurationChanged]; the window width goes to the shell from either.
     */
    override fun onMultiWindowModeChanged(
        isInMultiWindowMode: Boolean,
        newConfig: Configuration,
    ) {
        super.onMultiWindowModeChanged(isInMultiWindowMode, newConfig)
        val size = "${newConfig.screenWidthDp}x${newConfig.screenHeightDp}"
        Log.i(TAG, "OVT: multi-window mode $isInMultiWindowMode, $size dp")
        pushWindowWidth(newConfig)
    }

    /**
     * Re-reads what the window's display can show (§10.4.3, §13.4.7 external displays) after a configuration change
     * or a change of the display itself ([displayWatcher]): a move to an external monitor, or an HDR mode switched on
     * or off. The headroom listener follows the window to its new display. [onlyIfChanged]: a display reports many
     * changes (a variable refresh rate switches modes all the time); nothing is pushed unless what it can show changed.
     */
    private fun reevaluateDisplay(
        reason: String,
        onlyIfChanged: Boolean = false,
    ) {
        val before = displayCaps
        if (before != null && ::hdrSurface.isInitialized) {
            val display = currentDisplay()
            if (headroomDisplay != null && headroomDisplay?.displayId != display.displayId) {
                Log.i(TAG, "OVT: window moved to display ${display.displayId} ($reason)")
                unwatchHeadroom()
                watchHeadroom(display)
            }
            val now = DisplayCaps.query(display)
            if (onlyIfChanged && now.toString() == before.toString()) return
            displayCaps = now
            if (now.hdrCapable != before.hdrCapable) {
                // Never recreate() here: during a cold start Qt still holds the old Activity (#1416). Nor setFormat on
                // the live view: from API 31 it can arrive as surfaceChanged, which keeps the old dataspace. Re-attach
                // instead: the launch path (configure before attach) with its detach/attach ordering.
                Log.i(TAG, "OVT: display HDR capability changed ($before -> $now; $reason)")
                window.colorMode = if (now.hdrCapable) ActivityInfo.COLOR_MODE_HDR else ActivityInfo.COLOR_MODE_DEFAULT
                val host = findViewById<FrameLayout>(R.id.ovt_host)
                host.removeView(hdrSurface) // surfaceDestroyed -> nativeSurfaceDestroyed
                hdrSurface.configure(now)
                host.addView(hdrSurface, 0, surfaceParams) // index 0: below the Qt view; surfaceCreated -> attach
            } else {
                now.pushToNative(hdrSurface.session)
            }
        }
    }

    private fun pushWindowWidth(config: Configuration) {
        Log.i(TAG, "OVT: configuration screenWidthDp=${config.screenWidthDp} shellReady=$shellReady")
        if (shellReady && config.screenWidthDp != Configuration.SCREEN_WIDTH_DP_UNDEFINED) {
            shell.write(SHELL_WIDTH_PROPERTY, config.screenWidthDp)
        }
    }

    // launchMode singleTask: a second VIEW/SEND reaches the running Activity here, without recreating it.
    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
        filePicker.handleIntent(intent)
    }

    /** Exports the open file's info JSON (the debug overlay's "Export info…"; WI-A.452 export flow). */
    private fun exportInfo() {
        val file = OvtSession.current ?: return
        val json = OvtNative.infoJson(file.handle) ?: return
        exporter.export(
            ExportDocument.Request("${file.displayName}.info.json", "application/json") { out ->
                out.write(json.toByteArray(Charsets.UTF_8))
            },
        )
    }

    // Hardware-keyboard keys go to Qt (#1366): with QtQuickView in our own Activity, Qt 6.8.3 forwards none. Keys
    // that the focused Qt view does not take reach onKeyDown/onKeyUp, so Qt's text field keeps its input connection.
    // A key that would go to a native view instead (the debug overlay, or whatever view Android focuses when the
    // window regains focus in keyboard mode; Android 17 then takes Escape for itself) goes to Qt here, before the
    // view hierarchy: the whole UI is Qt's. Ctrl+O is the Keymap's file.open (openRequested runs the picker), which
    // waits while a modal dialog is open (ShortcutLayer.blocked). Back and the other system keys stay with Android.
    // Debuggable builds log each key the Activity sees and where it goes (#1366: injected and real keys differ): the
    // key code, meta state and source, never the character it types (Reviewer D).
    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        val focus = currentFocus
        val aheadOfNativeView =
            qtStarted && focus != null && !inQtView(focus) && OvtQtKeys.forQt(event.keyCode, event)
        if (logKeys) {
            val key = KeyLog.describe(event.keyCode, event.getUnicodeChar(event.metaState), event.metaState)
            Log.d(
                TAG,
                "OVT: key action=${event.action} $key " +
                    "device=${event.deviceId} source=0x${Integer.toHexString(event.source)} " +
                    "focus=${focus?.javaClass?.simpleName} " +
                    "windowFocus=${hasWindowFocus()} qtStarted=$qtStarted aheadOfNativeView=$aheadOfNativeView",
            )
        }
        if (aheadOfNativeView) {
            when (event.action) {
                KeyEvent.ACTION_DOWN -> OvtQtKeys.keyDown(event.keyCode, event)
                KeyEvent.ACTION_UP -> OvtQtKeys.keyUp(event.keyCode, event)
            }
            return true
        }
        return super.dispatchKeyEvent(event)
    }

    /** Whether [view] is the Qt view or inside it. */
    private fun inQtView(view: View): Boolean {
        if (!::qtView.isInitialized) return false
        var v: View? = view
        while (v != null) {
            if (v === qtView) return true
            v = v.parent as? View
        }
        return false
    }

    private val logKeys: Boolean
        get() = applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE != 0

    override fun onKeyDown(
        keyCode: Int,
        event: KeyEvent,
    ): Boolean {
        if (qtStarted && OvtQtKeys.forQt(keyCode, event)) {
            OvtQtKeys.keyDown(keyCode, event)
            return true
        }
        return super.onKeyDown(keyCode, event)
    }

    override fun onKeyUp(
        keyCode: Int,
        event: KeyEvent,
    ): Boolean {
        if (qtStarted && OvtQtKeys.forQt(keyCode, event)) {
            OvtQtKeys.keyUp(keyCode, event)
            return true
        }
        return super.onKeyUp(keyCode, event)
    }

    // Finishing before Qt's display-metrics action ran crashes Qt 6.8 on null insets (WI-A.452): defer until then.
    override fun finish() {
        if (::qtView.isInitialized && !qtStarted) {
            Log.i(TAG, "OVT: finish deferred until Qt has started")
            if (!finishWhenQtStarted) {
                finishWhenQtStarted = true
                // Bounded: if Qt never starts (a native load failure), Back must still work.
                window.decorView.postDelayed({
                    if (finishWhenQtStarted) {
                        finishWhenQtStarted = false
                        Log.w(TAG, "OVT: Qt did not start within $FINISH_DEFER_MS ms, finishing anyway")
                        super.finish()
                    }
                }, FINISH_DEFER_MS)
            }
            return
        }
        super.finish()
    }

    /**
     * Issue #1650: hides this Activity's Qt window, on the Qt thread, when the Activity is being finished or recreated
     * (from onPause, or onStop for an Activity paused earlier and finished later) and at every destroy (also one that
     * the system makes while the Activity was only stopped, which onPause and onStop cannot tell from going to the
     * background). Qt only deleteLater's the window after onDestroy; a window still visible then can be exposed again
     * and wait for ever for a surface. The hide is posted once, without waiting: the Qt thread may be waiting for the UI
     * thread itself (a window's first surface still to be delivered), and a wait here would only hold that up. When the
     * wait for a first surface can never end, OvtQtSurface gives Qt a stand-in surface instead.
     */
    private fun hideQtWindowWhenGoingAway(phase: String) {
        val destroying = phase == DESTROYING
        if (qtWindowHidden || !::qtView.isInitialized || !(destroying || isFinishing || isChangingConfigurations)) return
        val window = OvtQtResume.windowReferenceOf(qtView)
        if (window == 0L) return
        qtWindowHidden = true
        ShellBridgeNative.hideWindow(window)
        Log.i(
            TAG,
            "OVT: $phase and going away, Qt window ${java.lang.Long.toHexString(window)} hide posted " +
                "finishing=$isFinishing",
        )
    }

    /**
     * Issue #1652, on the Qt thread: Qt could not create the scene graph of [windowRef], a window that has drawn
     * nothing. Qt 6.8.3 gives a window no EGL surface while it is suspended, and its render thread asks for its first
     * one on its own, so a stop that suspends Qt during the launch can come first: Home on this Activity, or the
     * previous MainActivity stopping while this one starts (a CLEAR_TASK relaunch; Qt is Suspended until the #1464
     * restore). Qt then never tries again for that window. When this Activity owns the window and a MainActivity has
     * stopped since it created its Qt view, it rebuilds itself with recreate() (at once when resumed, else at the next
     * onResume), at most once: the new window is made while Qt runs, and it may rebuild again only after a later stop.
     * Returns whether the error is taken care of; false leaves it fatal (a genuine graphics failure).
     *
     * Issue #1720: Qt 6.8.3 also gives a window no first surface when another thread holds Qt's deadlock protector,
     * as the UI thread does during an IME call that Qt forwards to its thread, so a window can lose its scene graph
     * with nothing stopped. That rebuild is allowed once per [UNSTOPPED_REBUILD_SPACING_MS] in the process: a genuine
     * graphics failure fails again on the rebuilt window within that time, and stays fatal.
     */
    private fun onSceneGraphLost(windowRef: Long): Boolean {
        if (!::qtView.isInitialized || OvtQtResume.windowReferenceOf(qtView) != windowRef) return false
        if (rebuildAsked) return false
        if (activityStops == stopsAtViewCreation && !mayRebuildWithoutStop()) return false
        rebuildAsked = true
        if (exposeReplayedForTest) forcedSceneGraphLosses += 1
        runOnUiThread {
            when {
                isFinishing || isDestroyed -> Unit // going away: nothing to rebuild
                lifecycle.currentState.isAtLeast(Lifecycle.State.RESUMED) -> rebuildForLostSceneGraph()
                else -> rebuildWhenResumed = true
            }
        }
        return true
    }

    // Any thread: QtView.addQtWindow sets the reference on the Qt thread before Qt first shows the window.
    private fun ownsQtWindow(windowRef: Long): Boolean =
        windowRef != 0L && ::qtView.isInitialized && OvtQtResume.windowReferenceOf(qtView) == windowRef

    /** Issue #1720, Qt thread: takes the process's one rebuild without a stop per [UNSTOPPED_REBUILD_SPACING_MS]. */
    private fun mayRebuildWithoutStop(): Boolean {
        val now = SystemClock.uptimeMillis()
        synchronized(liveInstances) {
            val last = lastUnstoppedRebuildAt
            if (last != 0L && now - last < UNSTOPPED_REBUILD_SPACING_MS) {
                Log.e(TAG, "OVT: scene graph lost again ${now - last} ms after a rebuild without a stop; fatal (#1720)")
                return false
            }
            lastUnstoppedRebuildAt = now
            unstoppedSceneGraphRebuilds += 1
        }
        Log.w(TAG, "OVT: scene graph lost before the first frame with no Activity stopped; rebuilding (#1720)")
        return true
    }

    private fun rebuildForLostSceneGraph() {
        sceneGraphRebuilds += 1
        Log.i(TAG, "OVT: the Qt window lost its scene graph before its first frame, recreating the Activity (#1652)")
        recreate()
    }

    // The handles outlive a recreation; they are closed only when the Activity really finishes (§11.5.7: jobs are
    // cancelled on onDestroy with isFinishing).
    override fun onDestroy() {
        Log.i(TAG, "OVT: lifecycle onDestroy finishing=$isFinishing config=${resources.configuration}")
        if (logKeys) {
            Log.i(
                TAG,
                "OVT: onDestroy isFinishing=$isFinishing changingConfigurations=${super.isChangingConfigurations()} " +
                    "taskRoot=$isTaskRoot",
            )
        }
        // Issue #1464: destroyed before Qt's start-up actions ran (recreated): Qt would still run its display-metrics
        // action on this Activity, whose decor view is gone by then (null insets, NPE). The next Activity has its own
        // delegate. Also when the system finishes the Activity without calling finish() (CLEAR_TASK), which the
        // deferral in finish() does not see.
        if (::qtView.isInitialized && !qtStarted && !raceFixOff) {
            Log.i(TAG, "OVT: destroyed before Qt started, finishing=$isFinishing")
            OvtQtResume.dropStartupActionsOf(this)
        }
        if (logKeys && qtStarted && ::qtView.isInitialized) releaseHeldQtWindowForTest()
        shell.close()
        filePicker.shutdown()
        exporter.shutdown()
        copyPrompt.cancel()
        recentFiles.removeListener(recentListener)
        // Only the bound Activity's finish closes the file: in a CLEAR_TASK relaunch the old Activity is destroyed after
        // the new one has bound (and maybe opened its own file), which must stay open (#1677).
        val wasBound = OvtSession.unbind(sessionListener)
        if (isFinishing && wasBound) OvtSession.close()
        hideQtWindowWhenGoingAway(DESTROYING)
        // Issue #614: keep Qt running when the Activity finishes (see isChangingConfigurations).
        keepQtAlive = isFinishing
        if (logKeys) Log.i(TAG, "OVT: diag onDestroy before super id=$diagId ${OvtQtResume.describe()}")
        try {
            super.onDestroy()
        } finally {
            keepQtAlive = false
        }
        if (logKeys) Log.i(TAG, "OVT: diag onDestroy after super id=$diagId ${OvtQtResume.describe()}")
        if (::qtView.isInitialized) releaseQt(qtView)
        synchronized(liveInstances) { liveInstances.remove(this) }
    }

    /**
     * Issue #1646: OvtQtResume.releaseDestroyed drops Qt's registrations of this Activity's delegate. Runs after
     * super.onDestroy(), where Qt's own lifecycle callback has seen the destroy. Qt's native Activity reference and its
     * backends move only at the next Activity, and the native view (with the root signal listeners, which capture this
     * Activity) is deleted once Qt runs again (its event loop is stopped while no Activity is started), so the last
     * destroyed Activity stays reachable until the next one starts. The listeners are not disconnected here:
     * QtQuickView.disconnectSignalListener edits Qt's listener table on the calling thread while the Qt thread may be
     * emitting through it (qandroidviewsignalmanager.cpp), and deleting the view releases them anyway.
     */
    private fun releaseQt(view: QtQuickView) {
        OvtQtResume.releaseDestroyed(this, view)
    }

    /**
     * Issue #614. Qt 6.8's QtEmbeddedDelegate quits Qt from Application.ActivityLifecycleCallbacks.onActivityDestroyed
     * unless isChangingConfigurations() is true. In embedded mode that quit waits on the UI thread for Qt's main() to
     * return, which nothing asks it to do, so a finishing Activity hangs (and if main() did return, Qt would call
     * exit()). Qt is kept for the life of the process instead: during a finishing onDestroy this reports a
     * configuration change, so Qt treats the finish as it treats a recreation, and the next MainActivity's QtQuickView
     * attaches to the running Qt. No ViewModel or retained Fragment state depends on this value here.
     */
    override fun isChangingConfigurations(): Boolean = keepQtAlive || super.isChangingConfigurations()

    internal companion object {
        const val TAG = "OVT"

        /** Debuggable builds: Qt's state changes are logged once per process (#1464). */
        private var statesTraced = false

        /** onCreate calls of MainActivity in this process (WI-0.054: a resize must not add one); UI thread only. */
        internal var createCount = 0
            private set

        /** Qt logging rule of the pointer lines (app/src/platform/pointer_log.cpp). */
        const val POINTER_LOG_RULE = "ovt.pointer.info=true"

        /** The MainActivity that is resumed now, if any (UI thread only; #1464). */
        private var resumedInstance: java.lang.ref.WeakReference<MainActivity>? = null

        /** The MainActivity instances between onCreate and onDestroy (#1652; any thread, synchronized on itself). */
        private val liveInstances: MutableSet<MainActivity> =
            java.util.Collections.newSetFromMap(java.util.WeakHashMap())

        /** Issue #1652: how many MainActivity onStop calls this process has had (UI thread writes, Qt thread reads). */
        @Volatile
        private var activityStops = 0

        /** Issue #1652 test seam: the Activity whose Qt window holds its exposes for the next onStop (UI thread). */
        private var heldExposeOwner: java.lang.ref.WeakReference<MainActivity>? = null

        /** True once an Activity of this process has handled its launch intent (#1652: opened once, not per rebuild). */
        private var launchIntentHandled = false

        /** Issue #1652: how many Activities of this process rebuilt themselves for a lost scene graph (tests). */
        @Volatile
        @VisibleForTesting
        var sceneGraphRebuilds = 0

        /** Issue #1720: when (uptime ms) the process last allowed a rebuild without a stop; 0 = never. */
        private var lastUnstoppedRebuildAt = 0L

        /** Issue #1720: the longest spacing of rebuilds without a stop; a second one within it stays fatal. */
        const val UNSTOPPED_REBUILD_SPACING_MS = 30_000L

        /** Issue #1720: how many of [sceneGraphRebuilds] came with no Activity stopped (tests). */
        @Volatile
        @VisibleForTesting
        var unstoppedSceneGraphRebuilds = 0

        /** Issue #1652: how many of [sceneGraphRebuilds] were asked by an Activity whose onStop ran the test seam. */
        @Volatile
        @VisibleForTesting
        var forcedSceneGraphLosses = 0

        /**
         * Issue #1652 test seam (debuggable builds; set by instrumented tests, UI thread): the next MainActivity to
         * create its Qt view holds that window's exposes until the next MainActivity onStop. Taken once.
         */
        @VisibleForTesting
        var holdNextQtExposesForTest = false

        /** #1713 test seam: the insets listener drops every dispatch, as in a window that never sends insets. */
        @Volatile
        @VisibleForTesting
        var dropInsetsForTest = false

        /** #1713: how long READY waits for the first insets before showing the picture without them. */
        const val INSETS_FALLBACK_MS = 500L

        /** ShellBridgeNative.windowHasLiveOwner (Qt thread, #1742): whether a live MainActivity's Qt view shows [windowRef]. */
        fun windowHasLiveOwner(windowRef: Long): Boolean {
            val owners = synchronized(liveInstances) { liveInstances.toList() }
            return owners.any { it.ownsQtWindow(windowRef) }
        }

        /** ShellBridgeNative.sceneGraphLost (Qt thread): asks the Activity that owns [windowRef] to rebuild. */
        fun sceneGraphLost(windowRef: Long): Boolean {
            val owners = synchronized(liveInstances) { liveInstances.toList() }
            return owners.any { it.onSceneGraphLost(windowRef) }
        }

        /**
         * Test seam of StartupRecreationTest (#1464): called on the UI thread right after the QtQuickView is created, so
         * a test can recreate the Activity before Qt's native plugin is ready. Null in production.
         */
        @Volatile
        var afterQtViewCreatedForTest: ((MainActivity) -> Unit)? = null

        /** The phase of [hideQtWindowWhenGoingAway] that onDestroy passes: hides at every destroy. */
        const val DESTROYING = "destroying"

        /** Longest wait of a deferred [finish] for Qt's start-up action. */
        const val FINISH_DEFER_MS = 2_000L

        /** Issue #1687 test seam: the longest onDestroy waits for Qt's addQtWindow after letting the Qt thread go. */
        const val SEAM_ADD_WINDOW_WAIT_MS = 2_000L

        // Issue #1652 test seam: the longest a held window's Activity puts its first draw off (Android itself stops the
        // replaced Activity after 10 s of waiting).
        const val DRAW_GATE_CAP_MS = 8_000L

        /** Height of the shell's status bar on touch (§11.5.4 hit height), kept clear by the debug overlay. */
        const val STATUS_BAR_DP = 56

        /** The Qt application library: Qt appends `_<abi>` (libovt_studio_x86_64.so, §13.2.1). */
        const val QT_APP_LIBRARY = "ovt_studio"

        /** QML root for QtQuickView, which needs an Item, not the desktop ApplicationWindow (app/qml/AndroidShell.qml). */
        const val SHELL_QML = "qrc:/qt/qml/OvtStudio/AndroidShell.qml"

        /** Root property of AndroidShell.qml holding the product name it displays. */
        const val SHELL_TITLE_PROPERTY = "productName"

        /** Root property of AndroidShell.qml taking Configuration.screenWidthDp (WI-A.451). */
        const val SHELL_WIDTH_PROPERTY = "configurationWidthDp"

        /** Root signal of AndroidShell.qml carrying the picture area and visibility of the HDR sibling (WI-A.400). */
        const val SHELL_PICTURE_SIGNAL = "pictureSurfaceChanged"

        /** Root properties of AndroidShell.qml taking the system-bar insets in dp (WI-A.451, see keepInsideSystemBars). */
        const val SHELL_INSET_LEFT_PROPERTY = "insetLeft"
        const val SHELL_INSET_TOP_PROPERTY = "insetTop"
        const val SHELL_INSET_RIGHT_PROPERTY = "insetRight"
        const val SHELL_INSET_BOTTOM_PROPERTY = "insetBottom"
        const val SHELL_INSETS_KNOWN_PROPERTY = "insetsKnown"

        /** Root signal of AndroidShell.qml carrying the GUI state as JSON after each change (WI-A.455). */
        const val SHELL_STATE_SIGNAL = "uiStateSaved"

        /** Root property of AndroidShell.qml taking the saved GUI state, or [NO_SAVED_STATE] (WI-A.455). */
        const val SHELL_RESTORE_PROPERTY = "restoredState"

        /** Root signals of AndroidShell.qml: the picker, a recent entry (its URI) and export (WI-A.452b). */
        const val SHELL_OPEN_SIGNAL = "openRequested"
        const val SHELL_RECENT_SIGNAL = "recentOpenRequested"
        const val SHELL_EXPORT_SIGNAL = "exportRequested"

        /** AndroidShell.qml property taking the picked export document as JSON {uri, name, seq} (WI-A.452c). */
        const val SHELL_EXPORT_TARGET_PROPERTY = "exportTarget"

        /** AndroidShell.qml's Back hooks (WI-A.453d): the root signal with `backConsumable`, the request counter. */
        const val SHELL_BACK_SIGNAL = "backConsumableReported"
        const val SHELL_BACK_PROPERTY = "backRequests"
        const val SHELL_DISPLAY_FOR_TEST = "displayRequestForTest"

        /** AndroidShell.qml's theme (#1864): the property, its change signal and the test hook that sets it. */
        const val SHELL_DARK_THEME_PROPERTY = "darkTheme"
        const val SHELL_DARK_THEME_SIGNAL = "darkThemeReported"
        const val SHELL_SYSTEM_NIGHT_PROPERTY = "systemNight"
        const val SHELL_DEBUG_HANDLE_LIFT_PROPERTY = "debugHandleLift"
        const val SHELL_DEBUG_HANDLE_LIFT_SIGNAL = "debugHandleLiftReported"

        /** AndroidShell.qml's layout override for instrumented runs, and the launch extra that sets it (WI-A.460). */
        const val SHELL_LAYOUT_FOR_TEST = "layoutForTest"
        const val EXTRA_LAYOUT_FOR_TEST = "org.openvideotools.studio.LAYOUT_FOR_TEST"

        /** AndroidShell.qml's system bar mode (§11.5.8 item 1, WI-A.460b) and its values. */
        const val SHELL_SYSTEM_BARS_PROPERTY = "systemBarsMode"
        const val SHELL_SYSTEM_BARS_SIGNAL = "systemBarsModeReported"
        const val SYSTEM_BARS_PANELS = "panels"
        const val SYSTEM_BARS_IMMERSIVE = "immersive"
        const val SHELL_THEME_FOR_TEST = "themeForTest"
        const val SHELL_TEST_PICTURE_FOR_TEST = "testPictureForTest"

        /** Root property of AndroidShell.qml: View ▸ HDR output, set by HdrSurfaceTest (WI-A.454 part b). */
        const val SHELL_HDR_OUTPUT_FOR_TEST = "hdrOutputRequestForTest"

        /** Root property of AndroidShell.qml: one more Picture frame per change (HdrSurfaceTest). */
        const val SHELL_REDRAW_FOR_TEST = "redrawForTest"
        const val SHELL_TEST_POPUP_FOR_TEST = "testPopupForTest"

        /** Root property of AndroidShell.qml: HdrView.toneMap as "<ToneMap>:<seq>" (SiblingSurfaceTest, #1968). */
        const val SHELL_TONE_MAP_FOR_TEST = "toneMapRequestForTest"

        /** Root property of AndroidShell.qml taking each opened document as JSON {uri, name, seq} (WI-A.452b). */
        const val SHELL_DOCUMENT_PROPERTY = "openedDocument"

        /** Root property of AndroidShell.qml taking the recent list as a JSON array (WI-A.452b). */
        const val SHELL_RECENT_PROPERTY = "recentDocuments"

        /** What [SHELL_RESTORE_PROPERTY] gets when there is nothing to restore. */
        const val NO_SAVED_STATE = "{}"

        /** Bundle key of the GUI state JSON (§11.5.7). */
        const val KEY_UI_STATE = "org.openvideotools.studio.UI_STATE"

        /**
         * §11.5.7: the saved state is at most 100 KB (AndroidState::kMaxBytes, UTF-8). A char is at least one UTF-8
         * byte, so a longer string is over the limit whatever it holds; this only guards the Bundle (a Binder
         * transaction is about 1 MB for the whole process).
         */
        const val MAX_UI_STATE_CHARS = 100 * 1024
    }
}
