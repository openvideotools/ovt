// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The central Actions object of the shell (chapter 11 §11.2.3, WI-1.450). The menus and the toolbar are built from
// `menus` below; an action is enabled only when `enabledIds` lists it, so a menu item whose feature does not
// exist yet is visible but disabled. Later work items enable their actions by adding the id to `enabledIds`
// and handling it in `trigger()`. The menu text is the specification's wording (§11.2.3), untranslated.

import QtQuick
import QtQuick.Controls
import OvtStudio

QtObject {
    id: actions

    // The three theme actions are mutually exclusive, so clicking the active theme keeps its check mark.
    readonly property ActionGroup themeGroup: ActionGroup {
        exclusive: true
    }

    // Ids that do something so far: Quit, the three themes, Cancel all jobs (WI-1.453), the Jobs popover, Go to,
    // Preferences and the Keyboard map (WI-1.466), the dock actions (WI-1.451: presets, Reset Layout, Picture only,
    // area toggles, focus panel N and tab cycling; the last two are handled by DockWorkspace through activated()), and
    // the Picture panel's planes and zoom (WI-1.456, handled by PicturePanel through activated()), and HDR output
    // (WI-1.463; enabled only on an HDR-capable display, see isEnabled()). View ▸ HDR monitor window (WI-1.463b) is
    // enabled on the desktop only, also in isEnabled(). The compare keys (C, Shift+C, X, [, ], the false-colour toggle;
    // WI-2.486) are handled by PicturePanel's CompareController through activated(); they were only reachable with the
    // picture region focused until the decode feed (WI-1.468) put a B picture on screen for the IPC tests. Every
    // Navigate move except play/pause, the error moves and the bookmark moves (WI-1.469) is carried out by
    // FrameNavigator and enabled while the active file has frames, see isEnabled(); Play/Pause (WI-1.470) is carried
    // out by Playback and enabled under the same condition. Edit ▸ Copy as JSON (Ctrl+Shift+C, WI-2.488c) is handled by
    // DockWorkspace: the focused panel's copyJson().
    readonly property var enabledIds: ["file.quit", "analysis.cancelAll", "view.theme.system", "view.theme.light", "view.theme.dark",
        "view.jobs", "navigate.addBookmark", "navigate.addComment", "navigate.nextBookmark", "navigate.previousBookmark", "edit.goTo", "edit.preferences", "help.keyboardMap",
        "view.layout.analyze", "view.layout.syntax", "view.layout.quality", "view.layout.hdr", "view.layout.compare",
        "view.resetLayout", "view.pictureOnly", "view.area.left", "view.area.right", "view.area.bottom",
        "view.nextTab", "view.previousTab", "view.focusPanel1", "view.focusPanel2", "view.focusPanel3",
        "view.focusPanel4", "view.focusPanel5", "view.focusPanel6", "view.focusPanel7", "view.focusPanel8",
        "view.focusPanel9",
        "view.plane.yuv", "view.plane.y", "view.plane.u", "view.plane.v", "view.plane.gray",
        "view.zoom.in", "view.zoom.out", "view.zoom.fit", "view.zoom.100", "view.zoom.200", "view.zoom.400",
        "view.hdrOutput", "help.about",
        "compare.nextMode", "compare.previousMode", "compare.swap", "compare.gainDown", "compare.gainUp",
        "compare.falseColour", "compare.single", "compare.sideBySide", "compare.splitVertical",
        "compare.splitHorizontal", "compare.overlay", "compare.difference", "compare.flicker", "edit.find", "edit.copyJson",
        "overlays.mode.f1", "overlays.mode.f2", "overlays.mode.f3", "overlays.mode.f4", "overlays.mode.f5",
        "overlays.mode.f6", "overlays.mode.f7", "overlays.mode.f8", "overlays.mode.f9", "overlays.mode.f10",
        "overlays.mode.f11", "overlays.mode.f12", "overlays.picture", "overlays.info", "overlays.grid",
        "overlays.motionVectors", "overlays.heatmap", "overlays.legend", "overlays.hex", "overlays.dec",
        "overlays.colourBlindSafe", "overlays.deblockEdges", "overlays.skipHatch"]

    // Platform hooks (WI-A.452b; §11.5.6): on Android the Storage Access Framework flows live in Kotlin. AndroidShell
    // sets `openHandler` (File ▸ Open…, the Welcome page's Open file…, Ctrl+O: the system document picker),
    // `recentHandler(path)` (a recent entry: reopened through the picker so its persisted grant is checked and the
    // list re-ordered), `exportHandler` (File ▸ Export ▸ Container as JSON…: the core's ContainerTree JSON through
    // ACTION_CREATE_DOCUMENT and a write descriptor, WI-A.452c) and `platformRecents` (the RecentFiles.kt list, which the Welcome page shows instead of
    // the desktop RecentFiles singleton). All null on the desktop.
    property var openHandler: null
    property var recentHandler: null
    property var exportHandler: null
    property var platformRecents: null

    // Opens a recent entry: the platform's way where it has one, else directly.
    function openRecent(path) {
        if (recentHandler)
            recentHandler(path)
        else
            Project.openFile(path)
    }

    // View ▸ Dual view (WI-2.489): the Picture panel's DualViewController does the work (it listens to activated()) and
    // reports whether Dual view is on, for the menu check.
    property bool dualViewActive: false
    // The main Picture panel's plane mode (0 YUV, Y, U, V, 4 Gray) and compare mode (CompareController.Mode), reported
    // for the toolbar's combos (WI-1.469b).
    property int planeMode: 0
    property int compareMode: 0
    // Whether a compare mode other than Single can be picked: the panel has a B picture and Dual view is off (#1468).
    // CompareController ignores the other modes without one, so the menus, keys and toolbar disable them instead.
    property bool compareAvailable: false
    readonly property var compareModeIds: ["compare.sideBySide", "compare.splitVertical", "compare.splitHorizontal",
                                           "compare.overlay", "compare.difference", "compare.flicker",
                                           "compare.nextMode", "compare.previousMode"]

    readonly property var presetIds: ({"view.layout.analyze": "Analyze", "view.layout.syntax": "Syntax",
                                       "view.layout.quality": "Quality", "view.layout.hdr": "HDR",
                                       "view.layout.compare": "Compare"})

    // Emitted for every enabled action, from a menu or a shortcut (the shortcut layer calls trigger()). The windows
    // and dialogs that implement an action listen here; later work items add their actions the same way.
    signal activated(string id)

    // Go to handler of the panels (WI-1.455, WI-1.458): called with the parsed target ({kind, value}), returns "" when
    // it navigated or the reason ("no frame") when it did not, leaving the current frame unchanged.
    property var goToHandler: null

    // The bindings shown in the menus: the shortcut map is the Keymap (§11.4.3), never this file.
    function shortcutText(id) {
        return Keymap.display("action." + id)
    }

    function isEnabled(id) {
        if (id === "file.open" && openHandler)
            return true
        // On Android Container as JSON… runs the Kotlin SAF picker (WI-A.452b) instead of the Export dialog; the
        // document it picks takes the desktop's container tree bytes (WI-A.452c, #1322).
        // It waits for the file's session (the index is built in the background): the picker creates the document
        // before the export starts, so an export that cannot run would leave an empty file behind.
        if (id === "file.export.containerJson" && exportHandler)
            return Project.fileCount > 0 && ExportActions.enabledItems.indexOf(id) >= 0
        // The other Export items (spec §11.5.6, #1964: WI-A.452d owns them) open the desktop Export dialog with a local file chooser, which Android has no
        // SAF flow for yet (only Container as JSON, WI-A.452c): they stay disabled there, as they were while
        // ExportActions was not bound in the Android shell.
        if (id.indexOf("file.export.") === 0 && id !== "file.export.menu" && exportHandler)
            return false
        // File ▸ Open…, Open Reference…, Open project… and Open Recent (WI-1.454c). Android opens through the Storage
        // Access Framework (WI-A.452b): Open through openHandler above, the recents through recentHandler (WI-A.453c).
        if (id === "file.open" || id === "file.openReference" || id === "file.openProject")
            return Qt.platform.os !== "android"
        // WI-1.454d: New Window, Save Project and Save Project As… are desktop only, like the chooser; Close File is not.
        if (id === "file.newWindow")
            return Qt.platform.os !== "android"
        if (id === "file.save" || id === "file.saveAs")
            return Qt.platform.os !== "android" && Project.fileCount > 0
        if (id === "file.close")
            return Project.fileCount > 0
        // Close All Files and File ▸ Switch File (WI-1.454e, #1353).
        if (id === "file.closeAll")
            return Project.fileCount > 0
        // File ▸ Switch File ▸ <file>: enabled while that file is still open.
        if (id.indexOf(switchFilePrefix) === 0)
            return Project.files.some(f => f.id === id.substring(switchFilePrefix.length))
        if (id.indexOf(recentOpenPrefix) === 0)
            return desktopRecents || platformRecents !== null
        if (id === "file.recent.clear")
            return desktopRecents && RecentFiles.entries.length > 0
        // File ▸ Extract… (WI-2.492): while an indexed H.264, H.265 or AV1 stream is open.
        if (id === "file.extract")
            return ExtractActions.unavailableReason === ""
        // File ▸ Export (WI-2.488): the items whose exporter can run now; the Export menu key opens the dialog.
        if (id === "file.export.menu")
            return true
        if (id.indexOf("file.export.") === 0)
            return ExportActions.enabledItems.indexOf(id) >= 0
        // Every panel but the Picture can be closed and re-opened (FR-GUI-001).
        if (id.indexOf("view.panels.") === 0)
            return id !== "view.panels.picture"
        // Play/Pause (WI-1.470) works while the active file has frames. Spec rc126 (#1419): a tap of Space triggers
        // it, Space held while dragging still pans (ShortcutLayer's SpaceTapFilter); another bound key fires on press.
        if (id === "navigate.playPause")
            return Playback.available
        // The Navigate moves (WI-1.469) and the decode / display order switch work while the active file has frames.
        if (FrameNavigator.handles(id) || id === "view.order")
            return FrameNavigator.available
        // Analyse frame (A, WI-2.480) needs a stream with an analysis session (AnalysisHost.store).
        if (id === "analysis.frame")
            return AnalysisHost.store !== null
        // Dual view needs a picture to show twice, and the picture host (Qt 6.7).
        if (id === "view.dualView")
            return Platform.pictureHostAvailable && Project.fileCount > 0
        // NATIVE (HDR) output needs an HDR-capable display (R-ARCH-2, §11.2.4).
        if (id === "view.hdrOutput")
            return DisplayCaps.hdrCapable
        // The HDR monitor window is a second window: desktop only (§11.2.1, WI-1.463b).
        if (id === "view.hdrMonitor")
            return HdrMonitor.available
        // A compare mode needs a reference picture as B (#1468); Single is always there to go back to.
        if (compareModeIds.indexOf(id) >= 0)
            return compareAvailable
        // Overlay modes the plugin cannot serve stay visible but disabled ("n/a (plugin)", WI-2.481).
        if (id.indexOf("overlays.mode.f") === 0)
            // modeAvailable() is invokable and notifies nothing; mode is a property of the same `changed` signal as
            // setUnavailableModes(), so a binding that calls isEnabled() (the shortcut layer's) is re-evaluated with it.
            return OverlayModes.mode >= 1 && OverlayModes.modeAvailable(parseInt(id.substring("overlays.mode.f".length)))
        if (id === "view.playerLayout")
            return playerLayoutAvailable
        return enabledIds.indexOf(id) >= 0
    }

    function isChecked(id) {
        if (id === "view.playerLayout")
            return Settings.revision >= 0 && Settings.value("android", "layout", "player") !== "panels"
        if (id === "view.order")
            return FrameNavigator.displayOrder
        if (id.indexOf("view.theme.") === 0)
            return Settings.theme === id.substring("view.theme.".length)
        if (id.indexOf("view.panels.") === 0)
            return DockModel.openPanels.indexOf(id.substring("view.panels.".length)) >= 0
        if (id === "view.pictureOnly")
            return DockModel.pictureOnly
        if (id === "view.hdrOutput")
            return HdrView.hdrOutput && DisplayCaps.hdrCapable
        if (id === "view.hdrMonitor")
            return HdrMonitor.open
        if (id === "view.dualView")
            return dualViewActive
        // File ▸ Switch File ▸ <file>: checked when it is the active file.
        if (id.indexOf(switchFilePrefix) === 0)
            return Project.activeFile === id.substring(switchFilePrefix.length)
        if (OverlayModes.handles(id))
            return OverlayModes.isChecked(id)
        return false
    }

    // The Open Recent entries carry their path in the id: "file.recent.open:<path>".
    readonly property string recentOpenPrefix: "file.recent.open:"
    // The desktop Open Recent submenu (RecentFiles, recent_files.json) is off on Android, where the submenu lists
    // AndroidShell.recentDocuments instead (WI-A.453c). (#1273) The tests set it.
    property bool desktopRecents: !Platform.isAndroid
    // The Android shell's player layout (§11.5.8, WI-A.460): View ▸ Player layout, below 1200 dp only. The desktop
    // never shows the entry.
    property bool playerLayoutAvailable: false

    // The entries of the Open Recent submenu: the newest `recent_files_count` of RecentFiles (pinned first), then
    // Clear Recent Files; "No recent files" (disabled) when the list is empty. OvtMenu rebuilds them each time the
    // submenu opens.
    // On Android (no desktop list) the entries are `platformRecents`, the RecentFiles.kt list the Welcome page shows:
    // display names in its order (the URI is never shown), and no Clear item, which would also have to release
    // the persisted grants (#1273, WI-A.453c); choosing one runs `recentHandler` (AndroidShell.recentOpenRequested).
    function recentItems() {
        const entries = desktopRecents ? RecentFiles.entries : (platformRecents ?? [])
        if (entries.length === 0)
            return [item("file.recent.none", "No recent files")]
        const limit = Settings.value("general", "recent_files_count", 10)
        const items = entries.slice(0, limit).map(e => item(recentOpenPrefix + e.path, e.name))
        if (!desktopRecents)
            return items
        items.push(separator)
        items.push(item("file.recent.clear", "Clear Recent Files"))
        return items
    }

    // Spec rc126 (#1623): why a disabled action cannot run, where the user should be told ("" otherwise): the
    // Analyse items and the analysis modes of a stream that can never be analysed. Shown under the menu item, and in
    // the status bar when its key is pressed.
    function disabledReason(id) {
        if (id === "analysis.frame" || id === "analysis.gop" || id === "analysis.range")
            return isEnabled(id) ? "" : OverlayModes.analysisUnavailableReason  // StreamSessions' active stream
        if (id.indexOf("overlays.mode.f") === 0)
            return OverlayModes.modeReason(parseInt(id.substring("overlays.mode.f".length)))
        // Android Container as JSON…, while the opened file has no session yet (WI-A.452c).
        if (id === "file.export.containerJson" && exportHandler && Project.fileCount > 0)
            return isEnabled(id) ? "" : ExportActions.unavailableReason(id)
        return ""
    }

    // A one-line note for the status bar (StatusBar.qml), cleared after a few seconds.
    property string statusNote: ""

    readonly property Timer statusNoteTimer: Timer {
        interval: 4000
        onTriggered: actions.statusNote = ""
    }

    // The Switch File entries carry the project's file id: "file.switch:<id>" (WI-1.454e, #1353).
    readonly property string switchFilePrefix: "file.switch:"

    // The open files as "name · role", the active one checked; "No file open" (disabled) when there is none. The File
    // ▸ Switch File submenu and the status bar's file menu are both built from it, each time they open.
    function switchFileItems() {
        if (Project.fileCount === 0)
            return [item("file.switch.none", "No file open")]
        return Project.files.map(f => item(switchFilePrefix + f.id, fileLabel(f), true))
    }

    function fileLabel(f) {
        return f.role !== undefined && f.role !== "" && f.role !== "single" ? f.name + " · " + f.role : f.name
    }

    // Shows `text` in the status bar for a moment (the status note of a disabled item).
    function showNote(text) {
        statusNote = text
        statusNoteTimer.restart()
    }

    function trigger(id) {
        if (!isEnabled(id)) {
            const reason = disabledReason(id)
            if (reason !== "") {
                statusNote = reason
                statusNoteTimer.restart()
            }
            return
        }
        activated(id)
        if (id === "file.open" && openHandler)
            openHandler()
        else if (id === "file.export.containerJson" && exportHandler)
            exportHandler()
        else if (id.indexOf(recentOpenPrefix) === 0)
            openRecent(id.substring(recentOpenPrefix.length))
        else if (id === "file.recent.clear")
            RecentFiles.clear()
        else if (id.indexOf(switchFilePrefix) === 0)
            Project.activeFile = id.substring(switchFilePrefix.length)
        else if (id === "file.newWindow")
            Project.launchNewWindow("")
        else if (id === "file.quit")
            Qt.quit()
        else if (id === "analysis.cancelAll")
            JobsModel.cancelAll()
        else if (id.indexOf("view.theme.") === 0)
            Settings.theme = id.substring("view.theme.".length)
        else if (id === "view.playerLayout")
            Settings.setValue("android", "layout", isChecked(id) ? "panels" : "player")
        else if (presetIds[id] !== undefined)
            DockModel.applyPreset(presetIds[id])
        else if (id === "view.resetLayout")
            DockModel.resetLayout()
        else if (id === "view.pictureOnly")
            DockModel.pictureOnly = !DockModel.pictureOnly
        else if (id === "view.hdrOutput")
            HdrView.hdrOutput = !HdrView.hdrOutput
        else if (id === "view.hdrMonitor")
            HdrMonitor.open = !HdrMonitor.open
        else if (OverlayModes.handles(id))
            OverlayModes.activate(id)
        else if (id === "navigate.playPause")
            Playback.toggle()
        else if (FrameNavigator.handles(id))
            FrameNavigator.navigate(id)
        else if (id === "view.order")
            FrameNavigator.toggleOrder()
        else if (id === "view.area.left")
            DockModel.leftVisible = !DockModel.leftVisible
        else if (id === "view.area.right")
            DockModel.rightVisible = !DockModel.rightVisible
        else if (id === "view.area.bottom")
            DockModel.bottomVisible = !DockModel.bottomVisible
        else if (id.indexOf("view.panels.") === 0)
            DockModel.togglePanel(id.substring("view.panels.".length))
    }

    // View ▸ Panels: one checkable entry per dock panel.
    function panelItems() {
        return DockModel.allPanels().map(p => item("view.panels." + p, DockModel.panelTitle(p), true))
    }

    // Entries: {id, text, shortcut, checkable}, {separator: true} or {text, items: [...]} for a submenu.
    function item(id, text, checkable) {
        return {"id": id, "text": text, "checkable": checkable === true,
                "group": id.indexOf("view.theme.") === 0 ? "theme" : ""}
    }
    readonly property var separator: ({"separator": true})

    readonly property var menus: [
        {"text": "File", "items": [
            item("file.open", "Open…"),
            item("file.openReference", "Open Reference…"),
            {"text": "Open Recent", "recent": true, "items": [item("file.recent.none", "No recent files")]},
            item("file.newWindow", "New Window"),
            separator,
            item("file.save", "Save Project"),
            item("file.saveAs", "Save Project As…"),
            item("file.close", "Close File"),
            item("file.closeAll", "Close All Files"),
            {"text": "Switch File", "switchFiles": true, "items": [item("file.switch.none", "No file open")]},
            separator,
            item("file.extract", "Extract…"),
            {"text": "Export", "items": [
                item("file.export.framePng", "Frame as PNG (SDR/HDR)…"),
                item("file.export.plane", "Plane as PGM/Y4M…"),
                item("file.export.statisticsCsv", "Statistics CSV…"),
                item("file.export.metrics", "Metrics CSV/JSON…"),
                item("file.export.syntaxJson", "Syntax as JSON…"),
                item("file.export.containerJson", "Container as JSON…"),
                item("file.export.unitBytes", "Selected Unit bytes…")]},
            separator,
            item("file.quit", "Quit")]},
        {"text": "Edit", "items": [
            item("edit.copy", "Copy"),
            item("edit.copyJson", "Copy as JSON"),
            item("edit.find", "Find…"),
            item("edit.goTo", "Go to…"),
            separator,
            item("edit.preferences", "Preferences…")]},
        {"text": "View", "items": [
            {"text": "Layout", "items": [
                item("view.layout.analyze", "Analyze"),
                item("view.layout.syntax", "Syntax"),
                item("view.layout.quality", "Quality"),
                item("view.layout.hdr", "HDR"),
                item("view.layout.compare", "Compare"),
                separator,
                item("view.layout.save", "Save current…"),
                item("view.layout.manage", "Manage…")]},
            // FR-GUI-002 (chapter 4 wins over the §11.2.3 menu table, which does not list it).
            item("view.resetLayout", "Reset Layout"),
            {"text": "Panels", "items": panelItems()},
            item("view.pictureOnly", "Picture only", true),
            ...(playerLayoutAvailable ? [item("view.playerLayout", "Player layout", true)] : []),
            item("view.dualView", "Dual view", true),
            {"text": "Arrangement", "items": [
                item("view.arrangement.horizontal", "Horizontal", true),
                item("view.arrangement.vertical", "Vertical", true)]},
            item("view.fullScreen", "Full screen"),
            item("view.order", "Decode order / Display order"),
            {"text": "Zoom", "items": [
                item("view.zoom.in", "In"),
                item("view.zoom.out", "Out"),
                item("view.zoom.fit", "Fit"),
                item("view.zoom.100", "100 %"),
                item("view.zoom.200", "200 %"),
                item("view.zoom.400", "400 %")]},
            {"text": "Plane", "items": [
                item("view.plane.yuv", "YUV"),
                item("view.plane.y", "Y"),
                item("view.plane.u", "U"),
                item("view.plane.v", "V"),
                item("view.plane.gray", "Gray")]},
            item("view.hdrOutput", "HDR output", true),
            item("view.hdrMonitor", "HDR monitor window", true),
            {"text": "Theme", "items": [
                item("view.theme.system", "System", true),
                item("view.theme.light", "Light", true),
                item("view.theme.dark", "Dark", true)]}]},
        {"text": "Overlays", "items": [
            {"text": "Modes", "items": [
                item("overlays.mode.f1", "Coding flow / partitions"),
                item("overlays.mode.f2", "Prediction"),
                item("overlays.mode.f3", "Motion vectors"),
                item("overlays.mode.f4", "Transform / residual"),
                item("overlays.mode.f5", "QP map"),
                item("overlays.mode.f6", "Bits heatmap"),
                item("overlays.mode.f7", "Reference indices"),
                item("overlays.mode.f8", "Loop filter"),
                item("overlays.mode.f9", "In-loop filter params (SAO / CDEF / LR)"),
                item("overlays.mode.f10", "Metrics heatmap"),
                item("overlays.mode.f11", "Plain picture"),
                item("overlays.mode.f12", "HDR false colour")]},
            separator,
            item("overlays.picture", "Picture", true),
            item("overlays.info", "Info labels", true),
            item("overlays.grid", "Grid", true),
            item("overlays.motionVectors", "Motion vectors", true),
            item("overlays.heatmap", "Heatmap", true),
            item("overlays.legend", "Legend", true),
            item("overlays.hex", "Hex", true),
            item("overlays.dec", "Dec", true),
            {"text": "Heatmap colour map", "items": [
                item("overlays.colourMap.viridis", "Viridis", true)]},
            separator,
            item("overlays.colourBlindSafe", "Colour-blind-safe palette", true)]},
        {"text": "Navigate", "items": [
            item("navigate.next", "Next frame"),
            item("navigate.previous", "Previous frame"),
            item("navigate.next10", "Forward 10 frames"),
            item("navigate.previous10", "Back 10 frames"),
            {"text": "Next frame of type", "items": [
                item("navigate.nextType.i", "I"),
                item("navigate.nextType.p", "P"),
                item("navigate.nextType.b", "B"),
                item("navigate.nextType.temporalId", "Same temporal id")]},
            {"text": "Previous frame of type", "items": [
                item("navigate.previousType.i", "I"),
                item("navigate.previousType.p", "P"),
                item("navigate.previousType.b", "B"),
                item("navigate.previousType.temporalId", "Same temporal id")]},
            item("navigate.nextKey", "Next I/Key frame"),
            item("navigate.previousKey", "Previous I/Key frame"),
            separator,
            item("navigate.first", "First frame"),
            item("navigate.last", "Last frame"),
            item("navigate.nextError", "Next error"),
            item("navigate.previousError", "Previous error"),
            item("navigate.nextBookmark", "Next bookmark"),
            item("navigate.previousBookmark", "Previous bookmark"),
            separator,
            item("navigate.playPause", "Play/Pause"),
            {"text": "Playback rate", "items": [
                item("navigate.rate.025", "0.25×", true),
                item("navigate.rate.05", "0.5×", true),
                item("navigate.rate.1", "1×", true),
                item("navigate.rate.2", "2×", true)]}]},
        {"text": "Analysis", "items": [
            item("analysis.frame", "Analyse current frame"),
            item("analysis.gop", "Analyse GOP"),
            item("analysis.range", "Analyse range…"),
            item("analysis.cancelAll", "Cancel all jobs"),
            separator,
            item("analysis.metrics", "Metrics job…"),
            item("analysis.hdrScan", "HDR scan range…"),
            item("analysis.clearCache", "Clear cache for file")]},
        {"text": "Compare", "items": [
            {"text": "Mode", "items": [
                item("compare.single", "Single"),
                item("compare.sideBySide", "Side by side"),
                item("compare.splitVertical", "Split vertical"),
                item("compare.splitHorizontal", "Split horizontal"),
                item("compare.overlay", "Overlay"),
                item("compare.difference", "Difference"),
                item("compare.flicker", "Flicker")]},
            item("compare.swap", "Swap A/B"),
            {"text": "Difference gain", "items": [
                item("compare.gain.1", "1", true),
                item("compare.gain.2", "2", true),
                item("compare.gain.4", "4", true),
                item("compare.gain.8", "8", true),
                item("compare.gain.16", "16", true),
                item("compare.gain.32", "32", true)]},
            item("compare.falseColour", "False colour difference", true),
            item("compare.lockPanZoom", "Lock pan/zoom", true)]},
        {"text": "Help", "items": [
            item("help.keyboardMap", "Keyboard map"),
            item("help.specReferences", "Spec references"),
            item("help.about", "About"),
            item("help.diagnosticsBundle", "Report diagnostics bundle…")]}
    ]
}
