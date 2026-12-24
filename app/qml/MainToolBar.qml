// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The toolbar of the main window (chapter 11 §11.2.4; WI-1.450). Factored out of Main.qml by WI-A.450 so that the
// desktop ApplicationWindow and the Android Item root (AndroidShell.qml) show the same toolbar.

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

ToolBar {
    id: toolBar

    // The zoom, plane, overlay and compare controls trigger the same `actions` as the menus and keys and show its state
    // (WI-1.469b); without them (Android until WI-A.453c) those controls stay off.
    readonly property bool hasFile: Project.fileCount > 0

    function fire(id) {
        if (actions)
            actions.trigger(id)
    }

    // The Jobs indicator was clicked: the shell opens or closes the Jobs popover.
    signal jobsClicked()
    // The shell's Actions (Main.qml); null on Android, where the Open buttons wait for WI-A.453c.
    property var actions: null

    objectName: "toolBar"
    Accessible.name: "Toolbar"

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: OvtStyle.spacing
        anchors.rightMargin: OvtStyle.spacing
        spacing: 2

        // Left to right as in §11.2.4; each control is disabled until its work item lands.
        // Open and Open Reference trigger File ▸ Open… and Open Reference… (WI-1.454c); on Android they stay disabled
        // until WI-A.453c (no `actions` there, and the actions are not enabled on Android).
        ToolButton {
            objectName: "toolbarOpen"
            text: "Open"
            enabled: toolBar.actions !== null && toolBar.actions.isEnabled("file.open")
            onClicked: toolBar.actions.trigger("file.open")
        }
        ToolButton {
            objectName: "toolbarOpenReference"
            text: "Open Reference"
            enabled: toolBar.actions !== null && toolBar.actions.isEnabled("file.openReference")
            onClicked: toolBar.actions.trigger("file.openReference")
        }
        ToolSeparator {}
        // Play/Pause (WI-1.470): plays the active file at 1×; lit while playing.
        ToolButton {
            objectName: "playPauseButton"
            text: Playback.playing ? "Pause" : "Play"
            checkable: true
            checked: Playback.playing
            enabled: Playback.available
            Layout.preferredWidth: 64  // "Play" and "Pause" take the same room, so the bar does not shift
            Accessible.name: "Play/Pause"
            onClicked: Playback.toggle()
        }
        // Step ◁ / ▷ and the frame box (WI-1.469): one frame in the current order, like ← / →; the box shows the
        // selected frame's position in that order (0-based, SPEC-ASSUMPTION(#1368)) and goes to the one typed.
        ToolButton {
            objectName: "stepBackButton"
            text: "Step ◁"
            enabled: FrameNavigator.canStepBack
            Accessible.name: "Step back"
            onClicked: FrameNavigator.navigate("navigate.previous")
        }
        ToolButton {
            objectName: "stepForwardButton"
            text: "Step ▷"
            enabled: FrameNavigator.canStepForward
            Accessible.name: "Step forward"
            onClicked: FrameNavigator.navigate("navigate.next")
        }
        SpinBox {
            objectName: "frameSpinBox"
            enabled: FrameNavigator.available
            editable: true
            from: 0
            to: Math.max(0, FrameNavigator.frameCount - 1)
            value: Math.max(0, FrameNavigator.position)
            Layout.preferredWidth: 84
            Accessible.name: "Frame"
            onValueModified: FrameNavigator.goToPosition(value)
        }
        // Decode / display order (FR-GUI-005): lit in display order; the O key, View ▸ Order and the Timeline's
        // combo drive the same order.
        ToolButton {
            objectName: "orderButton"
            text: "Dec/Disp"
            checkable: true
            checked: FrameNavigator.displayOrder
            enabled: FrameNavigator.available
            Accessible.name: "Decode or display order"
            Accessible.description: FrameNavigator.displayOrder ? "Display order" : "Decode order"
            onClicked: {
                FrameNavigator.toggleOrder()
                checked = Qt.binding(() => FrameNavigator.displayOrder)  // the click toggled it; the order decides
            }
        }
        ToolSeparator {}
        ToolButton { objectName: "zoomOutButton"; text: "−"; Accessible.name: "Zoom out"; enabled: toolBar.hasFile && toolBar.actions !== null; onClicked: toolBar.fire("view.zoom.out") }
        ToolButton { objectName: "zoomFitButton"; text: "Fit"; enabled: toolBar.hasFile && toolBar.actions !== null; onClicked: toolBar.fire("view.zoom.fit") }
        ToolButton { objectName: "zoomInButton"; text: "+"; Accessible.name: "Zoom in"; enabled: toolBar.hasFile && toolBar.actions !== null; onClicked: toolBar.fire("view.zoom.in") }
        ComboBox {
            objectName: "planeCombo"
            model: ["YUV", "Y", "U", "V", "Gray"]
            readonly property var ids: ["view.plane.yuv", "view.plane.y", "view.plane.u", "view.plane.v", "view.plane.gray"]
            enabled: toolBar.hasFile && toolBar.actions !== null
            currentIndex: toolBar.actions ? toolBar.actions.planeMode : 0
            Layout.preferredWidth: 72
            Accessible.name: "Plane"
            onActivated: index => {
                toolBar.fire(ids[index])
                currentIndex = Qt.binding(() => toolBar.actions ? toolBar.actions.planeMode : 0)
            }
        }
        ToolSeparator {}
        // F1–F12 (§11.4.2); a mode the plugin cannot serve is listed as n/a and does nothing.
        ComboBox {
            objectName: "overlayModeCombo"
            model: {
                const names = []
                // OverlayModes.mode is read so that the names are rebuilt with its `changed`, which also reports the plugin's
                // available modes (modeText() itself notifies nothing).
                for (let k = 1; k <= 12 && OverlayModes.mode >= 1; ++k)
                    names.push("F" + k + " " + OverlayModes.modeText(k))
                return names
            }
            enabled: toolBar.hasFile && toolBar.actions !== null
            currentIndex: OverlayModes.mode - 1
            Layout.preferredWidth: 130
            Accessible.name: "Overlay mode"
            onActivated: index => {
                toolBar.fire("overlays.mode.f" + (index + 1))
                currentIndex = Qt.binding(() => OverlayModes.mode - 1)
            }
        }
        ToolSeparator {}
        ComboBox {
            objectName: "toolbarCompareCombo"
            model: ["Single", "Side by side", "Split vertical", "Split horizontal", "Overlay", "Difference", "Flicker"]
            readonly property var ids: ["compare.single", "compare.sideBySide", "compare.splitVertical",
                                        "compare.splitHorizontal", "compare.overlay", "compare.difference",
                                        "compare.flicker"]
            enabled: toolBar.hasFile && toolBar.actions !== null
            currentIndex: toolBar.actions ? toolBar.actions.compareMode : 0
            Layout.preferredWidth: 110
            Accessible.name: "Compare mode"
            onActivated: index => {
                toolBar.fire(ids[index])
                currentIndex = Qt.binding(() => toolBar.actions ? toolBar.actions.compareMode : 0)
            }
        }
        ToolSeparator {}
        // Lit while the picture is in NATIVE (HDR) mode; disabled with the reason on an SDR display (§11.2.4, WI-1.463).
        Item {
            implicitWidth: hdrOutputButton.implicitWidth
            implicitHeight: hdrOutputButton.implicitHeight
            ToolButton {
                id: hdrOutputButton

                objectName: "hdrOutputButton"
                text: "HDR output"
                readonly property bool lit: DisplayCaps.outputEncoding !== "" && DisplayCaps.outputEncoding !== "Srgb8"

                checkable: true
                checked: lit
                enabled: DisplayCaps.hdrCapable
                onClicked: {
                    HdrView.hdrOutput = !HdrView.hdrOutput
                    checked = Qt.binding(() => hdrOutputButton.lit)  // the click toggled it; NATIVE mode decides
                }
                Accessible.description: hdrOutputHover.toolTipText
            }
            // A disabled button gets no hover, so the tooltip hangs on its parent.
            HoverHandler {
                id: hdrOutputHover

                readonly property string toolTipText: DisplayCaps.hdrCapable ? qsTr("HDR output (Ctrl+H)")
                                                                             : DisplayCaps.reason
            }
            ToolTip.visible: hdrOutputHover.hovered
            ToolTip.text: hdrOutputHover.toolTipText
        }
        Item { Layout.fillWidth: true }
        ToolButton {
            objectName: "jobsButton"
            text: JobsModel.activeCount > 0 ? "Jobs (" + JobsModel.activeCount + ")" : "Jobs"
            Accessible.name: "Jobs"
            onClicked: toolBar.jobsClicked()
        }
    }
}
