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

    objectName: "statusBar"
    Accessible.name: "Status bar"
    position: ToolBar.Footer

    RowLayout {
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
        Label {
            objectName: "statusZoom"
            text: "100 %"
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
