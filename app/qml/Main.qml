// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Main window of OVT Studio (chapter 11 §11.2.1, §11.2.3, §11.2.4; WI-1.450): menu bar, toolbar, the shell and the
// status bar. Every action whose feature is not built yet is disabled (Actions.qml). The title comes from main.cpp
// (OVT_PRODUCT_NAME, chapter 15 §15.7.4), so no product name is written here. The window content lives in
// AppShell.qml, MainToolBar.qml and StatusBar.qml, which Android's Item root (AndroidShell.qml) shares (WI-A.450).

import QtQuick
import QtQuick.Controls
import OvtStudio

ApplicationWindow {
    objectName: "mainWindow"
    id: root

    // A file path from the command line (main.cpp): opened once the window exists (FR-GUI-027).
    property string initialFile: ""
    // Files the operating system hands to the app (macOS Open With, `open -a`; main.cpp, FileOpenRelay): one request per
    // file, opened in arrival order. One that arrives while the recovery prompt or an "Open as" question is up waits
    // until it is answered, so the file is not lost to the dialog and the dialog keeps one file to ask about.
    property var pendingOpens: []
    function openFromSystem(path) {
        pendingOpens.push(path)
        drainOpens()
    }
    function drainOpens() {
        while (pendingOpens.length > 0 && !shell.recoveryItem.visible && !shell.openAsDialogItem.visible) {
            const path = pendingOpens.shift()
            if (Project.isOpen(path)) {  // the command line's file, or one opened already: show the window
                root.raise()
                root.requestActivate()
            } else {
                Project.openFile(path)
            }
        }
    }
    Connections {
        target: shell.recoveryItem

        function onClosed() {
            root.drainOpens()
        }
    }
    Connections {
        target: shell.openAsDialogItem

        function onClosed() {
            root.drainOpens()
        }
    }
    // The Open-as dialog, for tests.
    readonly property var openAsDialogItem: shell.openAsDialogItem
    // The file chooser of File ▸ Open…, for tests.
    readonly property var fileChooserItem: shell.fileChooserItem
    // The File menu's prompts (Close File's confirmation, the recovery prompt), for tests.
    readonly property var closeConfirmItem: shell.closeConfirmItem
    readonly property var recoveryItem: shell.recoveryItem

    width: 1280
    height: 800
    minimumWidth: 1024
    minimumHeight: 640
    visible: true
    color: OvtStyle.window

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
        placeholderText: OvtStyle.textMuted
        mid: OvtStyle.border
        dark: OvtStyle.border
        light: OvtStyle.panel
        toolTipBase: OvtStyle.panel
        toolTipText: OvtStyle.text
    }
    font.pixelSize: OvtStyle.fontSize
    // #1872: the shared ToolTip of `ToolTip.text` keeps up with a theme switch like every other popup.
    Binding { target: root.ToolTip.toolTip; property: "palette"; value: OvtStyle.popupPalette }

    Component.onCompleted: {
        RecentFiles.bind(Project)  // File ▸ Open Recent and the Welcome page's list (WI-1.454c)
        Bookmarks.attach(Project, Selection)
        // The file-open chain (WI-2.490): container, track, index job and analysis session per opened file.
        StreamSessions.bind(Project, JobsModel, AnalysisHost, Selection)
        StreamSessions.setDiagnostics(DiagnosticsModel)  // Spec rc126 (#1623): the "no analysis plugin" rows
        OverlayModes.bind(AnalysisHost, Selection, StreamSessions)
        CommandBuilder.bind(Project, Selection, OverlayModes)  // Copy as command (WI-2.522)
        FrameNavigator.bind(StreamSessions, Selection)  // Navigate actions and toolbar stepping (WI-1.469)
        Playback.bind(StreamSessions, Selection)  // Play/Pause at 1× (WI-1.470)
        ExportActions.bind(StreamSessions, Selection)  // File ▸ Export (WI-2.488)
        ExtractActions.bind(StreamSessions, Selection)  // File ▸ Extract… (WI-2.492)
        HdrMetadataModel.bind(StreamSessions)  // the HDR panel's Metadata tab follows the active file (#1262)
        Project.attachOverlayModes(OverlayModes)  // panel_state.overlay_modes (WI-2.491)
        if (initialFile !== "")
            Project.openFile(initialFile)
        shell.offerRecovery(initialFile)  // an autosave of the project just loaded, or of the untitled one (WI-1.454d)
    }

    menuBar: OvtMenuBar {
        objectName: "menuBar"
        actions: shell.actions
    }

    header: MainToolBar {
        id: toolBar

        actions: shell.actions

        onJobsClicked: shell.toggleJobs()
    }

    AppShell {
        id: shell

        anchors.fill: parent
    }

    footer: StatusBar {
        id: statusBar

        actions: shell.actions
        cursorText: shell.pictureCursor
        zoomText: shell.pictureZoom
    }

    // View ▸ HDR monitor window (WI-1.463b): the second window, created while checked (desktop only).
    readonly property alias hdrMonitorWindow: hdrMonitorLoader.item
    Loader {
        id: hdrMonitorLoader

        objectName: "hdrMonitorLoader"
        active: HdrMonitor.available && HdrMonitor.open
        source: Qt.resolvedUrl("HdrMonitorWindow.qml")
        onLoaded: item.mainActions = shell.actions
    }
    // The monitor window goes with the main window (it would otherwise keep the application running).
    onClosing: HdrMonitor.open = false
}
