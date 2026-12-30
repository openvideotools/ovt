// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The player layout's bottom controls (chapter 11 §11.5.8 item 3, WI-A.460b): the timeline strip (the Timeline chart
// of §11.3.1 at strip height; a tap or drag on it selects a frame, FR-AND-008) and the transport row: frame counter,
// previous key frame, previous frame, play/pause, next frame, next key frame and the overlay-mode chip, which opens the
// Layers sheet. The buttons run the Navigate actions, so they step exactly as the menu and the keys do. Plain Items
// only (§11.5.5 item 3): the Timeline panel's hover tooltip is not carried over.

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Shapes
import OvtStudio

Item {
    id: transport

    property var actions: null
    // The Layers sheet's opener, null until WI-A.462.
    property var openLayers: null
    // Called on every use, so that the player's 3 s start again.
    property var poke: function () {}
    readonly property alias chart: chart
    // The active file's index; a test may set another.
    property var index: StreamSessions.activeIndex

    implicitHeight: 104

    // A transport button: glyphs drawn as shapes (Android's fonts lack the media symbols, #1863), 48 dp targets.
    // `glyph`: "play", "pause", "step" (a bar and a triangle) or "key" (a bar and two triangles); `back` mirrors it.
    component TransportButton: ToolButton {
        id: button

        property string actionId: ""
        property string glyph: "step"
        property bool back: false
        objectName: "playerTransport." + actionId
        implicitWidth: 48
        implicitHeight: 48
        enabled: transport.actions !== null && transport.actions.isEnabled(actionId)
        onClicked: {
            transport.actions.trigger(actionId)
            transport.poke()
        }
        contentItem: Item {
            Shape {
                anchors.centerIn: parent
                width: 20
                height: 16
                opacity: button.enabled ? 1 : 0.4
                transform: Scale { origin.x: 10; xScale: button.back ? -1 : 1 }
                ShapePath {
                    strokeWidth: 0
                    strokeColor: "transparent"
                    fillColor: "#ffffff"
                    PathSvg {
                        path: button.glyph === "play" ? "M 4 0 L 18 8 L 4 16 Z"
                              : button.glyph === "pause" ? "M 4 0 L 8 0 L 8 16 L 4 16 Z M 12 0 L 16 0 L 16 16 L 12 16 Z"
                              : button.glyph === "key" ? "M 0 0 L 8 8 L 0 16 Z M 8 0 L 16 8 L 8 16 Z M 17 0 L 20 0 L 20 16 L 17 16 Z"
                              : "M 3 0 L 14 8 L 3 16 Z M 15 0 L 18 0 L 18 16 L 15 16 Z"
                    }
                }
            }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.leftMargin: OvtStyle.spacing
        anchors.rightMargin: OvtStyle.spacing
        spacing: 4

        // The timeline strip: frame types by colour (§11.4.5), bits as the bar height.
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 40
            radius: 6
            color: "#80000000"

            TimelineChart {
                id: chart

                objectName: "playerTimeline"
                anchors.fill: parent
                anchors.margins: 2
                model: transport.index
                selectedFrame: Selection.frameDecodeIndex
                meanLine: false
                meanColor: "#ffffff"
                Accessible.role: Accessible.Chart
                Accessible.name: "Frame timeline"
                onFrameClicked: (decodeIndex, displayIndex) => {
                    Selection.selectFrame(decodeIndex, displayIndex, "timeline")
                    transport.poke()
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 2

            Label {
                objectName: "playerFrameCounter"
                Layout.minimumWidth: 72
                text: transport.index !== null && transport.index.frameCount > 0
                      ? (Selection.frameDecodeIndex + 1) + " / " + transport.index.frameCount : "–"
                color: "#ffffff"
                font.family: "monospace"
                font.pixelSize: OvtStyle.fontSize - 1
            }
            Item { Layout.fillWidth: true }
            TransportButton { actionId: "navigate.previousKey"; glyph: "key"; back: true; Accessible.name: "Previous key frame" }
            TransportButton { actionId: "navigate.previous"; glyph: "step"; back: true; Accessible.name: "Previous frame" }
            TransportButton {
                actionId: "navigate.playPause"
                glyph: Playback.playing ? "pause" : "play"
                Accessible.name: Playback.playing ? "Pause" : "Play"
            }
            TransportButton { actionId: "navigate.next"; glyph: "step"; Accessible.name: "Next frame" }
            TransportButton { actionId: "navigate.nextKey"; glyph: "key"; Accessible.name: "Next key frame" }
            Item { Layout.fillWidth: true }
            // The overlay-mode chip: the mode drawn on the picture now (F1 to F12, §11.3.3).
            Button {
                objectName: "playerOverlayChip"
                implicitHeight: Math.max(OvtStyle.hitHeight(this), 48)
                flat: true
                text: OverlayModes.mode >= 1 ? "F" + OverlayModes.mode + " " + OverlayModes.modeName : qsTr("Overlay")
                palette.buttonText: "#ffffff"
                enabled: transport.openLayers !== null
                onClicked: {
                    transport.openLayers()
                    transport.poke()
                }
            }
        }
    }
}
