// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The status bar of the main window (chapter 11 §11.2.4; WI-1.450, WI-1.453). Factored out of Main.qml by WI-A.450 so
// that the desktop ApplicationWindow and the Android Item root (AndroidShell.qml) show the same status bar.

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

ToolBar {
    id: statusBar

    // The shell's Actions (its statusNote); null in a bar without them.
    property var actions: null
    // The Picture panel's cursor read-out ("x 1024 y 512 · Y 723 U 512 V 512", hex while H is on; FR-PLN-002) and zoom
    // ("400 %"), which the shell hands over (AppShell.pictureCursor / pictureZoom); empty without a picture.
    property string cursorText: ""
    property string zoomText: ""

    // The active file's index and the selected frame (decode index), for the frame summary (§11.2.4).
    readonly property var streamIndex: StreamSessions.activeIndex
    readonly property string frameSummary: {
        const index = statusBar.streamIndex
        return index !== null && index.frameCount > 0 ? index.frameSummary(Selection.frameDecodeIndex) : ""
    }

    // The tone-map function the renderer applies and the display peak (FR-HDR-004), as the ToneMapBadge names them
    // (ToneMap::Auto is Spline, §10.3.4): the peak is the HDR panel's override, the clip threshold for Clip, the
    // display's headroom over the 203 nit reference white on an HDR output, else the SDR peak of 100 nit.
    readonly property string toneMapName: ["Spline", "BT.2390", "BT.2446a", "Spline", "Clip", "None"][HdrView.toneMap]
                                          ?? "Spline"
    readonly property real displayPeak: {
        if (HdrView.targetPeakOverride > 0)
            return HdrView.targetPeakOverride
        if (HdrView.toneMap === 4)
            return HdrView.clipNits
        const hdrOutput = DisplayCaps.outputEncoding !== "" && DisplayCaps.outputEncoding !== "Srgb8"
        return hdrOutput ? DisplayCaps.headroom * 203 : 100
    }
    readonly property string toneMapText: HdrMetadataModel.statusLabel === "" ? ""
        : qsTr("Tone map %1 · peak %2 nit").arg(toneMapName).arg(Math.round(displayPeak))

    // The process's resident memory, polled while the bar shows (§11.2.4 "RSS 1.2 GB").
    property string rssText: Platform.rssText(Platform.residentBytes())

    Timer {
        interval: 2000
        running: statusBar.visible
        repeat: true
        onTriggered: statusBar.rssText = Platform.rssText(Platform.residentBytes())
    }

    // The selected block as one line ("CU 14 32×32 @ (992,480) · Inter · bits 2,913"), from the same model as the
    // Selection Info panel.
    SelectionInfoModel {
        id: selectionInfo

        objectName: "statusSelectionInfo"
        store: AnalysisHost.store
        selection: Selection
    }

    objectName: "statusBar"
    Accessible.name: "Status bar"
    position: ToolBar.Footer

    RowLayout {
        id: row

        // The width of the row's other visible items at their shortest, with the spacing: a StatusLabel shortens to
        // 48 dp (or its whole text), and every other item is counted whole.
        function shortestWidthBesides(item) {
            let total = 0
            let count = 0
            for (let i = 0; i < children.length; ++i) {
                const child = children[i]
                if (!child.visible)
                    continue
                ++count
                if (child !== item)
                    total += child.shortens === true ? Math.min(child.implicitWidth, 48) : child.implicitWidth
            }
            return total + Math.max(0, count - 1) * spacing
        }

        anchors.fill: parent
        anchors.leftMargin: OvtStyle.spacing
        anchors.rightMargin: OvtStyle.spacing
        spacing: OvtStyle.spacing * 2

        // The active file's name. With two or more files open it is a button whose menu switches the active file
        // (WI-1.454e, #1353), like File ▸ Switch File.
        ToolButton {
            id: fileButton

            objectName: "statusFile"
            // A 48 dp target on touch (§11.4.5), like the Diagnostics badge.
            implicitWidth: OvtStyle.hitWidth(this)
            implicitHeight: OvtStyle.hitHeight(this)
            readonly property var active: Project.files.find(f => f.id === Project.activeFile) ?? null
            // #1865: the bar's informational items give way on a narrow window; the name keeps 96 dp.
            Layout.fillWidth: true
            Layout.minimumWidth: Math.min(implicitWidth, 96)
            Layout.preferredWidth: Math.ceil(implicitWidth)
            Layout.maximumWidth: Math.ceil(implicitWidth)

            text: Project.fileCount === 0 ? "No file open"
                  : Project.fileCount === 1 ? Project.files[0].name
                  : (active !== null ? active.name : "")
            enabled: Project.fileCount > 1
            // With two or more files the label is a menu: a drawn "▾" follows the name (#1863: Android's fonts have
            // no U+25BE).
            contentItem: Item {
                implicitWidth: fileLabel.implicitWidth + (fileCaret.visible ? fileCaret.implicitWidth + 4 : 0)
                implicitHeight: Math.max(fileLabel.implicitHeight, fileCaret.implicitHeight)
                Label {
                    id: fileLabel

                    objectName: "statusFileLabel"
                    anchors.verticalCenter: parent.verticalCenter
                    text: fileButton.text
                    font: fileButton.font
                    color: OvtStyle.textMuted
                    // #1865: on a narrow bar the name shortens in the middle and keeps its extension.
                    elide: Text.ElideMiddle
                    width: Math.max(0, Math.min(implicitWidth,
                                                parent.width - (fileCaret.visible ? fileCaret.implicitWidth + 4 : 0)))
                }
                TreeArrow {
                    id: fileCaret

                    objectName: "statusFileCaret"
                    x: fileLabel.width + 4
                    anchors.verticalCenter: parent.verticalCenter
                    visible: Project.fileCount > 1
                    expanded: true
                }
            }
            flat: true
            palette.buttonText: OvtStyle.textMuted
            palette.brightText: OvtStyle.textMuted
            Accessible.name: "Active file"
            onClicked: fileMenu.open()

            Menu {
                id: fileMenu

                palette: OvtStyle.popupPalette

                objectName: "statusFileMenu"
                y: -height  // above the status bar

                Instantiator {
                    model: Project.files
                    delegate: MenuItem {
                        required property var modelData

                        objectName: "statusFileItem"
                        text: modelData.role !== "single" ? modelData.name + " · " + modelData.role : modelData.name
                        // Checkable only for the check mark: Fusion lays out the indicator for checkable items
                        // alone. A click toggles `checked`, which would break the binding (and uncheck the active
                        // file on a second click), so the toggle is undone at once and the binding is the only
                        // source of the mark.
                        checkable: true
                        checked: modelData.id === Project.activeFile
                        onToggled: checked = Qt.binding(() => modelData.id === Project.activeFile)
                        onTriggered: Project.activeFile = modelData.id
                    }
                    onObjectAdded: (index, object) => fileMenu.insertItem(index, object)
                    onObjectRemoved: (index, object) => fileMenu.removeItem(object)
                }
            }
        }
        // The open stream's track (WI-2.490): "Track 1 · H.264 (avc1) · 1280×720".
        StatusLabel {
            objectName: "statusTrack"
            visible: text !== ""
            text: StreamSessions.trackText
            color: OvtStyle.textMuted
        }
        // Spec rc126 (#1623): a one-line note, such as why A does nothing for this stream.
        StatusLabel {
            objectName: "statusNote"
            visible: text !== ""
            text: statusBar.actions?.statusNote ?? ""
            color: OvtStyle.text
        }
        // The selected frame (§11.2.4 frame summary) and the sample under the cursor (FR-PLN-002), then the selected
        // block.
        StatusLabel {
            objectName: "statusFrame"
            visible: text !== ""
            text: statusBar.frameSummary
            color: OvtStyle.text
        }
        // #2008: the read-out is what a probe is for, and its tooltip needs a hover a touch screen lacks, so it keeps
        // its whole text (the nit tail too) as long as the rest of the bar still fits at its shortest; the other
        // labels shorten first.
        StatusLabel {
            objectName: "statusCursor"
            visible: text !== ""
            text: statusBar.cursorText
            color: OvtStyle.textMuted
            font.family: "monospace"
            Layout.minimumWidth: Math.min(Math.ceil(implicitWidth), Math.max(48, row.width - row.shortestWidthBesides(this)))
        }
        StatusLabel {
            objectName: "statusSelection"
            visible: text !== ""
            text: selectionInfo.summary
            color: OvtStyle.textMuted
        }
        Item { Layout.fillWidth: true }
        // Playback at 1× (WI-1.470): "Playing 24.0 fps · 0 dropped" while playing; "25.0 fps (assumed)" for a stream
        // without timing, with SYN-GEN-0104's text as the tooltip (#1539).
        StatusLabel {
            objectName: "statusPlayback"
            visible: Playback.playing
            text: Playback.statusText
            color: OvtStyle.textMuted
            ToolTip.visible: playbackHover.hovered && (Playback.rateAssumed || truncated)
            ToolTip.text: Playback.rateAssumed ? Playback.rateAssumedReason : text
            HoverHandler { id: playbackHover }
        }
        // The HDR/DV label of the open stream ("PQ BT.2020 · MaxCLL 1000", the Dolby label) and the tone map (FR-HDR-004).
        StatusLabel {
            objectName: "statusHdr"
            visible: text !== ""
            text: HdrMetadataModel.statusLabel
            color: OvtStyle.textMuted
        }
        StatusLabel {
            objectName: "statusToneMap"
            visible: text !== ""
            text: statusBar.toneMapText
            color: OvtStyle.textMuted
        }
        Label {
            objectName: "statusZoom"
            visible: text !== ""
            text: statusBar.zoomText
            color: OvtStyle.textMuted
            Layout.minimumWidth: implicitWidth
        }
        Label {
            objectName: "statusRss"
            visible: text !== ""
            text: statusBar.rssText
            color: OvtStyle.textMuted
            Layout.minimumWidth: implicitWidth
        }
        // The display's HDR capability (FR-GUI-016): "SDR", "HDR headroom 4.0×" or "PQ pass-through".
        StatusLabel {
            objectName: "statusDisplay"
            text: DisplayCaps.statusText
            color: OvtStyle.textMuted
            ToolTip.visible: displayHover.hovered && (DisplayCaps.reason !== "" || truncated)
            ToolTip.text: DisplayCaps.reason !== "" ? DisplayCaps.reason : text
            HoverHandler { id: displayHover }
        }
        Label {
            objectName: "statusJobText"
            visible: JobsModel.foregroundActive
            text: JobsModel.foregroundText
            color: OvtStyle.textMuted
            elide: Text.ElideRight
            Layout.maximumWidth: 420
        }
        // Job progress bar: hidden when idle (§11.2.4); indeterminate while the total is unknown.
        ProgressBar {
            objectName: "statusJobs"
            visible: JobsModel.foregroundActive
            from: 0
            to: 1
            value: Math.max(0, JobsModel.foregroundProgress)
            indeterminate: JobsModel.foregroundActive && JobsModel.foregroundProgress < 0
            Accessible.name: "Job progress"
        }
        // The Diagnostics badge: red when Errors > 0 (§11.3.16). Click opens or closes the Diagnostics panel.
        ToolButton {
            objectName: "statusDiagnostics"
            // #1865: never shortened or pushed off the bar; it is how the Diagnostics panel opens.
            Layout.minimumWidth: implicitWidth
            implicitWidth: OvtStyle.hitWidth(this)
            implicitHeight: OvtStyle.hitHeight(this)
            text: DiagnosticsModel.errorCount > 0 ? DiagnosticsModel.errorCount + " errors" : "Diagnostics"
            onClicked: DockModel.togglePanel("diagnostics")
            Accessible.name: "Diagnostics"
            palette.buttonText: DiagnosticsModel.errorCount > 0 ? "#ff6b6b" : OvtStyle.text
        }
    }

    // #1865: an informational label of the bar. On a window too narrow for every item it shortens (down to 48 dp, or
    // its whole text if that is shorter) with an ellipsis; a shortened label shows its whole text as a tooltip.
    component StatusLabel: Label {
        readonly property bool shortens: true  // for row.shortestWidthBesides()

        elide: Text.ElideRight
        // fillWidth, or a RowLayout keeps the item at its preferred width; the maximum stops it growing past its text.
        Layout.fillWidth: true
        Layout.minimumWidth: Math.min(implicitWidth, 48)
        // Whole pixels: the layout rounds, and a width a fraction under the text's would elide it.
        Layout.preferredWidth: Math.ceil(implicitWidth)
        Layout.maximumWidth: Math.ceil(implicitWidth)
        ToolTip.visible: truncated && statusHover.hovered
        ToolTip.text: text
        HoverHandler { id: statusHover }
    }
}
