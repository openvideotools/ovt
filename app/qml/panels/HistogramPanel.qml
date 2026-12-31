// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Histogram panel (chapter 4 FR-GUI-001, FR-PLN-006; WI-1.471): the code values of one plane of the picture on screen,
// over the region the Picture panel's view shows, one bin per code value of the bit depth, with the range markers of
// the picture's effective range. The plane follows the Picture's plane selector (1–5) unless one is pinned here; the
// count follows every pan, zoom and frame change (HistogramModel). Hover reads the bin under the cursor.
// Spec rc123 (#1369): a dock panel of its own (id `histogram`) that reads the main window's PictureHost.

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

Item {
    id: panel

    objectName: "histogramPanel"
    // Set by the dock workspace when it creates the panel item (it passes {"panelId": id}).
    property string panelId: "histogram"
    implicitHeight: 240
    Accessible.name: qsTr("Histogram")

    readonly property alias model: histogram
    // The bin under the pointer, −1 when none.
    property int hoverBin: -1
    readonly property string hoverText: hoverBin < 0 || !histogram.valid ? ""
        : qsTr("code %1: %2 samples").arg(hoverBin).arg(Number(histogram.count(hoverBin)).toLocaleString(Qt.locale(), "f", 0))
    readonly property var planeNames: [qsTr("Y"), qsTr("U (Cb)"), qsTr("V (Cr)")]

    HistogramModel {
        id: histogram

        objectName: "histogramModel"
        host: ExportActions.pictureHost
        active: panel.visible
        onHistogramChanged: chart.requestPaint()
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: OvtStyle.spacing

        RowLayout {
            Layout.fillWidth: true
            Layout.leftMargin: OvtStyle.spacing
            Layout.rightMargin: OvtStyle.spacing
            Layout.topMargin: OvtStyle.spacing
            spacing: OvtStyle.spacing

            Label { text: qsTr("Plane") }
            ComboBox {
                id: planeBox

                popup.palette: OvtStyle.popupPalette

                objectName: "histogramPlane"
                implicitHeight: OvtStyle.hitHeight(this)
                Accessible.name: qsTr("Histogram plane")
                model: [qsTr("Follow picture"), qsTr("Y"), qsTr("U (Cb)"), qsTr("V (Cr)")]
                currentIndex: histogram.planeChoice + 1
                onActivated: index => histogram.planeChoice = index - 1
            }
            Label { text: qsTr("Scale") }
            ComboBox {
                id: scaleBox

                popup.palette: OvtStyle.popupPalette

                objectName: "histogramScale"
                implicitHeight: OvtStyle.hitHeight(this)
                Accessible.name: qsTr("Histogram scale")
                model: [qsTr("Linear"), qsTr("Log")]
                onActivated: chart.requestPaint()
            }
            Item { Layout.fillWidth: true }
        }

        Label {
            objectName: "histogramReadout"
            Layout.fillWidth: true
            Layout.leftMargin: OvtStyle.spacing
            Layout.rightMargin: OvtStyle.spacing
            elide: Text.ElideRight
            color: OvtStyle.textMuted
            text: !histogram.valid ? histogram.status
                : qsTr("%1 · %2-bit · %3 bins · %4×%5 at (%6, %7) · %8 samples · %9 %10–%11")
                    .arg(panel.planeNames[histogram.plane]).arg(histogram.bitDepth).arg(histogram.binCount)
                    .arg(histogram.lumaRegion.width).arg(histogram.lumaRegion.height)
                    .arg(histogram.lumaRegion.x).arg(histogram.lumaRegion.y)
                    .arg(Number(histogram.samples).toLocaleString(Qt.locale(), "f", 0))
                    .arg(histogram.fullRange ? qsTr("full range") : qsTr("limited range"))
                    .arg(histogram.rangeLow).arg(histogram.rangeHigh)
        }

        Canvas {
            id: chart

            objectName: "histogramChart"
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.margins: OvtStyle.spacing
            Accessible.role: Accessible.Chart
            Accessible.name: qsTr("Histogram chart")
            Accessible.description: histogramReadoutText()

            function histogramReadoutText() {
                return histogram.valid ? qsTr("%1 bins, peak %2").arg(histogram.binCount).arg(histogram.peak) : histogram.status
            }
            // x of the centre of code value `code` (the chart spans the bins edge to edge).
            function xOfCode(code) {
                return (code + 0.5) * width / Math.max(1, histogram.binCount)
            }
            function codeAt(x) {
                return Math.max(0, Math.min(histogram.binCount - 1, Math.floor(x * histogram.binCount / Math.max(1, width))))
            }

            onWidthChanged: requestPaint()
            onHeightChanged: requestPaint()
            onPaint: {
                const ctx = getContext("2d")
                ctx.reset()
                ctx.fillStyle = OvtStyle.panel
                ctx.fillRect(0, 0, width, height)
                if (!histogram.valid || width < 2 || height < 2)
                    return
                // One column per device-independent pixel: each the largest bin of its codes (HistogramModel.columns).
                const n = Math.max(1, Math.floor(width))
                const cols = histogram.columns(n, scaleBox.currentIndex === 1)
                ctx.fillStyle = histogram.plane === 1 ? "#4a90d9" : (histogram.plane === 2 ? "#d9534f" : OvtStyle.textMuted)
                const w = width / n
                for (let i = 0; i < cols.length; ++i) {
                    const h = cols[i] * height
                    if (h > 0)
                        ctx.fillRect(i * w, height - Math.max(1, h), Math.max(1, w), Math.max(1, h))
                }
                // The range markers (FR-PLN-006): dashed vertical lines with their code values.
                ctx.strokeStyle = "#e0a000"
                ctx.fillStyle = "#e0a000"
                ctx.lineWidth = 1
                ctx.font = "11px sans-serif"
                for (const code of [histogram.rangeLow, histogram.rangeHigh]) {
                    const x = Math.round(xOfCode(code)) + 0.5
                    for (let y = 0; y < height; y += 6) {
                        ctx.beginPath()
                        ctx.moveTo(x, y)
                        ctx.lineTo(x, Math.min(height, y + 3))
                        ctx.stroke()
                    }
                    const label = String(code)
                    const tx = code === histogram.rangeLow ? x + 3 : x - 3 - ctx.measureText(label).width
                    ctx.fillText(label, tx, 12)
                }
            }

            MouseArea {
                anchors.fill: parent
                hoverEnabled: true
                acceptedButtons: Qt.NoButton
                onPositionChanged: mouse => panel.hoverBin = histogram.valid ? chart.codeAt(mouse.x) : -1
                onExited: panel.hoverBin = -1
            }

            ToolTip {
                palette: OvtStyle.popupPalette
                visible: panel.hoverText !== ""
                text: panel.hoverText
                delay: 0
            }
        }
    }

    // Copy as JSON (Ctrl+Shift+C, WI-2.488c): the counted frame's `FrameInfo` plus the histogram (plane, range, bins).
    function copyJson() {
        if (!histogram.valid)
            return false
        const bins = []
        for (let i = 0; i < histogram.binCount; ++i)
            bins.push(histogram.count(i))
        const index = StreamSessions.activeIndex
        return CopyAsJson.copyRecord(panelId, index ? index.frameJson(Selection.frameDecodeIndex) : "",
                                     {"plane": histogram.plane, "bit_depth": histogram.bitDepth,
                                      "samples": histogram.samples, "peak": histogram.peak,
                                      "range_low": histogram.rangeLow, "range_high": histogram.rangeHigh,
                                      "full_range": histogram.fullRange, "display_index": histogram.displayIndex,
                                      "bins": bins})
    }
}
