// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The root item that MainActivity's QtQuickView loads on Android (chapter 13 §13.4.3; WI-0.050, WI-A.450).
// QtQuickView shows an Item inside the Activity and cannot take a Window, so the desktop Main.qml (an
// ApplicationWindow) is not loaded here. SPEC-ASSUMPTION(#356): WI-A.450 brings the desktop shell into the Activity
// by hosting the same pieces Main.qml hosts (OvtMenuBar, MainToolBar, AppShell, StatusBar) in a Page, an Item that
// carries the window palette and font as ApplicationWindow does on the desktop. The Welcome page (WI-1.464) is
// therefore what a fresh launch shows (WI-A.450 acceptance test 1). The breakpoint layouts of §11.5.2 are WI-A.451.
// Qt 6.8 does not expose the Qt Quick accessibility tree through QtQuickView (issue #547), so MainActivity reads
// `productName` once the root is ready and puts it on the Qt view's own accessibility node, which UI Automator finds
// (WI-0.050 acceptance test 2).
//
// WI-0.052 painted only a header band so that the HDR test pattern of HdrSurfaceView (below QtQuickView, chapter 13
// §13.4.4 item 1) showed through; the full shell is opaque and covers that surface. WI-A.400 reports the picture
// area (pictureSurfaceChanged below) and the surface follows it; WI-A.454 cuts the NATIVE-mode hole.

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window
import OvtStudio

