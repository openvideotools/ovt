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
        ToolButton { text: "Dec/Disp"; enabled: false }
        ToolSeparator {}
        ToolButton { text: "Zoom −"; enabled: false }
        ToolButton { text: "Fit"; enabled: false }
        ToolButton { text: "Zoom +"; enabled: false }
        ComboBox { model: ["YUV", "Y", "U", "V", "Gray"]; enabled: false; Layout.preferredWidth: 80; Accessible.name: "Plane" }
        ToolSeparator {}
        ComboBox { model: ["Overlay mode"]; enabled: false; Layout.preferredWidth: 120; Accessible.name: "Overlay mode" }
        ToolSeparator {}
        ComboBox { model: ["Single"]; enabled: false; Layout.preferredWidth: 84; Accessible.name: "Compare mode" }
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
