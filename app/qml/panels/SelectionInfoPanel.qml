// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Selection Info panel (chapter 11 §11.3.9, WI-2.482b): level chips, breadcrumb, Block / cell grid / ext / motion-vector
// sections and the probe row, all from SelectionInfoModel; the panel formats and computes nothing.

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

Item {
    id: panel

    // Set by the dock workspace when it creates the panel item (it passes {"panelId": id}).
    property string panelId: "selection_info"
    // The Picture panel's read-out of the probed sample, when a picture host exists.
    property string sampleText: ""
    // The pinned probe's values at the previous frame and the signed differences (WI-1.475, FR-PLN-004), "" when none.
    property string previousText: ""
    property string deltaText: ""
    // The decode of frame n−1 for the pinned probe is running (WI-1.475b).
    property bool previousPending: false
    // Room for the probe block under whichever state is shown (#1956).
    readonly property real probeInset: probeBlock.visible ? probeBlock.height + OvtStyle.spacing : 0
    property alias model: info
    // Off inside the player's Info sheet (§11.5.8 item 4): no tooltip, no value menu, nothing in Overlay.overlay.
    property bool popups: true

    objectName: "selectionInfoPanel"
    implicitWidth: 520
    implicitHeight: 460
    focus: true
    Accessible.role: Accessible.Pane
    Accessible.name: "Selection Info"

    Keys.onTabPressed: info.cycle(1)
    Keys.onBacktabPressed: info.cycle(-1)

    SelectionInfoModel {
        id: info

        objectName: "selectionInfoModel"
        store: AnalysisHost.store
        selection: Selection
        sampleText: panel.sampleText
    }

    // A section: a title line and name/value rows.
    component Section: ColumnLayout {
        id: section

        property string title: ""
        property var rows: []
        property bool explain: false
        property string rowsObjectName: ""

        Layout.fillWidth: true
        spacing: 2
        visible: rows.length > 0

        Label {
            text: section.title
            font.bold: true
            color: OvtStyle.text
            Layout.fillWidth: true
            elide: Text.ElideRight
        }
        Repeater {
            objectName: section.rowsObjectName
            model: section.rows

            delegate: RowLayout {
                id: rowItem

                required property var modelData

                Layout.fillWidth: true
                spacing: OvtStyle.spacing

                Label {
                    text: rowItem.modelData.name
                    color: OvtStyle.textMuted
                    font.family: "monospace"
                    Layout.preferredWidth: 190
                    elide: Text.ElideRight
                    ToolTip.visible: panel.popups && nameHover.hovered && rowItem.modelData.doc.length > 0
                    ToolTip.text: rowItem.modelData.doc
                    HoverHandler {
                        id: nameHover
                    }
                }
                Label {
                    text: rowItem.modelData.value
                    color: OvtStyle.text
                    font.family: "monospace"
                    Layout.fillWidth: true
                    wrapMode: Text.WrapAnywhere
                    ContextMenuArea {
                        enabled: panel.popups
                        onRequested: (x, y) => {
                            valueMenu.value = rowItem.modelData.value
                            valueMenu.specRef = section.explain ? rowItem.modelData.specRef : ""
                            valueMenu.anchorItem = parent
                            valueMenu.popup()
                        }
                    }
                }
            }
        }
    }

    Menu {
        id: valueMenu

        palette: OvtStyle.popupPalette

        property string value: ""
        property string specRef: ""
        property Item anchorItem: null

        MenuItem {
            text: qsTr("Copy value")
            onTriggered: panel.copy(valueMenu.value)
        }
        MenuItem {
            objectName: "explainItem"
            text: qsTr("Explain")
            enabled: valueMenu.specRef.length > 0
            onTriggered: specRefPopup.open(valueMenu.specRef, valueMenu.anchorItem)
        }
    }

    SpecRefPopup {
        id: specRefPopup
    }

    function copy(text) {
        copyBuffer.text = text
        copyBuffer.selectAll()
        copyBuffer.copy()
    }

    TextEdit {
        id: copyBuffer

        visible: false
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.bottomMargin: panel.probeInset
        spacing: OvtStyle.spacing
        visible: info.state === "ready"

        RowLayout {
            Layout.fillWidth: true
            spacing: OvtStyle.spacing

            Label {
                text: qsTr("level:")
                color: OvtStyle.textMuted
            }
            Repeater {
                model: info.levels

                delegate: Button {
                    required property var modelData
                    required property int index

                    objectName: "levelChip" + index
                    text: modelData.label
                    checkable: true
                    checked: modelData.current
                    implicitHeight: OvtStyle.hitHeight(this)
                    Accessible.name: qsTr("Level %1").arg(modelData.label)
                    onClicked: info.selectLevel(index)
                }
            }
            Label {
                text: qsTr("(Tab cycles)")
                color: OvtStyle.textMuted
            }
            Item {
                Layout.fillWidth: true
            }
            Button {
                objectName: "hexToggle"
                text: info.hex ? qsTr("Hex") : qsTr("Dec")
                implicitHeight: OvtStyle.hitHeight(this)
                Accessible.name: qsTr("Decimal or hexadecimal")
                onClicked: info.hex = !info.hex
            }
            Button {
                objectName: "copyJsonButton"
                text: qsTr("Copy JSON")
                implicitHeight: OvtStyle.hitHeight(this)
                onClicked: panel.copy(info.blockJson())
            }
        }

        Label {
            objectName: "breadcrumb"
            Layout.fillWidth: true
            text: info.breadcrumb
            color: OvtStyle.text
            elide: Text.ElideRight
            Accessible.name: qsTr("Breadcrumb")
        }

        ScrollView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            contentWidth: availableWidth
            clip: true

            ColumnLayout {
                width: parent.width
                spacing: OvtStyle.spacing

                Section {
                    objectName: "blockSection"
                    title: qsTr("Block (ovt.fb.Block)")
                    rows: info.blockRows
                }
                Section {
                    objectName: "cellSection"
                    title: info.cellTitle
                    rows: info.cellRows
                }
                Section {
                    objectName: "extSection"
                    title: info.extTitle
                    rows: info.extRows
                    explain: true
                    rowsObjectName: "extRows"
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 2
                    visible: info.mvRows.length > 0

                    Label {
                        text: qsTr("Motion vectors")
                        font.bold: true
                        color: OvtStyle.text
                    }
                    Repeater {
                        objectName: "mvRows"
                        model: info.mvRows

                        delegate: RowLayout {
                            id: mvItem

                            required property var modelData

                            Layout.fillWidth: true
                            spacing: OvtStyle.spacing

                            Rectangle {
                                Layout.fillWidth: true
                                implicitHeight: mvLabel.implicitHeight + 4
                                color: mvItem.modelData.selected ? OvtStyle.highlight : "transparent"

                                Label {
                                    id: mvLabel

                                    anchors.verticalCenter: parent.verticalCenter
                                    text: qsTr("%1  %2  mv %3  mvd %4  %5  %6").arg(mvItem.modelData.list)
                                          .arg(mvItem.modelData.ref).arg(mvItem.modelData.mv).arg(mvItem.modelData.mvd)
                                          .arg(mvItem.modelData.predictor).arg(mvItem.modelData.flags)
                                    color: mvItem.modelData.selected ? OvtStyle.highlightedText : OvtStyle.text
                                    font.family: "monospace"
                                }
                                TapHandler {
                                    onTapped: info.selectMv(mvItem.modelData.index)
                                }
                            }
                            Button {
                                text: qsTr("Follow")
                                implicitHeight: OvtStyle.hitHeight(this)
                                Accessible.name: qsTr("Follow motion vector to reference frame")
                                onClicked: info.followMv(mvItem.modelData.index)
                            }
                        }
                    }
                }
            }
        }
    }

    ColumnLayout {
        anchors.centerIn: parent
        anchors.verticalCenterOffset: -panel.probeInset / 2
        visible: info.state === "pending"
        spacing: OvtStyle.spacing

        Label {
            text: qsTr("Analysis pending")
            color: OvtStyle.textMuted
            Layout.alignment: Qt.AlignHCenter
        }
        Button {
            objectName: "analyseButton"
            text: qsTr("Analyse")
            Layout.alignment: Qt.AlignHCenter
            implicitHeight: OvtStyle.hitHeight(this)
            onClicked: info.analyse()
        }
    }

    EmptyState {
        anchors.fill: parent
        anchors.bottomMargin: panel.probeInset
        visible: info.state === "none"
        text: textFor("selection_info")
    }

    // The pinned probe's values, the previous frame's and the differences (FR-PLN-004), whatever the state: with or
    // without analysis data and with or without a selected block (#1956).
    ColumnLayout {
        id: probeBlock

        objectName: "probeBlock"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        spacing: 2
        visible: info.probePinned

        Label {
            objectName: "probeLabel"
            Layout.fillWidth: true
            text: qsTr("Pixel probe (pinned) · %1").arg(info.probeText)
            color: OvtStyle.text
            wrapMode: Text.Wrap
        }
        Label {
            objectName: "probePreviousLabel"
            Layout.fillWidth: true
            visible: panel.previousText.length > 0
            text: qsTr("Previous frame · %1").arg(panel.previousText)
            color: OvtStyle.text
            wrapMode: Text.Wrap
        }
        Label {
            objectName: "probeHintLabel"
            Layout.fillWidth: true
            // No previous values: decoding frame n−1, or there is none (the first frame) or it could not be decoded.
            visible: panel.previousText.length === 0
            text: panel.previousPending ? qsTr("Previous frame: decoding…") : qsTr("Previous frame: not available")
            color: OvtStyle.textMuted
            wrapMode: Text.Wrap
        }
        Label {
            objectName: "probeDeltaLabel"
            Layout.fillWidth: true
            visible: panel.deltaText.length > 0
            // Δ = current − previous, per component.
            text: qsTr("Δ · %1").arg(panel.deltaText)
            color: OvtStyle.text
            wrapMode: Text.Wrap
        }
    }

    // Copy as JSON (Ctrl+Shift+C, WI-2.488c): the selected `Block` table, with what the panel lists of it (the block
    // rows, the extension table, the vectors) and the selection beside it.
    function copyJson() {
        const block = info.blockTableJson()
        return block !== "" && CopyAsJson.copyRecord(panelId, block, {"selection": Selection.asMap(),
                                                                       "panel_rows": JSON.parse(info.blockJson())})
    }
}