Page {
    id: root

    // The shell, for tests.
    readonly property alias shellItem: shell
    readonly property alias playerItem: player

    // §11.5.8 (WI-A.460): below 1200 dp the player layout (the picture fills the window, the rest over it) unless the
    // settings choose the panel layout (§11.2.5 `android.layout`). Read with a fallback: the key is valid before the
    // schema names it, since settings groups are open objects.
    readonly property string layoutSetting: String((Settings.revision, Settings.value("android", "layout", "player")))
    // Instrumented device runs (debuggable builds, MainActivity): "panels" for the tests written for the panel layout,
    // "player" for PlayerLayoutTest; empty follows the setting.
    property string layoutForTest: ""
    readonly property bool playerActive: shell.compactEnabled && shell.layoutClass !== "three"
                                         && (layoutForTest.length > 0 ? layoutForTest : layoutSetting) !== "panels"
    onPlayerActiveChanged: Qt.callLater(root.updatePictureSurface)
    // Whether the player's controls show, for the device tests (HardwareKeysTest, StateRestoreTest).
    readonly property bool playerControlsVisible: player.controlsVisible
    // WindowInsetsTest: the player's Open button, "x,y,width,height" in dp in the root, against the insets.
    readonly property string playerOpenRectForTest: {
        const b = player.openButton
        if (!playerActive || b === null || !b.visible)
            return ""
        void (width + height + insetTop + insetLeft + insetRight + b.x + b.y + b.width + player.controlsVisible)
        const p = b.mapToItem(root, 0, 0)
        return [p.x, p.y, b.width, b.height].map(v => v.toFixed(1)).join(",")
    }
    // §11.5.8 item 1 (WI-A.460b): MainActivity hides the system bars while the player's controls are hidden
    // ("immersive"), shows them with the controls ("player") and in the panel layout ("panels").
    readonly property string systemBarsMode: !playerActive ? "panels" : player.controlsVisible ? "player" : "immersive"
    signal systemBarsModeReported(string mode)
    onSystemBarsModeChanged: systemBarsModeReported(systemBarsMode)
    // The product name of the application, read by MainActivity through QtQuickView.getProperty() (issue #547).
    readonly property string productName: Qt.application.displayName
    // The Activity's Configuration.screenWidthDp, set by MainActivity.onConfigurationChanged through
    // QtQuickView.setProperty() (WI-A.451, §11.5.2): the window width the breakpoint layouts follow after start-up.
    // 0 until the first change; Platform reads the start-up width itself.
    property int configurationWidthDp: 0
    onConfigurationWidthDpChanged: {
        if (configurationWidthDp > 0) {
            console.log("OVT: configuration widthDp=" + configurationWidthDp)
            Platform.refresh(configurationWidthDp)
        }
    }

    // §11.5.4: Qt's high-DPI scaling is on, so one QML unit is one dp and the device pixel ratio is the Android
    // density (Platform turns it on, platform_android.cpp). Logged for test_android_breakpoints.py, which checks it
    // against `wm density`, together with the root width in dp (the window less the system bars).
    readonly property real devicePixelRatio: Screen.devicePixelRatio
    onDevicePixelRatioChanged: logScale()
    onWidthChanged: {
        logScale()
        Qt.callLater(root.updatePictureSurface) // WI-A.400
    }
    property string lastScaleLog: ""
    // #1272: the widest window the root has been laid out in, for RelaunchScaleTest (a late fit must not hide a layout
    // at the view's pixel size). The window's width, not the root's: the root starts at its implicit width (1247 here)
    // before the view sizes it, which is no window size and wider than a phone's view.
    property real widestLayout: 0
    readonly property real windowWidth: Window.width
    onWindowWidthChanged: {
        if (windowWidth > widestLayout)
            widestLayout = windowWidth
    }
    function logScale() {
        const line = "OVT: scale devicePixelRatio=" + devicePixelRatio.toFixed(3) + " rootWidth=" + Math.round(width)
        if (line !== lastScaleLog) {
            lastScaleLog = line
            console.log(line)
        }
    }

    // Files (WI-A.452b; §11.5.6). The Storage Access Framework flows stay in Kotlin (FilePicker, RecentFiles,
    // ExportDocument, GUI-AND-0001); this root is their bridge to the shell:
    //  - MainActivity sets `openedDocument` ({"uri", "name", "seq"} as JSON) for every document it opened (picker,
    //    VIEW/SEND intent, drag-and-drop, recent entry, local copy), and the Project opens it by URI. The core reads
    //    the URI through ContentFds (stream_session.cpp), so restored state and projects reopen it the same way.
    //  - MainActivity sets `recentDocuments` (the RecentFiles.kt list as a JSON array of {uri, name, codec,
    //    lastOpened}) whenever the list changes; the Welcome page shows it (Actions.platformRecents).
    //  - openRequested (File ▸ Open…, Welcome page, Ctrl+O), recentOpenRequested(uri) (a recent row) and
    //    exportRequested (File ▸ Export ▸ Container as JSON…) run the Kotlin flows.
    // MainActivity writes these and every other root property through ShellBridge.kt, which applies them on the Qt
    // thread (#1255): QtQuickView.setProperty would run these handlers on the Android UI thread.
    // `documentOnGuiThread` records where the last document handler ran, for SafFlowsTest.
    signal openRequested()
    signal recentOpenRequested(string uri)
    signal exportRequested(string suggestedName)
    property string openedDocument: ""
    property string recentDocuments: ""
    // WI-A.452c (#1322): the document ACTION_CREATE_DOCUMENT picked for File ▸ Export ▸ Container as JSON…, as JSON
    // {"uri", "name", "seq"}. The app's export job writes the desktop's ContainerTree JSON to it through a write
    // descriptor (ContentFds.openWriteFd); the result shows in the status bar note.
    property string exportTarget: ""
    // For SafFlowsTest: whether Container as JSON… is enabled (the opened file's session is ready), and the last
    // export's result as JSON {"ok", "message", "seq"}, set when the export has finished (the document is complete).
    readonly property bool containerJsonReady: shell.actions.isEnabled("file.export.containerJson")
    property string exportResult: ""
    property int exportResultSeq: 0
    onExportTargetChanged: {
        if (exportTarget === "")
            return
        const target = JSON.parse(exportTarget)
        const started = ExportActions.run("file.export.containerJson", target.uri, "", true)
        shell.actions.showNote(started ? qsTr("Exporting %1…").arg(target.name) : qsTr("Export of %1 failed").arg(target.name))
    }
    Connections {
        target: ExportActions
        function onFinished(id, path, ok, message) {
            if (id === "file.export.containerJson") {
                root.exportResultSeq += 1
                root.exportResult = JSON.stringify({"ok": ok, "message": message, "seq": root.exportResultSeq})
            }
            if (id === "file.export.containerJson")
                shell.actions.showNote(ok ? qsTr("Exported container JSON") : qsTr("Container export failed: %1").arg(message))
        }
    }
    property bool documentOnGuiThread: false
    // Whether a modal dialog (Keyboard map, Go to, Preferences) is open, for HardwareKeysTest (#1366).
    readonly property bool dialogOpen: shell.dialogOpen
    // The Overlays menu's mode, for DecodePictureTest (#1776): writing overlayModeRequest (1 to 12) runs that mode's
    // menu action, and overlayMode is the mode now. Its colour-bar scan needs Plain picture, with no block grid.
    property int overlayModeRequest: 0
    readonly property int overlayMode: OverlayModes.mode
    onOverlayModeRequestChanged: {
        if (overlayModeRequest >= 1 && overlayModeRequest <= 12)
            shell.actions.trigger("overlays.mode.f" + overlayModeRequest)
    }
    // Whether this window is Qt's focus window, which takes hardware keys, for HardwareKeysTest (#1782).
    readonly property bool windowActive: Window.active
    // SiblingSurfaceTest, HdrSurfaceTest (WI-A.454; debuggable builds write it, MainActivity.forceHdrDisplayForTest):
    // "<hdr|sdr|>:<sequence>", the app's DisplayCaps as an HDR PQ display, so that View > HDR output (Ctrl+H) is
    // enabled on the SDR emulator, whose display WI-4.458's probe rightly reports as SDR (§11.10 WI-A.454 notes), or
    // as an SDR one (on an HDR panel too); empty probes again, at once, so that a later request is not overwritten.
    property string displayRequestForTest: ""
    readonly property bool hdrCapable: DisplayCaps.hdrCapable
    // SiblingSurfaceTest: the main Picture panel's host (the one File > Export uses) shows a synthetic PQ picture,
    // "<bits>:<luma code>", for a picture no file gives, or the WI-0.052 test pattern, "pattern:pq" or "pattern:hlg"
    // (HdrSurfaceTest, D's P6); and what the test reports when it fails.
    // WI-1.577b (#2053): the Android smoke test's read-outs are not in this file. They are one QML file that only the
    // DEBUG source set's assets hold (android/app/src/debug/assets/ovt/TestHooks.qml, absent from release packages,
    // which the build checks). `debugHooks` turns the loading on; MainActivity.enableSmokeHooksForTest() is its only
    // writer and acts in debuggable builds only. The loaded item is handed the dock workspace; `debugHookRequest` goes
    // to it and its `values` text comes back as `debugHookValues`.
    property bool debugHooks: false
    property string debugHookRequest: ""
    readonly property string debugHookValues: debugHooksLoader.item !== null ? debugHooksLoader.item.values : ""
    Loader {
        id: debugHooksLoader

        active: root.debugHooks
        source: "assets:/ovt/TestHooks.qml"
        onLoaded: {
            item.workspace = shell.dockWorkspace
            item.request = Qt.binding(() => root.debugHookRequest)
        }
    }
    // "<bits>:<code>:<sequence>" or "pattern:<pq|hlg>:<sequence>", written only by MainActivity's debuggable-build
    // hooks: the sequence makes every write apply, the same picture again too (#2071).
    property string testPictureForTest: ""
    onTestPictureForTestChanged: {
        const parts = testPictureForTest.split(":")
        if (parts.length === 3 && ExportActions.pictureHost !== null) {
            if (parts[0] === "pattern")
                ExportActions.pictureHost.showPatternPictureForTest(parts[1] === "hlg")
            else
                ExportActions.pictureHost.showTestPictureForTest(parseInt(parts[0]), parseInt(parts[1]))
        }
        console.info("OVT: test picture " + testPictureForTest + " host=" + (ExportActions.pictureHost !== null)
                     + " " + pictureStateForTest)
    }
    readonly property bool hdrOutputForTest: HdrView.hdrOutput
    // HdrSurfaceTest (WI-A.454 part b): View ▸ HDR output set without a key (the CI emulator's key injection is not
    // shown to work, HardwareKeysTest), as Ctrl+H sets it. Debuggable builds write it (MainActivity.setHdrOutputForTest).
    // "<true|false>:<sequence>", so that each write applies, whatever HdrView.hdrOutput became since.
    property string hdrOutputRequestForTest: ""
    onHdrOutputRequestForTestChanged: HdrView.hdrOutput = hdrOutputRequestForTest.startsWith("true:")
    // HdrSurfaceTest: one more frame of the main Picture panel's still picture each time it changes.
    // WindowResizeTest (WI-A.460 AT4): the main Picture panel's zoom set without a gesture, "<zoom>:<sequence>" (0 =
    // fit), so that each write applies.
    property string zoomRequestForTest: ""
    onZoomRequestForTestChanged: {
        if (ExportActions.pictureHost !== null && zoomRequestForTest.indexOf(":") > 0)
            ExportActions.pictureHost.zoom = parseFloat(zoomRequestForTest.split(":")[0])
    }
    // #1986 (SiblingSurfaceTest): "<open|close>:<sequence>" opens or closes a small popup in the top-left corner, for
    // the way-back check on a screen where the Keyboard map covers the whole picture. Debuggable builds write it.
    property string testPopupForTest: ""
    onTestPopupForTestChanged: testPopupForTest.startsWith("open:") ? testPopup.open() : testPopup.close()
    readonly property bool testPopupOpenForTest: testPopup.opened
    Popup {
        id: testPopup
        palette: OvtStyle.popupPalette
        x: 0
        y: 0
        width: 8
        height: 8
        padding: 0
        modal: false
        dim: false
        closePolicy: Popup.NoAutoClose
    }
    // WI-A.464 (SiblingSurfaceTest): the player's chrome without touch input, "<state>:<sequence>". The states:
    // "hidden" (no sheet, controls hidden), "controls", "info", "layers", "more" (that sheet open over the controls),
    // "infofull" (the Info sheet at its full height),
    // "cards" (every card on and pinned, no sheet, controls hidden) and "restore" (the cards and pins settings as they
    // were before the first "cards", then "hidden"). Debug builds only: in a release build the handler returns before it
    // reads the value (Platform.isDebugBuild is the APK's debuggable flag), so nothing a release build does changes it.
    property string playerRequestForTest: ""
    property var playerCardsBeforeTest: null
    onPlayerRequestForTestChanged: {
        if (!Platform.isDebugBuild || playerRequestForTest.indexOf(":") < 0)
            return
        const what = playerRequestForTest.split(":")[0]
        const cards = player.cards
        if (what === "cards") {
            if (playerCardsBeforeTest === null)
                playerCardsBeforeTest = { "cards": cards.enabled.slice(), "pins": cards.pinned.slice() }
            for (const name of cards.names)
                cards.setPinned(name, true)
        } else if (what === "restore" && playerCardsBeforeTest !== null) {
            Settings.setValue("android", "player_cards", playerCardsBeforeTest.cards)
            Settings.setValue("android", "player_pins", playerCardsBeforeTest.pins)
            playerCardsBeforeTest = null
        }
        if (what === "info" || what === "infofull" || what === "layers" || what === "more") {
            const name = what === "infofull" ? "info" : what
            player.showControls()
            if (player.openSheet !== name)
                player.openSheetNamed(name)
            // "infofull": the Info sheet dragged to its full height (a bottom sheet's 274 dp peek may leave the picture).
            if (player.sheetItem !== null && player.sheetItem.expanded !== undefined)
                player.sheetItem.expanded = what === "infofull"
        } else {
            player.closeSheet()
            if (what === "controls")
                player.showControls()
            else
                player.hideControls()
        }
        console.info("OVT: player for test " + playerRequestForTest + " sheet=" + player.openSheet + " controls="
                     + player.controlsVisible + " cards=" + cards.enabled + " pins=" + cards.pinned + " "
                     + pictureStateForTest)
    }
    // WI-A.464: the open sheet's rectangle in the Picture panel's item (the sibling's area), then that item's size,
    // "x,y,width,height,panelWidth,panelHeight" in dp ("" with no sheet): the test scales it by the sibling's size in px.
    readonly property string playerSheetRectForTest: {
        const s = player.sheetItem
        const pic = player.picture
        if (!playerActive || s === null || pic === null || !s.visible || player.openSheet.length === 0)
            return ""
        // The sheet item sits at (0, 0) in its Loader, which PlayerShell places: the Loader's geometry is what moves
        // when a sheet opens, changes or is expanded (the Mini's first run read a stale y from the sheet before).
        const l = s.parent
        void (width + height + l.x + l.y + l.width + l.height + s.width + s.height + pic.x + pic.y + pic.width + pic.height
              + player.openSheet)
        const p = s.mapToItem(pic, 0, 0)
        return [p.x, p.y, s.width, s.height, pic.width, pic.height].map(v => v.toFixed(1)).join(",")
    }
    // WI-A.464: what the open sheet draws besides its fill, for AT2's sample points (only the fill may lie between a
    // sample and the picture). Writing "<sequence>" to sheetMeasureForTest sets sheetOccupiedForTest to
    // "<sequence>|x,y,w,h;…" in dp in the Picture panel's item: each visible text's painted lines, each control (Button,
    // Switch, …) and each opaque Rectangle that is not the sheet's own fill. Debug builds only, like playerRequestForTest.
    property string sheetMeasureForTest: ""
    property string sheetOccupiedForTest: ""
    onSheetMeasureForTestChanged: {
        if (!Platform.isDebugBuild)
            return
        const s = player.sheetItem
        const pic = player.picture
        const out = []
        function rect(item, x, y, w, h) {
            const p = item.mapToItem(pic, x, y)
            out.push([p.x, p.y, w, h].map(v => v.toFixed(1)).join(","))
        }
        function walk(item) {
            for (const c of item.children) {
                if (!c.visible || c.opacity === 0 || c.width <= 0 || c.height <= 0)
                    continue
                if (c.font !== undefined && c.contentWidth !== undefined && c.text !== undefined) {  // Text, Label
                    if (String(c.text).length > 0) {
                        const lp = c.leftPadding || 0, rp = c.rightPadding || 0, tp = c.topPadding || 0
                        const bp = c.bottomPadding || 0
                        const cw = Math.min(c.contentWidth, c.width - lp - rp)
                        const ch = Math.min(c.contentHeight, c.height - tp - bp)
                        const fx = c.horizontalAlignment === Text.AlignHCenter ? (c.width - lp - rp - cw) / 2
                                 : c.horizontalAlignment === Text.AlignRight ? c.width - lp - rp - cw : 0
                        const fy = c.verticalAlignment === Text.AlignVCenter ? (c.height - tp - bp - ch) / 2
                                 : c.verticalAlignment === Text.AlignBottom ? c.height - tp - bp - ch : 0
                        rect(c, lp + fx, tp + fy, cw, ch)
                    }
                    continue
                }
                if (c.background !== undefined) {  // a Control draws its whole box
                    rect(c, 0, 0, c.width, c.height)
                    continue
                }
                if (c.radius !== undefined && c.border !== undefined && c.color !== undefined && c.color.a > 0) {
                    const p = c.mapToItem(s, 0, 0)
                    const fill = Math.abs(p.x) < 1 && Math.abs(p.y) < 1 && Math.abs(c.width - s.width) < 1
                                 && Math.abs(c.height - s.height) < 1
                    if (!fill)
                        rect(c, 0, 0, c.width, c.height)
                }
                walk(c)
            }
        }
        if (playerActive && s !== null && pic !== null)
            walk(s)
        sheetOccupiedForTest = sheetMeasureForTest + "|" + out.join(";")
    }
    // And whether the controls and each card show (the test waits for them before its screenshot).
    readonly property string playerChromeForTest: "sheet=" + player.openSheet + " controls=" + player.controlsVisible
                                                  + " cards=" + player.cards.names.filter(n => player.cards.shows(n))
    property int redrawForTest: 0
    // SiblingSurfaceTest AT1 (#1968): HdrView's tone mapping as "<ToneMap>:<seq>", peak detection off for the check.
    property string toneMapRequestForTest: ""
    onToneMapRequestForTestChanged: {
        if (toneMapRequestForTest.indexOf(":") > 0)
            HdrView.toneMap = parseInt(toneMapRequestForTest.split(":")[0])
    }
    // HdrView's tone mapping as it is now, also before a file is open (no PictureHost yet: pictureStateForTest is
    // "no host" then).
    readonly property int toneMapForTest: HdrView.toneMap
    onRedrawForTestChanged: if (ExportActions.pictureHost !== null) ExportActions.pictureHost.update()
    readonly property string pictureStateForTest: ExportActions.pictureHost === null ? "no host"
        : "hasPicture=" + ExportActions.pictureHost.hasPicture + " nativeActive=" + ExportActions.pictureHost.nativeActive
          + " first=" + ExportActions.pictureHost.nativeFirstFrame + " leaves=" + ExportActions.pictureHost.nativeLeaves
          + " hole_off_while_native=" + ExportActions.pictureHost.holeOffWhileNative
          + " picture=" + ExportActions.pictureHost.pictureGenerationForTest
          + " nativePicture=" + ExportActions.pictureHost.nativePictureGenerationForTest
          + " encoding=" + ExportActions.pictureHost.outputEncoding + " rendered="
          + ExportActions.pictureHost.framesRendered + " presented=" + ExportActions.pictureHost.nativeFramesPresented
          + " activeAt=" + ExportActions.pictureHost.nativeActiveAtNs
          + " toneMap=" + HdrView.toneMap + " badge=" + ExportActions.pictureHost.renderError + " error="
          + ExportActions.pictureHost.lastError
    // SiblingSurfaceTest AT2 (WI-A.454): the selected frame and the main Picture panel's zoom (0 = fit), which a
    // rotation must keep.
    readonly property string viewStateForTest: "frame=" + Selection.frameDecodeIndex + " zoom="
        + (ExportActions.pictureHost === null ? "none" : ExportActions.pictureHost.zoom)
    readonly property string diagnosticsForTest: DiagnosticsModel.errorCount + DiagnosticsModel.warningCount >= 0
        ? DiagnosticsModel.filtered.allText() : ""
    onDisplayRequestForTestChanged: {
        const mode = displayRequestForTest.split(":")[0]
        if (mode === "hdr" || mode === "sdr") {
            const hdr = mode === "hdr"
            DisplayCaps.setCaps({ "hdr_capable": hdr, "supports_pq": hdr, "supports_hlg": hdr, "max_nits": hdr ? 1000 : 0,
                                  "source": "SiblingSurfaceTest" })
        } else {
            DisplayCaps.probeNow()
        }
    }
    onOpenedDocumentChanged: {
        if (openedDocument.length === 0)
            return
        documentOnGuiThread = Platform.isGuiThread()
        const doc = JSON.parse(openedDocument)
        console.log("OVT: shell opens " + doc.name)
        Project.openDocument(doc.uri, doc.name)
    }
    onRecentDocumentsChanged: shell.actions.platformRecents = root.recentEntries(recentDocuments)

    // #1864: the system bars are drawn over this root's own inset area (OvtStyle.window), so their icons follow the
    // app's theme: MainActivity reads `darkTheme` at READY and follows `darkThemeReported`. `themeForTest` ("light",
    // "dark" or "system"; WindowInsetsTest.systemBarIconsFollowTheAppTheme) runs View ▸ Theme like the menu does.
    // #1872: Android's night mode (MainActivity writes it at READY and on every change), for the "System" theme.
    property var systemNight: undefined
    Binding {
        target: OvtStyle
        property: "systemNight"
        value: root.systemNight
    }
    readonly property bool darkTheme: OvtStyle.dark
    signal darkThemeReported(bool dark)
    onDarkThemeChanged: darkThemeReported(darkTheme)
    property string themeForTest: ""
    onThemeForTestChanged: {
        if (themeForTest === "light" || themeForTest === "dark" || themeForTest === "system")
            shell.actions.trigger("view.theme." + themeForTest)
    }
    // #1567: the debug handle of a debuggable build (DebugInfoOverlay) sits this many dp above the bottom inset, clear
    // of the status bar and, in the single-pane layout, of the bottom navigation (the folded Fold's More tab).
    // In the player it clears the bottom bar (the timeline strip, part b) by 8 dp. MainActivity reads it at READY and
    // follows `debugHandleLiftReported`.
    readonly property real debugHandleLift: playerActive ? player.bottomBarHeight + 8
        : (footer ? footer.height - insetBottom : 0) + shell.bottomNavHeight
    signal debugHandleLiftReported(real lift)
    onDebugHandleLiftChanged: debugHandleLiftReported(debugHandleLift)

    // §11.5.1 Back (WI-A.453d, #1252). `backConsumable` is true while a Popup, Menu or Dialog is open (a visible
    // child of Overlay.overlay, the count the §11.5.5 popup rule watches) or the panels drawer is; MainActivity's
    // OnBackPressedCallback follows it (`backConsumableReported`) and, while it is enabled, sends each Back here by
    // counting up `backRequests`. With nothing open the callback is off and the system backgrounds the task.
    // The player's sheets count too (§11.5.8 item 5).
    readonly property bool backConsumable: openOverlayItems() > 0 || shell.dockWorkspace.drawerOpen
                                           || player.openSheet.length > 0
    signal backConsumableReported(bool consumable)
    onBackConsumableChanged: backConsumableReported(backConsumable)
    property int backRequests: 0
    onBackRequestsChanged: handleBack()

    // A popup that closes on a press outside closes on the release instead: the Back gesture's first touch reaches
    // Qt and is then cancelled (Platform.closeOnReleaseOutside).
    Connections {
        target: root.Overlay.overlay
        function onChildrenChanged() { Qt.callLater(() => Platform.closeOnReleaseOutside(root.Overlay.overlay)) }
    }

    function openOverlayItems() {
        const overlay = root.Overlay.overlay
        if (!overlay)
            return 0
        let open = 0
        for (const item of Array.from(overlay.children))
            if (item.visible)
                ++open
        return open
    }

    // Closes the topmost popup, menu or dialog, or else the player's sheet, or else the drawer; false when nothing was
    // open.
    function handleBack() {
        if (Platform.closeTopmostPopup(root.Overlay.overlay)) {
            console.log("OVT: Back closes the topmost popup")
            return true
        }
        if (player.closeSheet()) {
            console.log("OVT: Back closes the player sheet")
            return true
        }
        if (shell.dockWorkspace.drawerOpen) {
            console.log("OVT: Back closes the drawer")
            shell.dockWorkspace.drawerOpen = false
            return true
        }
        return false
    }

    // WI-A.400 (§11.5.5 items 1, 3; #849): the HDR sibling's "x,y,width,height,visible" in window pixels, checked on
    // every rendered frame (afterAnimating) and emitted on change. Visible: the Picture panel is on screen, its area
    // is not empty and no popup, menu or dialog is open (#702: window focus does not count). WI-A.454: on Android any
    // open popup hides the sibling (§11.5.5 item 3), not only one over the picture (WI-A.400 had the desktop overlap
    // rule); §11.5.5 item 3: a ToolTip counts only when it overlaps the picture (Platform.popupHidesPicture).
    signal pictureSurfaceChanged(string geometry)
    property string pictureGeometry: ""

    function picturePanel() {
        const panel = shell.dockWorkspace ? shell.dockWorkspace.panelItems["picture"] : undefined
        return panel && panel.pictureArea ? panel : null
    }

    function updatePictureSurface() {
        const panel = picturePanel()
        const area = panel ? panel.pictureArea : null
        let geometry = "0,0,0,0,0"
        if (area && area.Window.window) {
            const dpr = Screen.devicePixelRatio > 0 ? Screen.devicePixelRatio : 1
            const p = area.mapToItem(null, 0, 0)
            const x = Math.round(p.x * dpr)
            const y = Math.round(p.y * dpr)
            const w = Math.max(0, Math.round((p.x + area.width) * dpr) - x) // a panel with no room: empty
            const h = Math.max(0, Math.round((p.y + area.height) * dpr) - y)
            const picture = Qt.rect(p.x, p.y, area.width, area.height)
            const shown = insetsKnown && panel.visible && w > 0 && h > 0
                          && !Platform.popupHidesPicture(root.Overlay.overlay, picture)
            geometry = [x, y, w, h, shown ? 1 : 0].join(",")
        }
        const active = Qt.application.state === Qt.ApplicationActive
        if (geometry.endsWith(",0") && pictureGeometry.endsWith(",1") && active) {
            // #1986, the way back: only the hide waits (see below); the rect still follows at once (Reviewer D).
            if (pendingHide === "") {
                hideSwapsAtStart = Platform.framesSwapped
                hideFallback.restart()
            }
            pendingHide = geometry
            reportPictureGeometry(geometry.slice(0, geometry.lastIndexOf(",")) + ",1")
            if (root.Window.window)
                root.Window.window.update() // a still window brings no other frame
            return
        }
        if (pendingHide !== "" && geometry.endsWith(",1")) {
            // A show during a pending hide: the sibling never went away, and NATIVE starts again through the first-
            // frame gate (the renderer left NATIVE when the popup opened; its next start resets native_shown).
            ++cancelledHidesForTest
            console.info("OVT: sibling hide cancelled, shown again after " + (Platform.framesSwapped - hideSwapsAtStart)
                         + " swap(s)")
        }
        pendingHide = ""
        hideFallback.stop()
        reportPictureGeometry(geometry)
    }

    // #1986, the way back (the mirror of the start's first-frame wait): a popup turns the hole off in Qt's next frame,
    // but Qt draws into its TextureView on the render thread, frames later on a slow GPU, while the sibling's GONE goes
    // out with the Android UI thread's next frame. Hidden first, the sibling left the hole over nothing: black on the
    // display for 2-3 frames (the Mini's host grabs). So a hide is reported only once kHideAfterSwaps frames have been
    // swapped since it was decided (Platform.framesSwapped, frameSwapped counted on the GUI thread): the frame whose
    // sync turned the hole off (N; the swap of N-1 may still come first), then 4 more (Reviewer D: one more than triple
    // buffering holds), so 1 + 1 + 4. Only the visibility waits. A window that swaps no frames hides after
    // hideFallback's interval (logged). Pausing (Qt no longer Active) hides at once (§11.5.5 item 6).
    readonly property int kHideAfterSwaps: 6
    property string pendingHide: ""
    property int hideSwapsAtStart: 0
    // Device-test counters (SiblingSurfaceTest): hides cancelled by a show, and hides the fallback reported.
    property int cancelledHidesForTest: 0
    property int fallbackHidesForTest: 0
    Connections {
        target: Platform
        function onFramesSwappedChanged() {
            if (root.pendingHide === "")
                return
            if (Platform.framesSwapped - root.hideSwapsAtStart >= root.kHideAfterSwaps)
                root.flushPendingHide()
            else if (root.Window.window)
                root.Window.window.update()
        }
    }
    Connections {
        target: Qt.application
        function onStateChanged() {
            if (Qt.application.state !== Qt.ApplicationActive)
                root.flushPendingHide() // onPause: at once (§11.5.5 item 6)
        }
    }
    Component.onDestruction: flushPendingHide()
    Timer {
        id: hideFallback
        interval: 3000 // six frames on the Mini's emulator take up to about 1.8 s
        onTriggered: {
            if (root.pendingHide === "")
                return
            ++root.fallbackHidesForTest
            console.warn("OVT: sibling hidden by the fallback after " + interval + " ms, "
                         + (Platform.framesSwapped - root.hideSwapsAtStart) + " swap(s) (#1986)")
            root.flushPendingHide()
        }
    }
    function flushPendingHide() {
        if (pendingHide === "")
            return
        const geometry = pendingHide
        pendingHide = ""
        hideFallback.stop()
        reportPictureGeometry(geometry)
    }
    function reportPictureGeometry(geometry) {
        if (geometry !== pictureGeometry) {
            pictureGeometry = geometry
            root.pictureSurfaceChanged(geometry)
        }
    }

    // #1986 (SiblingSurfaceTest, Reviewer D): how far the open popups reach over the main Picture area, "top,bottom" as
    // fractions of its height (clamped to 0..1), "" when none is open: the way-back check samples a row outside them.
    // Full-window items (a modal dimmer) don't count. Kept up to date only while a dialog is open.
    property string popupRowsForTest: ""
    function popupRows() {
        const panel = picturePanel()
        const overlay = root.Overlay.overlay
        if (!panel || !overlay || panel.pictureArea.height <= 0)
            return ""
        const area = panel.pictureArea
        let top = 2
        let bottom = -1
        for (let i = 0; i < overlay.children.length; ++i) {
            const c = overlay.children[i]
            if (!c.visible || (c.width >= overlay.width && c.height >= overlay.height))
                continue
            const p = c.mapToItem(area, 0, 0)
            top = Math.min(top, p.y / area.height)
            bottom = Math.max(bottom, (p.y + c.height) / area.height)
        }
        return bottom < top ? "" : [Math.max(0, top), Math.min(1, bottom)].map(v => v.toFixed(3)).join(",")
    }

    Connections {
        target: root.Window.window
        function onAfterAnimating() {
            Platform.countFrameSwaps(root.Window.window) // once per window
            root.updatePictureSurface()
            if (root.dialogOpen || root.popupRowsForTest !== "")
                root.popupRowsForTest = root.dialogOpen ? root.popupRows() : ""
        }
    }
    onHeightChanged: Qt.callLater(root.updatePictureSurface)
    onInsetsKnownChanged: Qt.callLater(root.updatePictureSurface) // zero insets schedule no frame (#1713)

    // The Welcome page's rows from the Kotlin list (the shape of RecentFiles.entries).
    function recentEntries(json) {
        if (json.length === 0)
            return []
        return JSON.parse(json).map(e => ({"path": e.uri, "name": e.name, "codec": e.codec || "",
                                           "lastOpened": new Date(e.lastOpened), "pinned": false}))
    }

    // §11.5.7 (WI-A.455): the GUI state MainActivity keeps in its saved instance state. Each QtQuickView builds its
    // own QML engine, so a recreated Activity ("Don't keep activities", process death) starts with fresh models;
    // OvtSession keeps only the core handles. The state travels as JSON (AndroidState, ≤ 100 KB):
    //  - uiStateSaved(json) is emitted after every change; MainActivity keeps the latest one (QtQuickView signal
    //    listener) and puts it into the Bundle in onSaveInstanceState, so saving never waits on the Qt thread.
    //  - MainActivity sets restoredState once the root is READY: the saved JSON, or "{}" when there is none. Nothing
    //    is published before that, so the defaults of a fresh engine never replace the state still to be restored.
    signal uiStateSaved(string json)
    property string restoredState: ""
    property bool stateReceived: false
    property string lastSavedState: ""
    readonly property alias uiState: uiState

    onRestoredStateChanged: {
        if (restoredState.length === 0)
            return
        stateReceived = true
        if (!uiState.picture)
            uiState.picture = pictureController()
        if (restoredState !== "{}") {
            const ok = uiState.restore(restoredState)
            console.log("OVT: state restored=" + ok + " frame=" + Selection.frameDecodeIndex)
        }
        publishState()
    }

    function publishState() {
        if (!stateReceived)
            return
        if (!uiState.picture)
            uiState.picture = pictureController()
        const json = uiState.capture()
        if (json.length > 0 && json !== lastSavedState) {
            lastSavedState = json
            root.uiStateSaved(json)
        }
    }

    // The Picture panel's controller (the ViewState owner), once the panel exists.
    function pictureController() {
        const item = shell.dockWorkspace ? shell.dockWorkspace.panelItems["picture"] : undefined
        return item && item.controller ? item.controller : null
    }

    AndroidState {
        id: uiState

        selection: Selection
        dock: DockModel
        project: Project
        // Shell state the models do not hold.
        panelState: shell.dockWorkspace ? {
            "focusedPanel": shell.dockWorkspace.focusedPanel,
            "drawerOpen": shell.dockWorkspace.drawerOpen,
            "singleIndex": shell.dockWorkspace.singleIndex,
            "tabbedPanel": shell.dockWorkspace.tabbedPanel,
            "playerControls": player.controlsShown,
            "playerSheet": player.openSheet
        } : ({})
        onPanelStateChanged: Qt.callLater(root.publishState)
        onRestored: {
            const ws = shell.dockWorkspace
            if (!ws)
                return
            const p = panelState
            if (typeof p.singleIndex === "number")
                ws.singleIndex = p.singleIndex
            if (typeof p.drawerOpen === "boolean")
                ws.drawerOpen = p.drawerOpen
            if (typeof p.tabbedPanel === "string")
                ws.tabbedPanel = p.tabbedPanel
            if (typeof p.focusedPanel === "string" && p.focusedPanel.length > 0)
                ws.focusedPanel = p.focusedPanel
            if (typeof p.playerControls === "boolean")
                player.controlsShown = p.playerControls
            if (typeof p.playerSheet === "string" && player.sheetComponents[p.playerSheet] !== undefined)
                player.openSheet = p.playerSheet
        }
    }

    // Changes that alter the saved state; one capture per event-loop turn.
    Connections {
        target: Selection
        function onChanged(mask) { Qt.callLater(root.publishState) }
    }
    Connections {
        target: DockModel
        function onLayoutChanged() { Qt.callLater(root.publishState) }
    }
    Connections {
        target: Project
        function onFilesChanged() { Qt.callLater(root.publishState) }
        function onPathChanged() { Qt.callLater(root.publishState) }
    }
    Connections {
        target: uiState.picture
        ignoreUnknownSignals: true
        function onViewChanged() { Qt.callLater(root.publishState) }
        function onPlaneChanged() { Qt.callLater(root.publishState) }
    }

    // Main.qml's window palette, less placeholderText, which a Control's palette does not offer on Qt 6.4 (the
    // oldest Qt the desktop tests build with); the controls' own default applies there.
    palette {
        window: OvtStyle.window
        windowText: OvtStyle.text
        base: OvtStyle.panel
        alternateBase: OvtStyle.window
        text: OvtStyle.text
        button: OvtStyle.panel
        buttonText: OvtStyle.text
        highlight: OvtStyle.highlight
        highlightedText: OvtStyle.highlightedText
        mid: OvtStyle.border
        dark: OvtStyle.border
        light: OvtStyle.panel
        toolTipBase: OvtStyle.panel
        toolTipText: OvtStyle.text
    }
    font.pixelSize: OvtStyle.fontSize

    background: Rectangle {
        color: OvtStyle.window
    }

    // System bars, display cutout and keyboard (dp), set by MainActivity.applyInsets. The Qt view covers the whole
    // window, because Qt 6.8 maps touches wrongly in a view that is not at the window's origin (see
    // keepInsideSystemBars), so the root keeps its own controls out of the bars.
    property real insetLeft: 0
    property real insetTop: 0
    property real insetRight: 0
    property real insetBottom: 0
    // #1713: MainActivity sets this after the first insets; until then the layout is not final and the HDR sibling
    // stays hidden rather than sit off the picture (24 px on a phone) until the insets arrive.
    property bool insetsKnown: false
    // The player layout runs under the system bars and keeps its own controls out of them.
    leftPadding: playerActive ? 0 : insetLeft
    rightPadding: playerActive ? 0 : insetRight
    // Menus clamp themselves to the window minus the system bars (OvtMenu margins, WI-A.453c).
    Binding { target: OvtStyle; property: "safeLeft"; value: root.insetLeft }
    Binding { target: OvtStyle; property: "safeTop"; value: root.insetTop }
    Binding { target: OvtStyle; property: "safeRight"; value: root.insetRight }
    Binding { target: OvtStyle; property: "safeBottom"; value: root.insetBottom }
    // #1872: the shared ToolTip of `ToolTip.text` is a popup too; it takes the theme's colours like every other one.
    Binding { target: root.ToolTip.toolTip; property: "palette"; value: OvtStyle.popupPalette }

    header: ColumnLayout {
        spacing: 0
        visible: !root.playerActive

        Item {
            objectName: "insetTopSpacer"
            Layout.preferredHeight: root.insetTop
        }
        // Below 1200 dp the menus open from the compact bar's Menu button instead (WI-A.453c):
        // eight 48 dp menu titles and the toolbar do not both fit. The single pane (< 600 dp) has no compact bar.
        OvtMenuBar {
            objectName: "menuBar"
            Layout.fillWidth: true
            Layout.leftMargin: root.insetLeft
            Layout.rightMargin: root.insetRight
            actions: shell.actions
            visible: shell.layoutClass === "three" || shell.layoutClass === "single"
        }
        MainToolBar {
            objectName: "toolBar"
            Layout.fillWidth: true
            Layout.leftMargin: root.insetLeft
            Layout.rightMargin: root.insetRight
            layoutClass: shell.layoutClass
            actions: shell.actions
            onJobsClicked: shell.toggleJobs()
        }
    }

    AppShell {
        id: shell

        anchors.fill: parent
    }

    PlayerShell {
        id: player

        objectName: "playerShell"
        anchors.fill: parent
        z: 1
        workspace: shell.dockWorkspace
        actions: shell.actions
        active: root.playerActive
        insetLeft: root.insetLeft
        insetTop: root.insetTop
        insetRight: root.insetRight
        insetBottom: root.insetBottom
        // The sheets of §11.5.8 item 4, by name: Info (WI-A.461), Layers (WI-A.462), More (WI-A.463).
        sheetComponents: ({
            "info": infoSheetComponent,
            "layers": layersSheet,
            "more": moreSheet
        })
    }
    Component {
        id: infoSheetComponent

        InfoSheet {}
    }

    Component {
        id: layersSheet

        LayersSheet {}
    }

    Component {
        id: moreSheet

        MoreSheet {}
    }

    footer: StatusBar {
        visible: !root.playerActive
        actions: shell.actions
        cursorText: shell.pictureCursor
        zoomText: shell.pictureZoom
        leftPadding: padding + root.insetLeft
        rightPadding: padding + root.insetRight
        bottomPadding: padding + root.insetBottom
    }

    // As Main.qml does on the desktop: bookmarks follow the open project (WI-2.487). The Picture panel's controller
    // joins the saved state (it is created with the dock, before this runs).
    Component.onCompleted: {
        widestLayout = Math.max(widestLayout, windowWidth)  // #1272: a window the root already had at creation
        Platform.attachShell(root)
        Bookmarks.attach(Project, Selection)
        // The file-open chain (WI-2.490): container, track, index job and analysis session per opened file.
        StreamSessions.bind(Project, JobsModel, AnalysisHost, Selection)
        StreamSessions.setDiagnostics(DiagnosticsModel)  // Spec rc126 (#1623): the "no analysis plugin" rows
        OverlayModes.bind(AnalysisHost, Selection, StreamSessions)
        CommandBuilder.bind(Project, Selection, OverlayModes)  // Copy as command (WI-2.522)
        FrameNavigator.bind(StreamSessions, Selection)  // Navigate actions and toolbar stepping (WI-1.469)
        Playback.bind(StreamSessions, Selection)  // Play/Pause at 1× (WI-1.470)
        ExportActions.bind(StreamSessions, Selection)  // File ▸ Export (WI-2.488), as Main.qml does (WI-A.452c)
        Project.attachOverlayModes(OverlayModes)  // panel_state.overlay_modes (WI-2.491)
        uiState.picture = root.pictureController()
        shell.actions.openHandler = function () { root.openRequested() }
        shell.actions.recentHandler = function (path) { root.recentOpenRequested(path) }
        shell.actions.exportHandler = function () {
            root.exportRequested(ExportActions.defaultFileName("file.export.containerJson", ""))
        }
        shell.actions.platformRecents = root.recentEntries(recentDocuments)
        shell.actions.playerLayoutAvailable = Qt.binding(() => shell.compactEnabled && shell.layoutClass !== "three")
        Qt.callLater(root.updatePictureSurface)
    }
}
