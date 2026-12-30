// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// HDR panel (chapter 11 §11.3.14; WI-1.462 skeleton). Tabs:
//  - Metadata: item, value, provenance of every HDR/colour item the core merged (HdrMetadataModel), with a ⚠ row for
//    each core diagnostic (DEC-HDR-0001 when container and bitstream disagree).
//  - Measurements: the declared MaxCLL/MaxFALL; the per-frame measurement, the range scan and the declared-vs-measured
//    verdict (VQ-HDR-0002, computed by the core) are wired by a later work item, so they read "—" here.
//  - Display: the HDR output request, the ViewState HDR controls (HdrView), the colour override (FR-HDR-005,
//    WI-1.472a), the macOS encoding and the Dolby label.
// While a colour override is set, the Metadata tab says so above the table, which keeps the file's own values.
// Scopes arrive with the scope textures of phase 4 (WI-4.454). Nothing here computes or classifies codec data.

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

Item {
    id: panel

    objectName: "hdrPanel"
    // Set by the dock workspace when it creates the panel item (it passes {"panelId": id}).
    property string panelId: "hdr"
    implicitHeight: 320
    Accessible.name: "HDR"

    readonly property alias currentTab: tabs.currentIndex
    // What the test IPC reads (§14.10.3 script 5): the declared MaxCLL and the mastering display volume as the
    // container box and the bitstream SEI declare it (the core's summary text of each).
    readonly property int maxCll: HdrMetadataModel.declaredMaxCll
    readonly property string mdcvFromBox: HdrMetadataModel.mdcvFromBox
    readonly property string mdcvFromSei: HdrMetadataModel.mdcvFromSei
    // The picture's own colour description ({primaries, transfer, matrix, fullRange}; {} without a picture): the
    // main window's PictureHost.fileColor, for the "From file (…)" entries of the colour override.
    readonly property var fileColor: ExportActions.pictureHost && ExportActions.pictureHost.fileColor
                                     ? ExportActions.pictureHost.fileColor : ({})

    // One field of the colour override: "From file (<the file's value>)" first, then HdrView.colorChoices(field).
    component OverrideCombo: ComboBox {
        id: combo

        popup.palette: OvtStyle.popupPalette

        required property string field
        // The file's code of this field; undefined without a picture.
        property var fileCode
        // HdrView's value of the field (-1 = from the file).
        property int value: -1
        signal picked(int code)

        readonly property var choices: HdrView.colorChoices(field)
        implicitHeight: OvtStyle.hitHeight(this)
        model: [fileCode === undefined ? qsTr("From file")
                                       : qsTr("From file (%1)").arg(HdrView.colorLabel(field, fileCode))]
               .concat(choices.map(c => c.label))
        currentIndex: {
            for (let i = 0; i < choices.length; ++i) {
                if (choices[i].code === value)
                    return i + 1
            }
            return 0
        }
        onActivated: index => combo.picked(index === 0 ? -1 : choices[index - 1].code)
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        TabBar {
            id: tabs

            objectName: "hdrTabs"
            Layout.fillWidth: true
            TabButton {
                implicitHeight: OvtStyle.hitHeight(this)
                implicitWidth: OvtStyle.hitWidth(this)
                objectName: "metadataTab"
                text: HdrMetadataModel.warningCount > 0 ? qsTr("Metadata ⚠") : qsTr("Metadata")
            }
            TabButton {
                implicitHeight: OvtStyle.hitHeight(this)
                implicitWidth: OvtStyle.hitWidth(this)
                objectName: "measurementsTab"
                text: qsTr("Measurements")
            }
            TabButton {
                implicitHeight: OvtStyle.hitHeight(this)
                implicitWidth: OvtStyle.hitWidth(this)
                objectName: "displayTab"
                text: qsTr("Display")
            }
        }

        StackLayout {
            currentIndex: tabs.currentIndex
            Layout.fillWidth: true
            Layout.fillHeight: true

            // ---- Metadata ----
            ColumnLayout {
                spacing: OvtStyle.spacing

                // WI-1.472a: an override is never mistaken for the file's metadata.
                Label {
                    objectName: "colorOverrideBanner"
                    Layout.fillWidth: true
                    Layout.leftMargin: OvtStyle.spacing
                    Layout.rightMargin: OvtStyle.spacing
                    Layout.topMargin: OvtStyle.spacing
                    visible: HdrView.colorOverrideActive
                    wrapMode: Text.Wrap
                    color: OvtStyle.error
                    text: qsTr("The picture uses a colour override (%1). This table shows the file's own values.")
                          .arg(HdrView.colorOverrideText)
                }
                Label {
                    objectName: "hdrKind"
                    Layout.margins: OvtStyle.spacing
                    text: HdrMetadataModel.hasMetadata ? HdrMetadataModel.kindText : HdrMetadataModel.emptyText
                    font.bold: HdrMetadataModel.hasMetadata
                    color: HdrMetadataModel.hasMetadata ? OvtStyle.text : OvtStyle.textMuted
                }
                ListView {
                    id: metadataList

                    objectName: "metadataList"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    model: HdrMetadataModel
                    boundsBehavior: Flickable.StopAtBounds
                    ScrollBar.vertical: ScrollBar {}
                    delegate: Rectangle {
                        id: rowItem

                        required property int index
                        required property string item
                        required property string value
                        required property string provenance
                        required property bool warning
                        required property string code

                        objectName: "metadataRow" + index
                        width: ListView.view.width
                        height: Math.max(OvtStyle.minHitTarget, rowLayout.implicitHeight + 4)
                        color: index % 2 === 0 ? OvtStyle.panel : OvtStyle.window
                        Accessible.name: (warning ? "Warning " : "") + item + ": " + value

                        RowLayout {
                            id: rowLayout

                            anchors.fill: parent
                            anchors.leftMargin: OvtStyle.spacing
                            anchors.rightMargin: OvtStyle.spacing
                            spacing: OvtStyle.spacing
                            Label {
                                objectName: "warningIcon"
                                text: "⚠"
                                visible: rowItem.warning
                                color: OvtStyle.error
                                ToolTip.visible: hover.hovered && rowItem.code !== ""
                                ToolTip.text: rowItem.code
                                HoverHandler { id: hover }
                            }
                            Label {
                                text: rowItem.item
                                Layout.preferredWidth: 180
                                elide: Text.ElideRight
                                font.bold: rowItem.warning
                            }
                            Label {
                                text: rowItem.value
                                Layout.fillWidth: true
                                wrapMode: Text.Wrap
                            }
                            Label {
                                text: rowItem.provenance
                                color: OvtStyle.textMuted
                                Layout.preferredWidth: 130
                                elide: Text.ElideRight
                            }
                        }
                    }
                }
            }

            // ---- Measurements ----
            GridLayout {
                objectName: "measurementsGrid"
                columns: 3
                columnSpacing: OvtStyle.spacing * 2
                rowSpacing: OvtStyle.spacing

                Label { text: ""; font.bold: true }
                Label { text: qsTr("Declared"); font.bold: true }
                Label { text: qsTr("Measured"); font.bold: true; Layout.fillWidth: true }

                Label { text: qsTr("MaxCLL") }
                Label {
                    objectName: "declaredMaxCll"
                    text: HdrMetadataModel.declaredMaxCll > 0 ? HdrMetadataModel.declaredMaxCll + " cd/m²" : "—"
                }
                Label { text: "—"; color: OvtStyle.textMuted }

                Label { text: qsTr("MaxFALL") }
                Label {
                    objectName: "declaredMaxFall"
                    text: HdrMetadataModel.declaredMaxFall > 0 ? HdrMetadataModel.declaredMaxFall + " cd/m²" : "—"
                }
                Label { text: "—"; color: OvtStyle.textMuted }

                Label {
                    Layout.columnSpan: 3
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    color: OvtStyle.textMuted
                    text: HdrMetadataModel.isSdr ? qsTr("SDR content — measurements use 203 cd/m² reference white.")
                                                 : qsTr("Per-frame measurement and the range scan are not available yet.")
                }
                Button {
                    implicitHeight: OvtStyle.hitHeight(this)
                    implicitWidth: OvtStyle.hitWidth(this)
                    objectName: "scanRangeButton"
                    text: qsTr("Scan range…")
                    enabled: false
                }
                Item { Layout.fillHeight: true; Layout.columnSpan: 2 }
            }

            // ---- Display ----
            ScrollView {
                id: displayScroll

                clip: true
                contentWidth: availableWidth

                GridLayout {
                    width: displayScroll.availableWidth
                    columns: 2
                    columnSpacing: OvtStyle.spacing * 2
                    rowSpacing: OvtStyle.spacing

                    Label { text: qsTr("HDR output") }
                    // R-ARCH-2: NATIVE mode only on an HDR-capable display; otherwise the toggle says why not.
                    Item {
                        implicitWidth: hdrOutputToggle.implicitWidth
                        implicitHeight: hdrOutputToggle.implicitHeight
                        Switch {
                            id: hdrOutputToggle

                            implicitHeight: OvtStyle.hitHeight(this)
                            implicitWidth: OvtStyle.hitWidth(this)
                            objectName: "hdrOutputToggle"
                            readonly property string toolTipText: DisplayCaps.hdrCapable ? qsTr("Show HDR on this display (NATIVE mode)")
                                                                                         : DisplayCaps.reason
                            enabled: DisplayCaps.hdrCapable
                            checked: HdrView.hdrOutput && DisplayCaps.hdrCapable
                            onToggled: HdrView.hdrOutput = checked
                            Accessible.name: "HDR output"
                            Accessible.description: toolTipText
                        }
                        // A disabled control gets no hover, so the tooltip hangs on its parent.
                        HoverHandler { id: toggleHover }
                        ToolTip.visible: toggleHover.hovered
                        ToolTip.text: hdrOutputToggle.toolTipText
                    }

                    Label { text: qsTr("Tone map") }
                    ComboBox {
                        popup.palette: OvtStyle.popupPalette
                        implicitHeight: OvtStyle.hitHeight(this)
                        objectName: "toneMapCombo"
                        model: ["Auto", "BT.2390", "BT.2446a", "Spline", "Clip", "None"]
                        currentIndex: HdrView.toneMap
                        onActivated: HdrView.toneMap = currentIndex
                        Accessible.name: "Tone map"
                    }

                    Label { text: qsTr("Clip at (cd/m²)") }
                    OvtSpinBox {
                        implicitHeight: OvtStyle.hitHeight(this)
                        objectName: "clipNits"
                        from: 1
                        to: 10000
                        stepSize: 50
                        editable: true
                        enabled: HdrView.toneMap === 4
                        value: HdrView.clipNits
                        onValueModified: HdrView.clipNits = value
                        Accessible.name: "Clip nits"
                    }

                    Label { text: qsTr("Gamut map") }
                    ComboBox {
                        popup.palette: OvtStyle.popupPalette
                        implicitHeight: OvtStyle.hitHeight(this)
                        objectName: "gamutMapCombo"
                        model: ["Perceptual", "Relative", "Saturation", "Absolute", "Desaturate", "Darken", "Clip",
                                "Highlight"]
                        currentIndex: HdrView.gamutMap
                        onActivated: HdrView.gamutMap = currentIndex
                        Accessible.name: "Gamut map"
                    }

                    Label { text: qsTr("Target peak (cd/m², 0 = display)") }
                    OvtSpinBox {
                        implicitHeight: OvtStyle.hitHeight(this)
                        objectName: "targetPeak"
                        from: 0
                        to: 10000
                        stepSize: 100
                        editable: true
                        value: HdrView.targetPeakOverride
                        onValueModified: HdrView.targetPeakOverride = value
                        Accessible.name: "Target peak override"
                    }

                    // ---- Colour override (FR-HDR-005, WI-1.472a): display only, never the file's metadata ----
                    Label {
                        Layout.columnSpan: 2
                        Layout.topMargin: OvtStyle.spacing
                        text: qsTr("Colour override (display only)")
                        font.bold: true
                    }
                    Label { text: qsTr("Matrix") }
                    OverrideCombo {
                        objectName: "matrixOverrideCombo"
                        field: "matrix"
                        fileCode: panel.fileColor.matrix
                        value: HdrView.matrixOverride
                        onPicked: code => HdrView.matrixOverride = code
                        Accessible.name: "Matrix override"
                    }
                    Label { text: qsTr("Range") }
                    OverrideCombo {
                        objectName: "rangeOverrideCombo"
                        field: "range"
                        fileCode: panel.fileColor.fullRange
                        value: HdrView.rangeOverride
                        onPicked: code => HdrView.rangeOverride = code
                        Accessible.name: "Range override"
                    }
                    Label { text: qsTr("Primaries") }
                    OverrideCombo {
                        objectName: "primariesOverrideCombo"
                        field: "primaries"
                        fileCode: panel.fileColor.primaries
                        value: HdrView.primariesOverride
                        onPicked: code => HdrView.primariesOverride = code
                        Accessible.name: "Primaries override"
                    }
                    Label { text: qsTr("Transfer") }
                    OverrideCombo {
                        objectName: "transferOverrideCombo"
                        field: "transfer"
                        fileCode: panel.fileColor.transfer
                        value: HdrView.transferOverride
                        onPicked: code => HdrView.transferOverride = code
                        Accessible.name: "Transfer override"
                    }
                    Item { implicitWidth: 1; implicitHeight: 1 }
                    Button {
                        implicitHeight: OvtStyle.hitHeight(this)
                        implicitWidth: OvtStyle.hitWidth(this)
                        objectName: "clearColorOverride"
                        text: qsTr("Use the file's colours")
                        enabled: HdrView.colorOverrideActive
                        onClicked: HdrView.clearColorOverride()
                    }

                    Label { text: qsTr("Views") }
                    ColumnLayout {
                        spacing: 0
                        CheckBox {
                            implicitHeight: OvtStyle.hitHeight(this)
                            implicitWidth: OvtStyle.hitWidth(this)
                            objectName: "falseColorToggle"
                            text: qsTr("False colour (F12)")
                            checked: HdrView.falseColor
                            onToggled: HdrView.falseColor = checked
                        }
                        CheckBox {
                            implicitHeight: OvtStyle.hitHeight(this)
                            implicitWidth: OvtStyle.hitWidth(this)
                            objectName: "gamutClipToggle"
                            text: qsTr("Gamut-clip overlay")
                            checked: HdrView.gamutClipOverlay
                            onToggled: HdrView.gamutClipOverlay = checked
                        }
                        CheckBox {
                            implicitHeight: OvtStyle.hitHeight(this)
                            implicitWidth: OvtStyle.hitWidth(this)
                            objectName: "ditherToggle"
                            text: qsTr("Dither")
                            checked: HdrView.dither
                            onToggled: HdrView.dither = checked
                        }
                    }

                    Label {
                        text: qsTr("macOS encoding")
                        visible: Platform.isMacOS
                    }
                    ComboBox {
                        popup.palette: OvtStyle.popupPalette
                        implicitHeight: OvtStyle.hitHeight(this)
                        objectName: "macEncodingCombo"
                        visible: Platform.isMacOS
                        model: ["scRGB (extended linear)", "System PQ"]
                        currentIndex: HdrView.macEncoding
                        onActivated: HdrView.macEncoding = currentIndex
                        Accessible.name: "macOS encoding"
                    }

                    Label { text: qsTr("Dolby Vision") }
                    Label {
                        objectName: "dolbyLabel"
                        text: HdrMetadataModel.dolbyLabel !== "" ? HdrMetadataModel.dolbyLabel : "—"
                    }

                    Button {
                        implicitHeight: OvtStyle.hitHeight(this)
                        implicitWidth: OvtStyle.hitWidth(this)
                        text: qsTr("Reset")
                        onClicked: HdrView.reset()
                    }
                }
            }
        }
    }

    // Copy as JSON (Ctrl+Shift+C, WI-2.488c): the Metadata table (item, value, provenance, warning) with the declared
    // levels and the mastering display volume from the box and from the SEI.
    function copyJson() {
        if (!HdrMetadataModel.hasMetadata)
            return false
        const rows = []
        for (let i = 0; i < HdrMetadataModel.rowCount(); ++i)
            rows.push(HdrMetadataModel.row(i))
        return CopyAsJson.copyProjection(panelId, {
            "kind": HdrMetadataModel.kindText, "status": HdrMetadataModel.statusLabel,
            "max_cll": HdrMetadataModel.declaredMaxCll, "max_fall": HdrMetadataModel.declaredMaxFall,
            "mdcv_from_box": HdrMetadataModel.mdcvFromBox, "mdcv_from_sei": HdrMetadataModel.mdcvFromSei,
            "rows": rows})
    }
}
