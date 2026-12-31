// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Overlay Legend (chapter 11 §11.3.3; WI-2.481). A vertical list of [swatch] name for the active overlay mode, from
// `ovt_render_legend` through the OverlayModes singleton; below it, for heatmaps, the LUT combo, the range mode (auto or
// fixed with two spin boxes), the gradient bar with its min/max labels, and the alpha slider. Clicking an entry toggles
// that layer; hovering one sets OverlayModes.highlightClass to its §10.5.2 colour row (OverlayConfig::highlight_class: the fill
// passes dim the other classes to 20 %, 0xFF = none, WI-2.431b). The panel says "Analysis pending" while the mode needs block data that is missing, and is empty when the
// mode has no overlay (F11, F12).

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

Item {
    id: panel

    objectName: "legendPanel"
    // Set by the dock workspace when it creates the panel item (it passes {"panelId": id}).
    property string panelId: "overlay_legend"
    implicitHeight: 320
    Accessible.name: "Overlay Legend"

    readonly property var lutNames: ["Viridis", "Turbo", "Cividis", "Jet", "Hot"]
    readonly property var gradient: OverlayModes.heatmapGradient

    function gradientText(g) {
        if (!g || g.label === undefined)
            return ""
        if (!g.hasRange)
            return g.label + (g.log ? " (log)" : "")
        return g.label + " " + g.min + " … " + g.max + (g.unit !== "" ? " " + g.unit : "") + (g.log ? " (log)" : "")
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: OvtStyle.spacing
        spacing: OvtStyle.spacing

        Label {
            objectName: "legendMode"
            Layout.fillWidth: true
            text: OverlayModes.modeText(OverlayModes.mode)
            font.bold: true
            elide: Text.ElideRight
        }
        Label {
            objectName: "legendState"
            Layout.fillWidth: true
            visible: OverlayModes.legendState !== "ready"
            // Spec rc126 (#1623): "unavailable" = the stream can never be analysed; the reason says why.
            text: OverlayModes.legendState === "pending" ? qsTr("Analysis pending")
                : OverlayModes.legendState === "unavailable"
                  ? qsTr("n/a (plugin): %1").arg(OverlayModes.analysisUnavailableReason)
                  : qsTr("No overlay in this mode")
            color: OvtStyle.textMuted
        }

        ListView {
            id: entries

            objectName: "legendList"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            visible: OverlayModes.legendState !== "hidden"
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}
            model: OverlayModes.legendEntries
            delegate: ItemDelegate {
                id: row

                required property int index
                required property var modelData

                objectName: "legendEntry" + index
                hoverEnabled: true  // the §11.3.3 hover highlight must not depend on the style's default
                width: ListView.view.width
                implicitHeight: Math.max(OvtStyle.minHitTarget, contentItem.implicitHeight)
                // A layer the renderer cannot draw (#1530) is listed, disabled, as "n/a (renderer)".
                enabled: modelData.available
                opacity: modelData.enabled && modelData.available ? 1.0 : 0.45
                Accessible.name: !modelData.available ? modelData.name.split(" — ")[0] + ", " + qsTr("unavailable")
                                 : modelData.name + (modelData.enabled ? "" : " (hidden)")
                Accessible.checkable: true
                Accessible.checked: modelData.enabled
                onClicked: OverlayModes.toggleLayer(modelData.layer)
                onHoveredChanged: OverlayModes.highlightClass = hovered ? modelData.colorIndex : 255

                contentItem: RowLayout {
                    spacing: OvtStyle.spacing
                    Rectangle {
                        objectName: "legendSwatch"
                        readonly property bool isLine: row.modelData.shape === "line" || row.modelData.shape === "arrow"
                        Layout.preferredWidth: 28
                        Layout.preferredHeight: isLine ? 4 : 16
                        Layout.alignment: Qt.AlignVCenter
                        radius: row.modelData.shape === "arrow" ? 2 : 0
                        color: Qt.rgba(row.modelData.color.r, row.modelData.color.g, row.modelData.color.b,
                                       row.modelData.shape === "fill" ? 1.0 : row.modelData.color.a)
                        border.width: row.modelData.shape === "hatch" ? 1 : 0
                        border.color: OvtStyle.textMuted
                    }
                    Label {
                        objectName: "legendLabel"
                        Layout.fillWidth: true
                        text: row.modelData.name
                        elide: Text.ElideRight
                    }
                }
            }
        }

        // ---- Heatmap controls -------------------------------------------------------------------------------------
        ColumnLayout {
            objectName: "heatmapControls"
            Layout.fillWidth: true
            visible: panel.gradient.label !== undefined
            spacing: OvtStyle.spacing

            Label {
                objectName: "gradientLabel"
                text: panel.gradientText(panel.gradient)
            }
            Rectangle {
                objectName: "gradientBar"
                Layout.fillWidth: true
                Layout.preferredHeight: 12
                border.width: 1
                border.color: OvtStyle.textMuted
                gradient: Gradient {
                    orientation: Gradient.Horizontal
                    GradientStop { position: 0.0; color: "#440154" }
                    GradientStop { position: 0.5; color: "#21918c" }
                    GradientStop { position: 1.0; color: "#fde725" }
                }
            }
            RowLayout {
                spacing: OvtStyle.spacing
                Label { text: qsTr("Colour map") }
                ComboBox {
                    popup.palette: OvtStyle.popupPalette
                    objectName: "lutCombo"
                    implicitHeight: OvtStyle.minHitTarget
                    model: panel.lutNames
                    currentIndex: OverlayModes.lut
                    onActivated: index => OverlayModes.lut = index
                    Accessible.name: qsTr("Colour map")
                }
            }
            RowLayout {
                spacing: OvtStyle.spacing
                Label { text: qsTr("Range") }
                ComboBox {
                    popup.palette: OvtStyle.popupPalette
                    objectName: "rangeCombo"
                    implicitHeight: OvtStyle.minHitTarget
                    model: [qsTr("Auto"), qsTr("Fixed")]
                    currentIndex: OverlayModes.heatmapAuto ? 0 : 1
                    onActivated: index => OverlayModes.heatmapAuto = (index === 0)
                    Accessible.name: qsTr("Range mode")
                }
                OvtSpinBox {
                    objectName: "rangeMin"
                    enabled: !OverlayModes.heatmapAuto
                    from: -100000; to: 100000
                    editable: true
                    value: OverlayModes.heatmapMin
                    onValueModified: OverlayModes.heatmapMin = value
                    Accessible.name: qsTr("Range minimum")
                }
                OvtSpinBox {
                    objectName: "rangeMax"
                    enabled: !OverlayModes.heatmapAuto
                    from: -100000; to: 100000
                    editable: true
                    value: OverlayModes.heatmapMax
                    onValueModified: OverlayModes.heatmapMax = value
                    Accessible.name: qsTr("Range maximum")
                }
            }
            RowLayout {
                spacing: OvtStyle.spacing
                Label { text: qsTr("Alpha") }
                Slider {
                    objectName: "alphaSlider"
                    Layout.fillWidth: true
                    implicitHeight: OvtStyle.minHitTarget
                    from: 0; to: 1
                    value: OverlayModes.heatmapAlpha
                    onMoved: OverlayModes.heatmapAlpha = value
                    Accessible.name: qsTr("Heatmap alpha")
                }
            }
        }
    }

    // Copy as JSON (Ctrl+Shift+C, WI-2.488c): the legend on show (mode, entries, colour map).
    function copyJson() {
        return CopyAsJson.copyProjection(panelId, {"mode": OverlayModes.mode, "entries": OverlayModes.legendEntries,
                                                    "lut": lutNames[OverlayModes.lut] ?? "",
                                                    "heatmap_auto": OverlayModes.heatmapAuto})
    }
}
