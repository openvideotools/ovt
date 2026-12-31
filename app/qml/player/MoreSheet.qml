// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The player's More sheet (chapter 11 §11.5.8 item 4, WI-A.463): every action of the menu bar's menus as a row, the
// submenus as sections, plus Jobs and "Panel layout". PlayerShell loads it as a plain Item of the player root
// (§11.5.5 items 2 and 3): no Popup, Menu, ComboBox or ToolTip in here, because any of them would drop the HDR picture to
// SDR. The rows are Rectangles with a TapHandler, 48 dp high (§11.5.4). A tapped row runs its action, then closes the
// sheet unless it is a toggle. Actions that open a dialog (Preferences, Keyboard map, Go to) leave the sheet closed behind
// them; the dialogs are accepted SDR switches (§11.5.5 item 3).

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

Rectangle {
    id: sheet

    // Set by PlayerShell's sheet Loader.
    property Item player: null
    readonly property var actions: player ? player.actions : null

    // The size PlayerShell asks for: a side sheet's width at 600 dp and wider, a bottom sheet's height below.
    readonly property real sheetWidth: 344
    readonly property real sheetHeight: 394

    // The rows below the Jobs section: {kind: "section" | "sub" | "item", id, text, checkable}. Built once when the sheet
    // opens, so the Open Recent and Switch File entries are the current ones.
    property var rows: []

    // §11.5.8 item 4: filled #181D24 at 90 % (dark) or the panel colour at 94 % (light), radius 16 dp.
    radius: 16
    color: OvtStyle.dark ? Qt.rgba(0x18 / 255, 0x1d / 255, 0x24 / 255, 0.9)
                         : Qt.rgba(OvtStyle.panel.r, OvtStyle.panel.g, OvtStyle.panel.b, 0.94)
    readonly property color textColor: OvtStyle.dark ? "#e8eaed" : OvtStyle.text
    readonly property color mutedColor: OvtStyle.dark ? "#aab2bf" : OvtStyle.textMuted
    objectName: "moreSheet"
    clip: true
    Accessible.role: Accessible.Pane
    Accessible.name: qsTr("More")

    // Every item of the menus, in menu order; a submenu is a sub-heading over its items (nested ones keep the
    // innermost heading).
    function collect(entries, out) {
        for (const e of entries) {
            if (e.separator === true)
                continue
            if (e.items === undefined) {
                out.push({"kind": "item", "id": e.id, "text": e.text, "checkable": e.checkable === true})
                continue
            }
            out.push({"kind": "sub", "id": "", "text": e.text, "checkable": false})
            let items = e.items
            if (e.recent === true)
                items = actions.recentItems()
            else if (e.switchFiles === true)
                items = actions.switchFileItems()
            collect(items, out)
        }
    }

    function build() {
        const out = []
        if (actions === null) {
            rows = out
            return
        }
        for (const menu of actions.menus) {
            out.push({"kind": "section", "id": "", "text": menu.text, "checkable": false})
            collect(menu.items, out)
        }
        rows = out
    }

    // Runs a row's action. A toggle keeps the sheet open (its check mark changes); everything else closes it.
    function activate(row) {
        if (actions === null || !actions.isEnabled(row.id))
            return
        actions.trigger(row.id)
        if (!row.checkable && player !== null)
            player.closeSheet()
    }

    function showPanelLayout() {
        Settings.setValue("android", "layout", "panels")
    }

    onActionsChanged: build()
    Component.onCompleted: build()

    Flickable {
        id: flick

        objectName: "moreSheetList"
        anchors.fill: parent
        anchors.topMargin: 8
        anchors.bottomMargin: 8
        contentWidth: width
        contentHeight: column.height
        boundsBehavior: Flickable.StopAtBounds
        clip: true

        Column {
            id: column

            width: flick.width

            // ---- Panel layout ------------------------------------------------------------------------------------
            SheetRow {
                objectName: "morePanelLayout"
                text: qsTr("Panel layout")
                hint: qsTr("Menus, panels and the status bar")
                onActivated: sheet.showPanelLayout()
            }

            // ---- Jobs (the Jobs popover's content, as rows) --------------------------------------------------------
            SheetHeading {
                objectName: "moreJobsHeading"
                text: JobsModel.activeCount > 0 ? qsTr("Jobs · %1 active").arg(JobsModel.activeCount) : qsTr("Jobs")
            }
            Label {
                objectName: "moreNoJobs"
                visible: jobs.count === 0
                height: visible ? 48 : 0
                leftPadding: 16
                verticalAlignment: Text.AlignVCenter
                text: qsTr("No jobs")
                color: sheet.mutedColor
            }
            Repeater {
                id: jobs

                objectName: "moreJobs"
                model: JobsModel

                delegate: Item {
                    id: job

                    required property var jobId
                    required property string state
                    required property double progress
                    required property string text
                    required property bool finished

                    width: column.width
                    height: 48

                    ProgressBar {
                        anchors { left: parent.left; right: parent.right; bottom: parent.bottom; margins: 16 }
                        visible: !job.finished
                        from: 0
                        to: 1
                        value: job.progress
                        indeterminate: job.progress < 0
                    }
                    Label {
                        anchors { left: parent.left; right: cancel.left; verticalCenter: parent.verticalCenter
                                  leftMargin: 16; rightMargin: 8 }
                        elide: Text.ElideRight
                        text: job.text
                        color: job.state === "failed" ? OvtStyle.error : sheet.textColor
                    }
                    Rectangle {
                        id: cancel

                        objectName: "moreJobCancel"
                        visible: !job.finished
                        anchors { right: parent.right; verticalCenter: parent.verticalCenter; rightMargin: 8 }
                        width: 72
                        height: 48
                        color: "transparent"
                        Label {
                            anchors.centerIn: parent
                            text: qsTr("Cancel")
                            color: OvtStyle.accent
                        }
                        Accessible.role: Accessible.Button
                        Accessible.name: qsTr("Cancel %1").arg(job.text)
                        Accessible.onPressAction: JobsModel.cancel(job.jobId)
                        TapHandler {
                            onTapped: JobsModel.cancel(job.jobId)
                        }
                    }
                }
            }

            // ---- The menus' actions --------------------------------------------------------------------------------
            Repeater {
                id: items

                objectName: "moreRows"
                model: sheet.rows

                delegate: Item {
                    id: entry

                    required property var modelData
                    readonly property bool isItem: modelData.kind === "item"

                    width: column.width
                    height: isItem ? 48 : (modelData.kind === "sub" ? 32 : 40)

                    SheetHeading {
                        objectName: "moreHeading"
                        visible: !entry.isItem
                        text: entry.modelData.text
                        sub: entry.modelData.kind === "sub"
                    }
                    SheetRow {
                        objectName: entry.isItem ? "moreRow:" + entry.modelData.id : "moreRowNone"
                        visible: entry.isItem
                        text: entry.modelData.text
                        checkable: entry.modelData.checkable
                        rowEnabled: entry.isItem && sheet.actions.isEnabled(entry.modelData.id)
                        checked: entry.isItem && sheet.actions.isChecked(entry.modelData.id)
                        onActivated: sheet.activate(entry.modelData)
                    }
                }
            }
        }
    }

    // A section or sub-section heading.
    component SheetHeading: Label {
        property bool sub: false

        width: parent ? parent.width : 0
        height: sub ? 32 : 40
        leftPadding: sub ? 28 : 16
        verticalAlignment: Text.AlignBottom
        bottomPadding: 4
        font.bold: !sub
        font.capitalization: sub ? Font.MixedCase : Font.AllUppercase
        font.pixelSize: sub ? 13 : 12
        color: (OvtStyle.dark ? "#aab2bf" : OvtStyle.textMuted)
        Accessible.role: Accessible.Heading
        Accessible.name: text
    }

    // One tappable row: 48 dp high, label, optional hint, check mark.
    component SheetRow: Rectangle {
        id: row

        property string text
        property string hint
        property bool checkable: false
        property bool checked: false
        property bool rowEnabled: true
        signal activated

        width: parent ? parent.width : 0
        height: 48
        color: press.pressed && rowEnabled ? Qt.rgba(1, 1, 1, OvtStyle.dark ? 0.12 : 0) : "transparent"
        Accessible.role: row.checkable ? Accessible.CheckBox : Accessible.Button
        Accessible.name: row.text
        Accessible.checked: row.checked
        Accessible.checkable: row.checkable
        Accessible.onPressAction: if (row.rowEnabled) row.activated()

        Label {
            id: check

            width: 28
            anchors { left: parent.left; verticalCenter: parent.verticalCenter; leftMargin: 12 }
            horizontalAlignment: Text.AlignHCenter
            visible: row.checkable
            text: row.checked ? "✓" : ""
            color: OvtStyle.accent
        }
        Column {
            anchors { left: parent.left; right: parent.right; verticalCenter: parent.verticalCenter
                      leftMargin: 44; rightMargin: 16 }
            Label {
                width: parent.width
                elide: Text.ElideRight
                text: row.text
                color: row.rowEnabled ? (OvtStyle.dark ? "#e8eaed" : OvtStyle.text) : (OvtStyle.dark ? "#aab2bf" : OvtStyle.textMuted)
                opacity: row.rowEnabled ? 1 : 0.6
            }
            Label {
                width: parent.width
                visible: row.hint !== ""
                elide: Text.ElideRight
                text: row.hint
                color: (OvtStyle.dark ? "#aab2bf" : OvtStyle.textMuted)
                font.pixelSize: 12
            }
        }
        TapHandler {
            id: press

            enabled: row.rowEnabled
            gesturePolicy: TapHandler.ReleaseWithinBounds
            onTapped: row.activated()
        }
    }
}
