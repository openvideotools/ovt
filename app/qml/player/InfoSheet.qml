// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The player's Info sheet (chapter 11 §11.5.8 item 4, WI-A.461): the Frame, Block, Syntax and Stream tabs over the
// picture. A side sheet at 600 dp and wider, a bottom sheet that peeks and drags to full height below that; PlayerShell
// sizes it from `sheetWidth` / `sheetHeight`. §11.5.5 items 2 and 3: a plain Item, no Popup, Menu, ComboBox or ToolTip
// in it (the reused panels run with `popups: false`), so it never moves the picture from NATIVE to the SDR texture.
// The tabs are chips, not a TabBar's menu.

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

Item {
    id: sheet

    // The PlayerShell, set by its sheet Loader.
    property Item player: null
    // "frame", "block", "syntax" or "stream"; PlayerShell sets it before the sheet loads (a long-press opens "block").
    property string tab: player !== null && player.sheetTab.length > 0 ? player.sheetTab : "frame"
    // The open file's StreamIndexModel and the selected frame; properties so that a test can stand in for both.
    property var streamIndex: StreamSessions.activeIndex
    property int decodeIndex: Selection.frameDecodeIndex
    // The bottom sheet peeks at 274 dp and drags to the full height.
    property bool expanded: false
    readonly property bool bottomSheet: player !== null && player.width < 600
    readonly property real sheetWidth: 312
    readonly property real sheetHeight: expanded ? 100000 : 274
    readonly property var frame: streamIndex !== null && streamIndex !== undefined && decodeIndex >= 0
                                  ? streamIndex.frameDetails(decodeIndex) : ({})
    readonly property var tabs: [{"id": "frame", "title": qsTr("Frame")}, {"id": "block", "title": qsTr("Block")},
                                 {"id": "syntax", "title": qsTr("Syntax")}, {"id": "stream", "title": qsTr("Stream")}]

    objectName: "infoSheet"
    Accessible.role: Accessible.Pane
    Accessible.name: qsTr("Info")

    // A block chosen anywhere (a tap on the picture or a row of another panel) shows in the Block tab.
    // Read once; a binding would already hold the new block when the handler below runs.
    property real lastBlock: -1
    Component.onCompleted: lastBlock = Selection.blockId
    Connections {
        target: Selection
        function onChanged(mask) {
            if (Selection.blockId !== sheet.lastBlock && Selection.blockId !== 0xFFFFFFFF)
                sheet.tab = "block"
            sheet.lastBlock = Selection.blockId
            if (sheet.player !== null)
                sheet.player.poke()
        }
    }

    // A long-press on a block while the sheet is open: PlayerShell asks for the Block tab even when the block is the one
    // already selected.
    Connections {
        target: sheet.player
        ignoreUnknownSignals: true
        function onSheetTabChanged() {
            if (sheet.player.sheetTab.length > 0)
                sheet.tab = sheet.player.sheetTab
        }
    }

    function fmt(value) {
        return value === undefined || value === null ? "—" : String(value)
    }

    Rectangle {
        anchors.fill: parent
        radius: 16
        color: OvtStyle.dark ? "#e6181d24" : Qt.rgba(OvtStyle.panel.r, OvtStyle.panel.g, OvtStyle.panel.b, 0.94)
        border.color: OvtStyle.border
    }
    // Takes the presses on the sheet, so that none reaches the picture below it.
    MouseArea {
        anchors.fill: parent
        onPressed: if (sheet.player !== null) sheet.player.poke()
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 8
        spacing: 4

        // The handle: a tap or a drag up/down peeks or expands a bottom sheet; a side sheet has the full height.
        Item {
            objectName: "infoSheetHandle"
            Layout.fillWidth: true
            Layout.preferredHeight: sheet.bottomSheet ? 48 : 0
            visible: sheet.bottomSheet
            Accessible.role: Accessible.Button
            Accessible.name: sheet.expanded ? qsTr("Shrink the sheet") : qsTr("Expand the sheet")

            Rectangle {
                anchors.centerIn: parent
                width: 36
                height: 4
                radius: 2
                color: OvtStyle.textMuted
            }
            TapHandler {
                onTapped: sheet.expanded = !sheet.expanded
            }
            DragHandler {
                id: handleDrag

                target: null
                yAxis.enabled: true
                xAxis.enabled: false
                onActiveChanged: if (!active) {
                    if (centroid.position.y - centroid.pressPosition.y < -24)
                        sheet.expanded = true
                    else if (centroid.position.y - centroid.pressPosition.y > 24)
                        sheet.expanded = false
                }
            }
        }

        // The tabs, as chips (48 dp targets, §11.5.4).
        RowLayout {
            Layout.fillWidth: true
            spacing: 6

            Repeater {
                model: sheet.tabs

                delegate: Button {
                    id: chip

                    required property var modelData

                    objectName: "infoTab_" + chip.modelData.id
                    Layout.fillWidth: true
                    implicitHeight: Math.max(OvtStyle.hitHeight(this), 48)
                    highlighted: sheet.tab === chip.modelData.id
                    text: chip.modelData.title
                    Accessible.name: chip.modelData.title
                    onClicked: {
                        sheet.tab = chip.modelData.id
                        if (sheet.player !== null)
                            sheet.player.poke()
                    }
                }
            }
        }

        // The tab's content. Each reused panel exists only while its tab shows.
        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true

            // Frame: the selected frame's row of the stream index (WI-A.461 AT1: type, number, size, QP).
            Flickable {
                id: frameTab

                objectName: "infoFrameTab"
                anchors.fill: parent
                visible: sheet.tab === "frame"
                contentHeight: frameColumn.implicitHeight
                boundsBehavior: Flickable.StopAtBounds

                ColumnLayout {
                    id: frameColumn

                    width: frameTab.width
                    spacing: 6

                    Label {
                        objectName: "infoFrameEmpty"
                        Layout.fillWidth: true
                        visible: sheet.frame.type === undefined
                        text: qsTr("No frame selected.")
                        color: OvtStyle.textMuted
                        wrapMode: Text.Wrap
                    }
                    Repeater {
                        model: sheet.frame.type === undefined ? [] : [
                            {"key": "type", "name": qsTr("Type"), "value": sheet.frame.type + (sheet.frame.key ? " · " + qsTr("key") : "")},
                            {"key": "number", "name": qsTr("Number"),
                             "value": "#" + sheet.fmt(sheet.frame.display) + " " + qsTr("disp") + " / #" + sheet.fmt(sheet.frame.decode) + " " + qsTr("dec")},
                            {"key": "size", "name": qsTr("Size"), "value": String(sheet.frame.sizeBytes) + " B"},
                            {"key": "qp", "name": qsTr("QP"), "value": sheet.fmt(sheet.frame.qp)},
                            {"key": "temporalId", "name": qsTr("Temporal id"), "value": sheet.fmt(sheet.frame.temporalId)},
                            {"key": "poc", "name": qsTr("POC"), "value": sheet.fmt(sheet.frame.poc)},
                            {"key": "pts", "name": qsTr("PTS"), "value": sheet.fmt(sheet.frame.pts)}
                        ]

                        delegate: RowLayout {
                            id: frameRow

                            required property var modelData

                            Layout.fillWidth: true
                            Layout.minimumHeight: 32
                            spacing: OvtStyle.spacing

                            Label {
                                text: frameRow.modelData.name
                                color: OvtStyle.textMuted
                                Layout.preferredWidth: 110
                                elide: Text.ElideRight
                            }
                            Label {
                                objectName: "infoFrame_" + frameRow.modelData.key
                                text: frameRow.modelData.value
                                color: OvtStyle.text
                                font.family: "monospace"
                                Layout.fillWidth: true
                                wrapMode: Text.WrapAnywhere
                            }
                        }
                    }
                }
            }

            Loader {
                objectName: "infoBlockTab"
                anchors.fill: parent
                active: sheet.tab === "block"
                visible: active
                sourceComponent: SelectionInfoPanel {
                    popups: false
                }
            }
            Loader {
                objectName: "infoSyntaxTab"
                anchors.fill: parent
                active: sheet.tab === "syntax"
                visible: active
                sourceComponent: SyntaxPanel {
                    popups: false
                    streamIndex: sheet.streamIndex
                }
            }
            Loader {
                objectName: "infoStreamTab"
                anchors.fill: parent
                active: sheet.tab === "stream"
                visible: active
                sourceComponent: StreamInfoPanel {
                    popups: false
                }
            }
        }
    }
}
