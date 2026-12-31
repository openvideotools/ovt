// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The content of the main window below the toolbar and above the status bar (chapter 11 §11.2; WI-1.450), as an
// Item. WI-A.450 factored it out of Main.qml (issue #356): Android's QtQuickView only accepts an Item root, so the
// desktop ApplicationWindow (Main.qml) and the Android root (AndroidShell.qml) both host this one shell, together with
// OvtMenuBar, MainToolBar and StatusBar. It owns the Actions, the dialogs, the Jobs popover, the window-level
// shortcuts, drag-and-drop of files and the dock workspace (whose Picture panel shows the Welcome page while no file
// is open).

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

Item {
    id: shell

    objectName: "appShell"

    // The Picture panel's probe read-out, for the Selection Info probe row (§11.3.9).
    property string pictureReadout: ""
    // The pinned probe's previous-frame values and difference (WI-1.475), for the same row.
    property string pictureProbePrevious: ""
    property string pictureProbeDelta: ""
    property bool pictureProbePending: false
    // The Picture panel's cursor read-out and zoom, for the status bar (§11.2.4, WI-1.474).
    property string pictureCursor: ""
    property string pictureZoom: ""

    // Compact layouts of §11.5.2 (WI-A.451): on in the Android build, driven by `widthDp` (Platform.widthDp). The
    // properties exist so that tests can run the breakpoints against a mocked Platform on the desktop.
    property bool compactEnabled: Platform.isAndroid
    // A short window in the two-pane or vertical class (a phone in landscape, 914 x 411 dp, #1616): the compact bar
    // becomes a rail beside the workspace, a Picture alone in its group shows no tab header, and the Picture's header
    // keeps one row, so the frame itself keeps a usable height. Tablets, the Fold and the desktop are never short.
    readonly property bool shortWindow: (layoutClass === "two" || layoutClass === "vertical") && height < 480
    property real widthDp: Platform.widthDp
    // The layout class in force: "three", "two", "vertical" or "single".
    readonly property alias layoutClass: compactLayout.layoutClass
    // The dock workspace, for tests.
    readonly property alias dockWorkspace: compactLayout.workspace
    // The single-pane bottom navigation's height, 0 when hidden (AndroidShell's debugHandleLift).
    readonly property alias bottomNavHeight: compactLayout.bottomNavHeight
    // The central Actions object that the menu bar, the shortcuts and the panels share.
    readonly property alias actions: actions
    // The Open-as dialog, for tests.
    readonly property alias openAsDialogItem: openAsDialog
    // The file chooser of File ▸ Open… (for tests).
    readonly property var fileChooserItem: dialogs.fileChooser
    // The File menu's prompts (WI-1.454d), for tests.
    readonly property var closeConfirmItem: dialogs.closeConfirm
    readonly property var recoveryItem: dialogs.recovery

    // Offers an autosave of the project for recovery (Main.qml calls it at start-up, WI-1.454d).
    function offerRecovery(launchFile) {
        dialogs.offerRecovery(launchFile)
    }
    // The Jobs popover, for tests.
    readonly property alias jobsPopoverItem: jobsPopover
    // True while a modal dialog of Dialogs.qml is open (the Keymap's shortcuts wait), for tests.
    readonly property bool dialogOpen: dialogs.anyOpen
    // The dock panels this build has (panel id → Component). Every id of DockModel.allPanels() is either here or in
    // panelsNotBuilt; tst_main checks that, so a built panel can't be left on the placeholder again (#1565).
    readonly property var panelComponents: ({"picture": pictureComponent, "diagnostics": diagnosticsComponent,
                                             "bookmarks": bookmarksComponent, "hdr": hdrComponent,
                                             "overlay_legend": legendComponent, "display_caps": displayCapsComponent,
                                             "histogram": histogramComponent, "hex": hexComponent,
                                             "syntax": syntaxComponent, "statistics": statisticsComponent,
                                             "selection_info": selectionInfoComponent,
                                             "stream_info": streamInfoComponent,
                                             "block_samples": blockSamplesComponent, "buffer": bufferComponent,
                                             "container": containerComponent, "ref_graph": refGraphComponent,
                                             "timeline": timelineComponent, "units": unitsComponent})
    // The dock panels whose work items have not landed (panel id → the QML file that will hold it): Metrics
    // (milestone M3). Their slots show the placeholder, which says so. tst_main fails once such a
    // file is in the module, so a panel that gets built can't stay here.
    readonly property var panelsNotBuilt: ({"metrics": "MetricsPanel.qml"})

    // Opens or closes the Jobs popover (toolbar indicator, Ctrl+J).
    function toggleJobs() {
        if (jobsPopover.opened)
            jobsPopover.close()
        else
            jobsPopover.open()
    }

    Actions {
        id: actions
    }

    // A second file while one is open: ask how to open it (§11.8).
    Connections {
        target: Project
        function onSecondFileRequested(path) {
            openAsDialog.path = path
            openAsDialog.open()
        }
    }

    // Drag-and-drop of files onto the window (FR-GUI-027); .ovtproj files load as projects.
    DropArea {
        objectName: "dropArea"
        anchors.fill: parent
        onDropped: drop => {
            for (const url of drop.urls)
                Project.openFile(url.toString())
        }
    }

    OpenAsDialog {
        id: openAsDialog

        parent: Overlay.overlay
        onNewWindowRequested: path => Project.launchNewWindow(path)
    }

    // Window-level shortcuts of the Keymap (§11.4.3, WI-1.466) and the dialogs they open (Go to, Preferences, Keyboard
    // map). Ctrl+J (action "view.jobs") opens the Jobs popover (§11.3.18).
    ShortcutLayer {
        actions: actions
        blocked: dialogs.anyOpen
    }

    Dialogs {
        id: dialogs

        actions: actions
        overlayParent: Overlay.overlay
        window: shell.Window.window
    }

    Connections {
        target: actions

        function onActivated(id) {
            if (id === "view.jobs")
                shell.toggleJobs()
            else if (id === "navigate.addBookmark")
                Bookmarks.addBookmark()
            else if (id === "navigate.addComment") {
                DockModel.openPanel("bookmarks")
                Bookmarks.requestComment()
            } else if (id === "navigate.nextBookmark")
                Bookmarks.nextBookmark()
            else if (id === "navigate.previousBookmark")
                Bookmarks.previousBookmark()
        }
    }

    // Top-right corner of the shell, just below the toolbar: the shell's own top edge in overlay coordinates, taken
    // when the popover opens (the shell does not know which root hosts it).
    JobsPopover {
        id: jobsPopover

        parent: Overlay.overlay
        x: parent.width - width - OvtStyle.spacing
        onAboutToShow: y = shell.mapToItem(parent, 0, 0).y + OvtStyle.spacing
    }

    // GUI-JOB-0001 (§11.7): a job that did not stop in time is detached and reported.
    Connections {
        target: JobsModel
        function onJobDetached(name) {
            DiagnosticsModel.addGui(1, "GUI-JOB-0001", "job " + name + " did not stop within 2 s; detached")
        }
    }

    // The dock areas and panels (§11.2.2, WI-1.451). Focus panel N and tab cycling come in through actions.
    // The first-run banners (§11.8) sit above the dock areas; the Welcome page is the Picture panel's content while no
    // file is open (DockWorkspace).
    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // The banner root is itself a layout, whose Layout.fillHeight defaults to true: left alone it takes a share of
        // the height from the dock workspace even while no banner shows.
        // On a short window (a phone in landscape, #1616) the banners take at most a quarter of the height and scroll
        // inside it, so the panels keep theirs; the first banner shown always fits whole.
        // §11.8 First run (#1692, rc129): the banners take at most a quarter of the shell height; the rest scrolls.
        FirstRunBanner {
            Layout.fillWidth: true
            Layout.fillHeight: false
            maximumHeight: shell.height * 0.25
        }
        CompactLayout {
            id: compactLayout

            Layout.fillWidth: true
            Layout.fillHeight: true
            active: shell.compactEnabled
            rail: shell.shortWindow
            widthDp: shell.widthDp
            actions: actions
            panelComponents: shell.panelComponents
        }
    }

    // The Reference / GOP graph panel (§11.3.11, WI-2.484); the dock binds its `index` to the active file (#1565).
    Component {
        id: refGraphComponent

        RefGraphPanel {}
    }

    // The Picture panel (§11.3.2): the Welcome page while no file is open, the decoded picture after (WI-1.405).
    Component {
        id: pictureComponent

        PicturePanel {
            shellActions: actions
            compactHeader: shell.shortWindow
            onReadoutChanged: shell.pictureReadout = readout
            onProbePreviousChanged: shell.pictureProbePrevious = probePrevious
            onProbeDeltaChanged: shell.pictureProbeDelta = probeDelta
            onProbePreviousPendingChanged: shell.pictureProbePending = probePreviousPending
            onCursorTextChanged: shell.pictureCursor = cursorText
            onZoomTextChanged: shell.pictureZoom = zoomText
        }
    }

    // The Diagnostics / Log panel (§11.3.16) is a dock panel in the Bottom area; the status bar badge toggles it.
    Component {
        id: diagnosticsComponent

        DiagnosticsPanel {}
    }

    // The Bookmarks & Comments panel (§11.3.17, WI-2.487) stores in the project and navigates through Selection.
    Component {
        id: bookmarksComponent

        BookmarksPanel {}
    }

    // The Overlay Legend (§11.3.3, WI-2.481d): the colours of the active overlay mode and the heatmap controls.
    Component {
        id: legendComponent

        LegendPanel {}
    }

    // The HDR panel (§11.3.14) and the Display Capabilities panel (§11.3.15), WI-1.462.
    Component {
        id: hdrComponent

        HdrPanel {}
    }
    Component {
        id: displayCapsComponent

        DisplayCapsPanel {}
    }

    // The Histogram panel (FR-GUI-001, FR-PLN-006, WI-1.471): code values of the visible region of the current plane.
    Component {
        id: histogramComponent

        HistogramPanel {}
    }

    // The Hex panel (§11.3.5, WI-1.458): bytes with bands, the selected field's bits, Go to and the byte search.
    Component {
        id: hexComponent

        HexPanel {
            shellActions: actions
        }
    }

    // The Syntax panel (§11.3.4, WI-1.457): the selected unit's header syntax; a click highlights the bits in Hex.
    Component {
        id: syntaxComponent

        SyntaxPanel {}
    }

    // The Timeline (§11.3.1, WI-1.455) and Unit list (§11.3.6, WI-1.459) panels, fed by the file-open chain (WI-2.490).
    Component {
        id: timelineComponent

        TimelinePanel {}
    }
    Component {
        id: unitsComponent

        UnitListPanel {}
    }

    // The Selection Info panel (§11.3.9, WI-2.482): the selected block, its extension table and motion vectors.
    Component {
        id: selectionInfoComponent

        SelectionInfoPanel {
            sampleText: shell.pictureReadout
            previousText: shell.pictureProbePrevious
            deltaText: shell.pictureProbeDelta
            previousPending: shell.pictureProbePending
        }
    }

    // The Stream Info panel (§11.3.8, WI-1.461): the summary of the open stream and its container.
    Component {
        id: streamInfoComponent

        StreamInfoPanel {}
    }

    // The Statistics panel (§11.3.12, WI-2.485): distributions over a frame, the selection or a range.
    Component {
        id: statisticsComponent

        StatisticsPanel {}
    }

    // The Block Samples panel (§11.3.10, WI-2.483): the sample grid of the selected block per stage and plane.
    Component {
        id: blockSamplesComponent

        BlockSamplesPanel {}
    }

    // The Container panel (§11.3.7, WI-1.460): the lazy box tree, the Field table and the hex links.
    Component {
        id: containerComponent

        ContainerPanel {}
    }

    // The Buffer (HRD) panel (§11.3.20, WI-4.470): the CPB fullness curve of the active stream.
    Component {
        id: bufferComponent

        BufferPanel {}
    }
}
