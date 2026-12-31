// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Picture panel (chapter 11 §11.3.2) in EMBEDDED mode (WI-1.456): plane selector and Stage combo in the header,
// the picture (PictureView.qml: the PictureHost item of WI-1.405, chapter 10 §10.1.2) with the panel's input over
// it, and a status strip for Dual view's status (the probe read-out and the zoom are in the status bar, §11.2.4). With no file open the panel is the Welcome page (§11.3.19).
//
// PictureController owns the ViewState and turns input into ViewState and Selection changes (gesture table
// §11.4.4); this file only routes events to it. Compare modes are CompareController's (WI-2.486); overlays (WI-2.481) come later. The
// window-scope keys (1–5 planes, + − R Ctrl+1/2/4 zoom) arrive through the shell's Actions; the same keys pressed
// while the panel has focus and no window shortcut took them (a panel built alone, as in the tests) go through the
// Keymap here.

import QtQuick
import QtQuick.Controls
import QtQuick.Window
import OvtStudio

Rectangle {
    id: panel

    objectName: "picturePanel"

    required property string panelId
    // The shell's Actions, for the Welcome page's buttons and the window-scope Picture actions; null in tests that
    // build the panel alone.
    property var shellActions: null
    // The Picture panel of the HDR monitor window (WI-1.463b): no Welcome page, the picture follows the main window.
    property bool monitor: false
    // The PictureHost item once PictureView.qml is loaded, else null.
    readonly property var host: pictureView.item ? pictureView.item.host : null
    // The picture area below the header and above the status strip: the rectangle the Android HDR sibling covers
    // (AndroidShell.qml, WI-A.400; chapter 11 §11.5.5 item 1).
    readonly property alias pictureArea: canvas
    readonly property alias controller: controller
    // The status-strip read-out of the probed sample (§11.3.2); the Selection Info probe row shows the same text.
    readonly property string readout: controller.readout
    // The pinned probe's previous-frame values and the signed difference to them (FR-PLN-004; "" when none).
    readonly property string probePrevious: controller.probePrevious
    readonly property string probeDelta: controller.probeDelta
    // The decode of frame n−1 for the pinned probe is running (WI-1.475b): Selection Info shows "decoding".
    readonly property bool probePreviousPending: host ? host.previousPending : false
    // The cursor read-out and the zoom for the status bar (§11.2.4, WI-1.474; the strip that showed them is gone).
    readonly property string cursorText: controller.cursorText
    readonly property string zoomText: panel.showsPicture ? controller.zoomText : ""
    readonly property alias compare: compare
    readonly property alias dual: dual
    readonly property alias contextMenu: contextMenu
    readonly property bool showsPicture: Project.fileCount > 0
    // A short window (AppShell.shortWindow, a phone in landscape, #1616): the header never takes a second row; the
    // compare controls scroll sideways beside the planes instead, so the frame keeps its height.
    property bool compactHeader: false
    // The Android player layout (§11.5.8, WI-A.460): the panel fills the window with no header and no status strip;
    // the player's own controls carry what they showed. The Welcome page keeps clear of the player's top bar.
    property bool bare: false
    property real welcomeTopMargin: 0
    // The player's long-press on the picture (WI-A.461): called with the luma sample under the finger; true when the
    // player took it (opened Info on a block), false to pin the probe as on the desktop. Only used while `bare`.
    property var longPressHandler: null
    // The tone-map badge (FR-HDR-007) keeps clear of the player's top bar and the system bars (#2005).
    property real badgeTopMargin: 0
    property real badgeRightMargin: 0
    // The height around the frame: the header rows, the Dual view header and the status strip (DockGroup.chromeHeight).
    readonly property real chromeHeight: header.height + dualHeader.height + statusStrip.height

    color: OvtStyle.panel
    Accessible.name: DockModel.panelTitle(panelId)

    // FR-GUI-009 (§11.3.9, #2043): a left click on the desktop Picture selects the block under it, and repeated clicks at
    // the same place go one level down. A function property so a test can stand in for the analysis.
    property var blockClicker: (x, y, repeat) => blockPicker.clickBlockAt(x, y, repeat)
    SelectionInfoModel {
        id: blockPicker

        store: AnalysisHost.store
        selection: Selection
    }

    PictureController {
        id: controller

        objectName: "pictureController"
        selection: Selection
        origin: panel.panelId
        // The H / D toggle (FR-PLN-002): code values in hex while on.
        hexValues: OverlayModes.hex
        // The nit value of the cursor read-out (WI-1.474b): VideoSurface::pick()'s nits_luminance at a luma sample.
        luminanceReader: function (x, y) { return panel.host ? panel.host.luminanceAt(x, y) : -1 }
        viewportWidth: slotA.width * canvas.dpr
        viewportHeight: slotA.height * canvas.dpr
        // [Y, U, V] code values at a luma sample, read from the frame the host shows; [] without one.
        sampleReader: function (x, y) { return panel.host ? panel.host.codeValues(x, y) : [] }
        // The same at the frame shown just before, while a probe is pinned (WI-1.475); [] when it is not kept.
        previousSampleReader: function (x, y) { return panel.host ? panel.host.previousCodeValues(x, y, Selection.displayOrder) : [] }
    }

    // Frame n−1 decoded on demand reached the host (WI-1.475b): read the previous-frame rows again.
    Connections {
        target: panel.host

        function onPreviousChanged() { controller.refreshProbeDelta() }
    }

    // The renderer's pick for the read-out arrives a frame later (WI-1.474b).
    Connections {
        target: panel.host

        function onLuminanceChanged() { controller.refreshReadout() }
    }

    // Compare modes, divider, gain, A/B swap, SelectionB and "Set as B" (WI-2.486, §11.3.2).
    CompareController {
        id: compare

        objectName: "compareController"
        selection: Selection
        diagnostics: DiagnosticsModel
        origin: panel.panelId
        Component.onCompleted: {
            if (!panel.monitor) {
                bindProject(Project)
                bindSessions(StreamSessions)
            }
        }
    }

    // Dual view (FR-GUI-021, WI-2.489): slot B's own view state, and the controller that keeps the sync set of A and B
    // equal while locked. The HDR monitor window's panel never has a second surface.
    PictureController {
        id: pictureControllerB

        objectName: "pictureControllerB"
        origin: panel.panelId + ".b"  // no Selection: B's input never moves the application's selection
    }

    DualViewController {
        id: dual

        objectName: "dualViewController"
        compare: panel.compare
        controllerA: panel.controller
        controllerB: pictureControllerB
        modesA: panel.monitor ? null : OverlayModes
        frameA: Selection.frameDisplayIndex
        Component.onCompleted: {
            if (!panel.monitor) {
                bindProject(Project)
                Project.attachDualView(dual)  // panel_state.dual (WI-2.491)
                bindSessions(StreamSessions)
            }
        }
    }

    // View ▸ Dual view reports its state to the menu check.
    Binding {
        target: panel.shellActions
        property: "dualViewActive"
        value: dual.active
        when: panel.shellActions !== null && !panel.monitor
        restoreMode: Binding.RestoreNone
    }

    // The plane and compare modes, for the toolbar's combos (WI-1.469b).
    Binding {
        target: panel.shellActions
        property: "planeMode"
        value: controller.planeMode
        when: panel.shellActions !== null && !panel.monitor
        restoreMode: Binding.RestoreNone
    }
    Binding {
        target: panel.shellActions
        property: "compareMode"
        value: compare.mode
        when: panel.shellActions !== null && !panel.monitor
        restoreMode: Binding.RestoreNone
    }
    Binding {
        target: panel.shellActions
        property: "compareAvailable"
        value: compare.hasB && !dual.active
        when: panel.shellActions !== null && !panel.monitor
        restoreMode: Binding.RestoreNone
    }

    Connections {
        target: panel.shellActions
        ignoreUnknownSignals: true

        function onActivated(id) {
            if (!panel.showsPicture)
                return
            if (id === "analysis.frame") {
                AnalysisHost.analyseFrame(Selection.frameDecodeIndex)
                return
            }
            if (!controller.handleAction(id) && !compare.handleAction(id) && !panel.monitor)
                dual.handleAction(id)
        }
    }

    // Which frame the "analysis pending" band reports on follows the Selection (WI-2.480).
    Binding {
        target: AnalysisHost.store
        property: "currentDecodeIndex"
        value: Selection.frameDecodeIndex
        when: AnalysisHost.store !== null
    }

    WelcomePage {
        anchors.fill: parent
        anchors.topMargin: panel.welcomeTopMargin
        visible: !panel.showsPicture && !panel.monitor
        actions: panel.shellActions
    }

    // ---- Header: plane selector and Stage combo (§11.3.2) ----------------------------------------------------------
    Rectangle {
        id: header

        objectName: "pictureHeader"
        // One row of controls; when the compare controls and the plane selector do not fit side by side (Side by
        // side on a narrow panel, #1468), the compare controls move to a second row instead of running under the
        // planes, and scroll sideways if that row is still too narrow for them.
        readonly property real rowHeight: OvtStyle.minHitTarget + 4
        readonly property bool stacked: !panel.compactHeader
                                        && compareRow.width + planeRow.width + 3 * OvtStyle.spacing > width

        anchors { left: parent.left; right: parent.right; top: parent.top }
        height: visible ? (stacked ? 2 * rowHeight : rowHeight) : 0
        visible: panel.showsPicture && !panel.bare
        color: OvtStyle.window

        // Compare controls (§11.3.2): the combo is the C / Shift+C cycle; the rest apply to the mode shown.
        Flickable {
            id: compareStrip

            objectName: "compareStrip"
            x: OvtStyle.spacing
            y: (header.stacked ? header.rowHeight : 0) + (header.rowHeight - height) / 2
            // Its own row when stacked; beside the planes otherwise, scrolling when it does not fit there.
            width: Math.min(compareRow.width, Math.max(0, header.width - 2 * OvtStyle.spacing
                                                       - (header.stacked ? 0 : planeRow.width + OvtStyle.spacing)))
            height: compareRow.height
            contentWidth: compareRow.width
            contentHeight: compareRow.height
            flickableDirection: Flickable.HorizontalFlick
            boundsBehavior: Flickable.StopAtBounds
            interactive: contentWidth > width
            clip: interactive

            Row {
                id: compareRow

                objectName: "compareControls"
                spacing: OvtStyle.spacing

                ComboBox {
                    popup.palette: OvtStyle.popupPalette
                    objectName: "compareCombo"
                    enabled: compare.enabled && compare.hasB
                    implicitHeight: OvtStyle.minHitTarget
                    focusPolicy: Qt.NoFocus
                    model: compare.modeNames
                    currentIndex: compare.mode
                    Accessible.name: qsTr("Compare mode")
                    onActivated: function (index) { compare.mode = index }
                }
                Button {
                    objectName: "compareSetAsB"
                    text: qsTr("Set as B")
                    enabled: compare.enabled && panel.host !== null && panel.host.hasPicture
                    focusPolicy: Qt.NoFocus
                    implicitHeight: OvtStyle.minHitTarget
                    ToolTip.visible: hovered && Platform.hasHover  // no hover on touch (§11.4.4)
                    ToolTip.text: qsTr("Snapshot the picture shown as slot B (the Picture menu's Set as B from memory)")
                    onClicked: compare.setAsBFromMemory()
                }
                Button {
                    objectName: "compareSwap"
                    text: qsTr("Swap A/B")
                    visible: compare.hasB
                    enabled: compare.enabled
                    focusPolicy: Qt.NoFocus
                    implicitHeight: OvtStyle.minHitTarget
                    ToolTip.visible: hovered && Platform.hasHover  // no hover on touch (§11.4.4)
                    ToolTip.text: qsTr("Swap A and B (X)")
                    onClicked: compare.swapAB()
                }
                Slider {
                    objectName: "compareAlpha"
                    visible: compare.mode === CompareController.Overlay
                    width: 100
                    from: 0
                    to: 1
                    value: compare.overlayAlpha
                    focusPolicy: Qt.NoFocus
                    Accessible.name: qsTr("Overlay alpha")
                    onMoved: compare.overlayAlpha = value
                }
                ComboBox {
                    popup.palette: OvtStyle.popupPalette
                    objectName: "compareGain"
                    visible: compare.mode === CompareController.Difference
                    implicitHeight: OvtStyle.minHitTarget
                    focusPolicy: Qt.NoFocus
                    model: ["1", "2", "4", "8", "16", "32"]
                    currentIndex: Math.round(Math.log(Math.max(1, compare.diffGain)) / Math.LN2)
                    Accessible.name: qsTr("Difference gain")
                    onActivated: function (index) { compare.diffGain = Math.pow(2, index) }
                }
                Button {
                    objectName: "compareFalseColour"
                    visible: compare.mode === CompareController.Difference
                    text: qsTr("False colour")
                    checkable: true
                    checked: compare.diffFalseColour
                    focusPolicy: Qt.NoFocus
                    implicitHeight: OvtStyle.minHitTarget
                    onClicked: compare.diffFalseColour = checked
                }
                Button {
                    objectName: "compareFindMismatch"
                    visible: compare.hasB
                    text: compare.finding ? qsTr("Cancel") : qsTr("Find first mismatch")
                    focusPolicy: Qt.NoFocus
                    implicitHeight: OvtStyle.minHitTarget
                    onClicked: compare.finding ? compare.cancelFirstMismatch() : compare.findFirstMismatch()
                }
                Label {
                    objectName: "compareStatus"
                    anchors.verticalCenter: parent.verticalCenter
                    text: compare.findStatus
                    color: OvtStyle.textMuted
                    elide: Text.ElideRight
                    width: Math.min(implicitWidth, 260)
                }
            }
        }

        Row {
            id: planeRow

            anchors { right: parent.right; rightMargin: OvtStyle.spacing }
            y: (header.rowHeight - height) / 2
            spacing: OvtStyle.spacing

            Row {
                objectName: "planeSelector"
                spacing: 0

                Repeater {
                    model: ["YUV", "Y", "U", "V", "Gray"]

                    delegate: Button {
                        required property string modelData
                        required property int index

                        objectName: "plane_" + modelData
                        text: modelData
                        checkable: true
                        checked: controller.planeMode === index
                        flat: !checked
                        focusPolicy: Qt.NoFocus
                        implicitHeight: OvtStyle.minHitTarget
                        implicitWidth: Math.max(OvtStyle.minHitTarget, implicitContentWidth + 12)
                        ToolTip.visible: hovered && Platform.hasHover  // no hover on touch (§11.4.4)
                        ToolTip.text: qsTr("Plane %1 (%2)").arg(modelData).arg(index + 1)
                        onClicked: controller.planeMode = index
                    }
                }
            }

            ComboBox {
                popup.palette: OvtStyle.popupPalette
                objectName: "stageCombo"
                visible: controller.stageAvailable
                implicitHeight: OvtStyle.minHitTarget
                focusPolicy: Qt.NoFocus
                model: [qsTr("Stage: Recon"), qsTr("Stage: Prediction"), qsTr("Stage: Residual"),
                        qsTr("Stage: Pre-deblock"), qsTr("Stage: Pre-SAO/CDEF"), qsTr("Stage: Pre-LR")]
                currentIndex: controller.stage
                onActivated: function (index) { controller.stage = index }
            }
        }
    }

    // ---- Dual view header: the padlock row and both values of every unlocked property (§11.3.2) --------------------
    Rectangle {
        id: dualHeader

        objectName: "dualHeader"
        anchors { left: parent.left; right: parent.right; top: header.bottom }
        height: visible ? OvtStyle.minHitTarget + 4 : 0
        visible: panel.showsPicture && dual.active && !panel.bare
        color: OvtStyle.window

        SyncLockRow {
            id: lockRow

            anchors { left: parent.left; leftMargin: OvtStyle.spacing; verticalCenter: parent.verticalCenter }
            dual: panel.dual
        }
        // The overlay mode of each surface (F1..F12): with the overlay lock on a change on either side writes both.
        Row {
            id: overlayRow

            anchors { right: parent.right; rightMargin: OvtStyle.spacing; verticalCenter: parent.verticalCenter }
            spacing: OvtStyle.spacing

            Repeater {
                model: [{side: "A", modes: OverlayModes}, {side: "B", modes: dual.modesB}]

                delegate: ComboBox {
                    popup.palette: OvtStyle.popupPalette
                    required property var modelData

                    objectName: "dualOverlay" + modelData.side
                    implicitHeight: OvtStyle.minHitTarget
                    focusPolicy: Qt.NoFocus
                    model: Array.from({length: 12}, (_, i) => modelData.side + ": F" + (i + 1) + " " + modelData.modes.modeText(i + 1))
                    currentIndex: modelData.modes.mode - 1
                    Accessible.name: qsTr("Overlay mode of surface %1").arg(modelData.side)
                    onActivated: function (index) {
                        if (modelData.side === "A")
                            dual.setOverlayA(index + 1)
                        else
                            dual.setOverlayB(index + 1)
                    }
                }
            }
        }
    }

    // ---- Canvas: the picture and its input ---------------------------------------------------------------------------
    Item {
        id: canvas

        objectName: "pictureCanvas"
        // Device pixels per item pixel: the controller works in the host's (device) pixels.
        readonly property real dpr: Screen.devicePixelRatio > 0 ? Screen.devicePixelRatio : 1

        anchors { left: parent.left; right: parent.right; top: dualHeader.bottom; bottom: statusStrip.top }
        visible: panel.showsPicture
        clip: true

        // Slot A: the whole canvas, or its first half in Dual view (A left / top, B right / bottom).
        Item {
            id: slotA

            objectName: "dualSlotA"
            width: dual.active && !dual.vertical ? Math.floor(parent.width / 2) : parent.width
            height: dual.active && dual.vertical ? Math.floor(parent.height / 2) : parent.height
        }

        Loader {
            id: slotBLoader

            objectName: "dualSlotBLoader"
            x: dual.vertical ? 0 : slotA.width + 1
            y: dual.vertical ? slotA.height + 1 : 0
            width: dual.vertical ? parent.width : parent.width - slotA.width - 1
            height: dual.vertical ? parent.height - slotA.height - 1 : parent.height
            active: dual.active && Platform.pictureHostAvailable && panel.showsPicture && !panel.monitor
            visible: active
            source: "DualViewPanel.qml"
            onLoaded: item.dual = panel.dual
        }

        Loader {
            id: pictureView

            objectName: "pictureViewLoader"
            anchors.fill: slotA
            active: Platform.pictureHostAvailable && panel.showsPicture
            visible: active
            source: "PictureView.qml"
            onLoaded: {
                item.monitor = panel.monitor
                item.controller = controller
                item.compare = compare
                item.badgeTopMargin = Qt.binding(() => panel.badgeTopMargin)
                item.badgeRightMargin = Qt.binding(() => panel.badgeRightMargin)
            }
        }

        // Split compare: the divider (drag it) and a track along the top / left edge that jumps it to the pointer.
        // The picture region is device pixels (dpr); the controller takes the position as a fraction of the item.
        Item {
            id: splitDivider

            objectName: "compareDivider"
            readonly property bool vertical: compare.splitAxis === 0
            anchors.fill: parent
            z: 10  // above the picture's input area, which is declared later
            visible: compare.kind === 2 && compare.hasB && compare.enabled

            Rectangle {
                objectName: "compareDividerLine"
                color: "#1E88E5"
                x: splitDivider.vertical ? compare.splitPosition * splitDivider.width - 1 : 0
                y: splitDivider.vertical ? 0 : compare.splitPosition * splitDivider.height - 1
                width: splitDivider.vertical ? 2 : splitDivider.width
                height: splitDivider.vertical ? splitDivider.height : 2

                MouseArea {
                    anchors.fill: parent
                    // 12 dip hit area with a mouse, 48 dip on touch (§11.5.4)
                    anchors.margins: -Math.max(6, (OvtStyle.minHitTarget - 2) / 2)
                    cursorShape: splitDivider.vertical ? Qt.SplitHCursor : Qt.SplitVCursor
                    onPositionChanged: function (mouse) {
                        if (!pressed)
                            return
                        const p = mapToItem(splitDivider, mouse.x, mouse.y)
                        compare.dragDivider(splitDivider.vertical ? p.x : p.y,
                                            splitDivider.vertical ? splitDivider.width : splitDivider.height)
                    }
                }
            }
            Label {
                text: "A"
                color: "#1E88E5"
                font.bold: true
                x: splitDivider.vertical ? Math.max(0, compare.splitPosition * splitDivider.width - width - 6) : 6
                y: splitDivider.vertical ? 16 : Math.max(0, compare.splitPosition * splitDivider.height - height - 6)
            }
            Label {
                text: "B"
                color: "#FB8C00"
                font.bold: true
                x: splitDivider.vertical ? compare.splitPosition * splitDivider.width + 6 : 6
                y: splitDivider.vertical ? 16 : compare.splitPosition * splitDivider.height + 6
            }
            MouseArea {
                objectName: "compareDividerTrack"
                x: 0
                y: 0
                readonly property real thickness: Math.max(14, OvtStyle.minHitTarget)
                width: splitDivider.vertical ? splitDivider.width : thickness
                height: splitDivider.vertical ? thickness : splitDivider.height
                cursorShape: splitDivider.vertical ? Qt.SplitHCursor : Qt.SplitVCursor
                function move(mouse) {
                    compare.dragDivider(splitDivider.vertical ? mouse.x : mouse.y,
                                        splitDivider.vertical ? splitDivider.width : splitDivider.height)
                }
                onPressed: function (mouse) { move(mouse) }
                onPositionChanged: function (mouse) { if (pressed) move(mouse) }
            }
        }

        // SelectionB is empty (a manual offset or a shorter B puts it outside B): "no frame" in place of B (§11.4.1).
        Label {
            objectName: "compareNoFrameB"
            anchors { horizontalCenter: parent.horizontalCenter; bottom: parent.bottom; bottomMargin: OvtStyle.spacing }
            visible: compare.kind !== 0 && compare.bEmpty
            text: qsTr("B: no frame")
            color: "#FB8C00"
        }

        // Block data is missing for the frame shown (§11.3.2 States): "press A", a ring or progress while it runs.
        AnalysisPendingBand {
            id: analysisBand

            anchors { left: parent.left; right: parent.right; top: parent.top }
            z: 20
            store: AnalysisHost.store
        }

        EmptyState {
            anchors.fill: parent
            visible: !Platform.pictureHostAvailable
            text: qsTr("This build cannot show pictures: it needs Qt 6.7 or later and the renderer.")
        }

        // The gesture table of §11.4.4 for the mouse; the touch column is TouchHandlers below (WI-A.453).
        MouseArea {
            id: input

            objectName: "pictureInput"
            property bool spaceHeld: false
            property int mode: 0  // 0 none, 1 pan, 2 rectangle, 3 click (no drag yet)
            property point pressAt
            // The pan when the left button went down, for takeBackOneFingerPan().
            property point panAtPress
            // The device position of the last block click: another click within 2 device px is a repeat (§11.3.9).
            property point lastClick: Qt.point(-100, -100)

            anchors.fill: slotA
            acceptedButtons: Qt.LeftButton | Qt.MiddleButton | Qt.RightButton
            hoverEnabled: true
            focus: true
            activeFocusOnTab: true
            cursorShape: mode === 1 ? Qt.ClosedHandCursor : (spaceHeld ? Qt.OpenHandCursor : Qt.CrossCursor)
            Accessible.role: Accessible.Graphic
            Accessible.name: qsTr("Picture")
            // For the device run of test_desktop_idioms.py (logcat tag `qml`, debug builds only): the tap that gives
            // the picture the keys, and where to tap. On Android the Qt view fills the screen (insets go to
            // AndroidShell), so the rect in scene dp times the pixel ratio is the rect in screen pixels; the script
            // taps its centre.
            onActiveFocusChanged: if (activeFocus && Platform.isDebugBuild) console.log("OVT: idiom picture focused")
            onWidthChanged: idiomRect.restart()
            onHeightChanged: idiomRect.restart()
            onVisibleChanged: idiomRect.restart()
            Component.onCompleted: idiomRect.restart()

            Connections {
                target: panel

                function onXChanged() { idiomRect.restart() }
                function onYChanged() { idiomRect.restart() }
            }
            // Again whenever the app comes to the front (`am start` of a running app lays nothing out), so a line
            // that an earlier `logcat -c` removed is written again.
            Connections {
                target: Qt.application

                function onStateChanged() {
                    if (Qt.application.state === Qt.ApplicationActive)
                        idiomRect.restart()
                }
            }

            Timer {
                id: idiomRect

                interval: 500
                onTriggered: {
                    if (Qt.platform.os !== "android" || !Platform.isDebugBuild || panel.monitor || !input.visible
                            || input.width <= 0)
                        return
                    const r = input.mapToItem(null, 0, 0, input.width, input.height)
                    const dpr = Screen.devicePixelRatio > 0 ? Screen.devicePixelRatio : 1
                    console.log("OVT: idiom picture rect px=" + [r.x, r.y, r.width, r.height].map(function (v) {
                        return Math.round(v * dpr)
                    }).join(","))
                }
            }

            function toDevice(v) { return v * canvas.dpr }

            // FR-GUI-009: the block under a click. A click of the same spot (± 2 device px) goes one level down.
            function clickBlock(dx, dy) {
                const sample = controller.pick(dx, dy)
                if (sample.x < 0)
                    return
                const repeat = Math.abs(dx - lastClick.x) <= 2 && Math.abs(dy - lastClick.y) <= 2
                lastClick = Qt.point(dx, dy)
                panel.blockClicker(sample.x, sample.y, repeat)
            }

            // A second finger landed: the first finger's press is part of a pinch or a two-finger drag. The one-finger
            // pan it started is undone, or the pinch keeps that shift and magnifies it, and the point under the
            // centroid moves (§11.4.4 AT1, #1522). The zoom has not changed yet: the pinch starts after its threshold.
            function takeBackOneFingerPan() {
                if (mode === 1) {
                    controller.endPan()
                    controller.panBy((controller.panX - panAtPress.x) * controller.zoom,
                                     (controller.panY - panAtPress.y) * controller.zoom)
                }
                if (mode === 1 || mode === 3)
                    mode = 0
            }

            onPressed: function (mouse) {
                forceActiveFocus()
                pressAt = Qt.point(mouse.x, mouse.y)
                if (!controller.hasPicture) {
                    mode = 0
                } else if (mouse.button === Qt.MiddleButton
                           || (mouse.button === Qt.LeftButton && spaceHeld)) {
                    mode = 1
                    controller.beginPan(toDevice(mouse.x), toDevice(mouse.y))
                } else if (mouse.button === Qt.LeftButton && (mouse.modifiers & Qt.ShiftModifier)) {
                    mode = 2
                    controller.beginRect(toDevice(mouse.x), toDevice(mouse.y))
                } else if (mouse.button === Qt.LeftButton && (mouse.modifiers & Qt.ControlModifier)) {
                    mode = 0
                    controller.toggleProbe(toDevice(mouse.x), toDevice(mouse.y))
                } else if (mouse.button === Qt.LeftButton) {
                    // A left drag on an empty area pans; a click selects a block once FrameAnalysis overlays exist.
                    mode = 3
                    panAtPress = Qt.point(controller.panX, controller.panY)
                } else if (mouse.button === Qt.RightButton) {
                    mode = 0
                    panel.openContextMenu(mouse.x, mouse.y)  // §11.4.4: right-click = context menu
                } else {
                    mode = 0
                }
            }
            onPositionChanged: function (mouse) {
                controller.hoverAt(toDevice(mouse.x), toDevice(mouse.y))
                if (mode === 3 && !touchGestures.multiTouch
                        && (Math.abs(mouse.x - pressAt.x) + Math.abs(mouse.y - pressAt.y)) >= 3) {
                    mode = 1
                    controller.beginPan(toDevice(pressAt.x), toDevice(pressAt.y))
                }
                if (mode === 1)
                    controller.movePan(toDevice(mouse.x), toDevice(mouse.y))
                else if (mode === 2)
                    controller.moveRect(toDevice(mouse.x), toDevice(mouse.y))
            }
            onReleased: function (mouse) {
                if (mode === 3 && mouse.button === Qt.LeftButton && !panel.bare && !touchGestures.partOfMultiTouch())
                    clickBlock(toDevice(mouse.x), toDevice(mouse.y))  // no drag happened: a click
                if (mode === 1)
                    controller.endPan()
                else if (mode === 2)
                    controller.endRect()
                mode = 0
            }
            onCanceled: {
                controller.endPan()
                controller.escape()
                mode = 0
            }
            onExited: controller.leave()
            onDoubleClicked: function (mouse) {
                if (touchGestures.partOfMultiTouch()) {
                    if (Platform.isDebugBuild)
                        console.log("OVT: picture double-click after a two-finger gesture ignored")
                    return
                }
                if (!(mouse.modifiers & (Qt.ControlModifier | Qt.ShiftModifier)))
                    controller.fitToView()
            }
            onWheel: function (wheel) {
                controller.wheel(toDevice(wheel.x), toDevice(wheel.y), wheel.angleDelta.y)
                wheel.accepted = true
            }

            // The menu key and Shift+F10 open the same menu at the probe (keyboard parity, §11.5.3).
            Keys.onMenuPressed: panel.openContextMenuAtProbe()
            Keys.onPressed: function (event) {
                if (event.key === Qt.Key_F10 && (event.modifiers & Qt.ShiftModifier)) {
                    panel.openContextMenuAtProbe()
                    event.accepted = true
                    return
                }
                if (event.key === Qt.Key_Space && !event.isAutoRepeat) {
                    spaceHeld = true
                    event.accepted = true
                    return
                }
                const windowActions = ["view.plane.yuv", "view.plane.y", "view.plane.u", "view.plane.v",
                                       "view.plane.gray", "view.zoom.in", "view.zoom.out", "view.zoom.fit",
                                       "view.zoom.100", "view.zoom.200", "view.zoom.400"]
                for (const id of windowActions) {
                    if (Keymap.matches("action." + id, event.key, event.modifiers)) {
                        event.accepted = controller.handleAction(id)
                        return
                    }
                }
                const compareActions = ["compare.nextMode", "compare.previousMode", "compare.swap",
                                        "compare.gainDown", "compare.gainUp", "compare.falseColour"]
                for (const id of compareActions) {
                    if (Keymap.matches("action." + id, event.key, event.modifiers)) {
                        event.accepted = compare.handleAction(id)
                        return
                    }
                }
                const moves = {"picture.probeLeft": [-1, 0], "picture.probeRight": [1, 0],
                               "picture.probeUp": [0, -1], "picture.probeDown": [0, 1]}
                for (const id in moves) {
                    if (Keymap.matches("action." + id, event.key, event.modifiers)) {
                        controller.moveProbe(moves[id][0], moves[id][1])
                        event.accepted = true
                        return
                    }
                }
                if (Keymap.matches("action.focus.escape", event.key, event.modifiers))
                    event.accepted = controller.escape()
            }
            Keys.onReleased: function (event) {
                if (event.key === Qt.Key_Space && !event.isAutoRepeat) {
                    spaceHeld = false
                    event.accepted = true
                }
            }
        }

        // Touch column of §11.4.4. Pinch = wheel (centroid = cursor), two-finger drag always pans, long-press (600 ms) =
        // Ctrl+click (pin the probe; on a block it will be the right-click, see the menu), two-finger tap = right-click.
        // One-finger drag, tap and double-tap reach `input` as the synthesized mouse events and need nothing here.
        TouchHandlers {
            id: touchGestures

            objectName: "pictureTouch"
            anchors.fill: slotA
            gesturesEnabled: controller.hasPicture
            onMultiTouchChanged: if (multiTouch) input.takeBackOneFingerPan()
            onPinchZoom: function (factor, x, y) { controller.zoomAbout(controller.zoom * factor, input.toDevice(x), input.toDevice(y)) }
            onPinchPan: function (dx, dy) { controller.panBy(input.toDevice(dx), input.toDevice(dy)) }
            onLongPressed: function (x, y) {
                if (panel.bare && panel.longPressHandler !== null) {
                    const sample = controller.pick(input.toDevice(x), input.toDevice(y))
                    if (sample.x >= 0 && panel.longPressHandler(sample.x, sample.y))
                        return
                }
                controller.toggleProbe(input.toDevice(x), input.toDevice(y))
            }
            onTwoFingerTapped: function (x, y) { panel.openContextMenu(x, y) }
        }
    }

    // ---- Touch and context menu (§11.4.4 touch column, §11.5.3; WI-A.453) -------------------------------------------
    // The mouse path above and these handlers end in the same controller calls.
    function openContextMenu(x, y) {
        if (!controller.hasPicture)
            return
        contextMenu.pointer = Qt.point(x, y)
        contextMenu.popup(canvas, x, y)
    }
    function openContextMenuAtProbe() {
        const p = controller.hasPicture && controller.probe.x >= 0 ? controller.devicePoint(controller.probe.x + 0.5,
                                                                                            controller.probe.y + 0.5)
                                                                    : Qt.point(canvas.width * canvas.dpr / 2,
                                                                               canvas.height * canvas.dpr / 2)
        openContextMenu(p.x / canvas.dpr, p.y / canvas.dpr)
    }

    Menu {
        id: contextMenu

        palette: OvtStyle.popupPalette

        objectName: "pictureContextMenu"
        property point pointer

        // Its entries are touch targets (28 dp on the Pixel Fold before, WI-A.453b).
        // For the device record of test_desktop_idioms.py (logcat tag `qml`, debug builds only): which route opened
        // the menu.
        onOpened: if (Platform.isDebugBuild) console.log("OVT: idiom pictureContextMenu opened")

        MenuItem {
            implicitHeight: OvtStyle.hitHeight(this)
            objectName: "pictureMenuProbe"
            text: qsTr("Pin pixel probe here")
            onTriggered: controller.toggleProbe(contextMenu.pointer.x * canvas.dpr, contextMenu.pointer.y * canvas.dpr)
        }
        MenuItem {
            implicitHeight: OvtStyle.hitHeight(this)
            objectName: "pictureMenuFit"
            text: qsTr("Fit to window")
            onTriggered: controller.fitToView()
        }
        MenuItem {
            implicitHeight: OvtStyle.hitHeight(this)
            objectName: "pictureMenuActualSize"
            text: qsTr("Actual size (100 %)")
            onTriggered: controller.zoomTo(1)
        }
        MenuItem {
            implicitHeight: OvtStyle.hitHeight(this)
            objectName: "pictureMenuCopyCommand"
            text: qsTr("Copy as command")
            visible: CommandBuilder.available
            enabled: CommandBuilder.available
            onTriggered: CommandBuilder.copyCommand(panel.panelId, "analyze")
        }
        MenuSeparator {}
        // Block under the pointer: needs FrameAnalysis overlays (WI-2.436) to know what a block is.
        // §11.4.4 / §11.5.3 (rc63): "Details" is present but disabled until block hit-testing exists; long-press pins the probe.
        MenuItem {
            implicitHeight: OvtStyle.hitHeight(this)
            objectName: "pictureMenuDetails"
            text: qsTr("Details")
            enabled: false
        }
    }

    // ---- Status strip: Dual view's status only (§11.3.2) ---------------------------------------------------------------
    // The probe read-out and the zoom moved to the status bar (WI-1.474); the strip stays for Dual view's status.
    Rectangle {
        id: statusStrip

        objectName: "pictureStatusStrip"
        anchors { left: parent.left; right: parent.right; bottom: parent.bottom }
        height: visible ? dualLabel.implicitHeight + 6 : 0
        visible: panel.showsPicture && dual.active && !panel.bare
        color: OvtStyle.window

        // Dual view's status ("overlay A F3 / B F5", the lock summary): the header has no room left for it.
        Label {
            id: dualLabel

            objectName: "dualStatus"
            anchors { left: parent.left; leftMargin: OvtStyle.spacing; right: parent.right
                      rightMargin: OvtStyle.spacing; verticalCenter: parent.verticalCenter }
            visible: dual.active
            horizontalAlignment: Text.AlignLeft
            text: dual.statusText
            color: OvtStyle.textMuted
            elide: Text.ElideRight
            font.pixelSize: OvtStyle.fontSize - 1
            font.family: "monospace"
        }
    }

    // Copy as JSON (Ctrl+Shift+C, WI-2.488c): the shown frame's `FrameInfo` plus the view (zoom, readout under the
    // cursor, the selection).
    function copyJson() {
        const index = StreamSessions.activeIndex
        if (!showsPicture || !index || index.frameCount <= 0)
            return false
        return CopyAsJson.copyRecord(panelId, index.frameJson(Selection.frameDecodeIndex),
                                     {"zoom": zoomText, "readout": readout, "cursor": cursorText,
                                      "selection": Selection.asMap()})
    }
}
