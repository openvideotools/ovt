// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Container panel (chapter 11 §11.3.7, FR-GUI-015; WI-1.460a): the Boxes view. Left, the box tree (fourcc, offset,
// size, version/flags, description, ⚠ count), expanded lazily: opening a box that is not decoded yet runs
// ovt_container_expand for that box (a spinner shows meanwhile) and then opens it; `mdat` is never opened. A box
// click selects its bytes, a field click (Field table, right; WI-1.460b) its bits: Hex highlights them at file
// offsets. Tabs: Tracks and Fragments (WI-1.460c), Encryption and HDR (WI-1.460d), Samples (WI-1.460e); Edit list follows (WI-1.460g).

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtCore
import OvtStudio

Item {
    id: panel

    // Set by the dock workspace when it creates the panel item (it passes {"panelId": id}).
    property string panelId: "container"
    readonly property alias boxes: boxes
    readonly property alias boxTree: boxTree
    readonly property alias fieldTree: fieldTree
    readonly property alias boxPane: boxPane
    readonly property alias fieldPane: fieldPane
    readonly property alias tabs: tabs
    readonly property alias tracksTab: tracksTab
    readonly property alias samplesTab: samplesTab
    readonly property alias editListTab: editListTab
    readonly property alias fragmentsTab: fragmentsTab
    readonly property alias encryptionTab: encryptionTab
    readonly property alias hdrTab: hdrTab
    readonly property alias searchField: searchField
    readonly property alias boxMenu: boxMenu
    readonly property alias exportPopup: exportPopup

    // The context menu of one box: Copy JSON, Export box bytes…, Show in Hex, Validate (§11.3.7; WI-1.460f).
    function openBoxMenu(row) {
        boxTree.activeRow = row
        const index = boxTree.modelIndex(Qt.point(0, row))
        boxes.select(index, panelId)
        boxMenu.index = index
        boxMenu.popup()
    }

    Menu {
        id: boxMenu

        palette: OvtStyle.popupPalette

        property var index

        objectName: "containerBoxMenu"
        MenuItem {
            text: qsTr("Copy JSON")
            onTriggered: boxes.copyBoxJson(boxMenu.index)
        }
        MenuItem {
            objectName: "containerCopyCommandItem"
            text: qsTr("Copy as command")
            visible: CommandBuilder.available
            enabled: CommandBuilder.available
            onTriggered: CommandBuilder.copyCommand(panel.panelId, "probe", {"offset": boxes.currentOffset})
        }
        MenuItem {
            objectName: "containerExportBoxItem"
            text: qsTr("Export box bytes…")
            enabled: !boxes.busy
            onTriggered: exportPopup.openFor(boxMenu.index)
        }
        MenuItem {
            text: qsTr("Show in Hex")
            onTriggered: boxes.showBoxInHex(panel.panelId)
        }
        MenuSeparator {}
        MenuItem {
            objectName: "containerValidateItem"
            text: qsTr("Validate")
            enabled: !boxes.busy
            onTriggered: boxes.validate()
        }
    }

    // Export box bytes: a path in a field (no QtQuick.Dialogs), and a question before an existing file is replaced.
    Popup {
        id: exportPopup

        palette: OvtStyle.popupPalette

        property var index
        property alias path: exportPath
        property alias result: exportResult
        property alias replaceDialog: replaceDialog

        function openFor(index) {
            exportPopup.index = index
            exportResult.text = ""
            const dir = StandardPaths.writableLocation(StandardPaths.DocumentsLocation).toString()
            const name = boxes.currentPath.replace(/[\/\[\]]+/g, "_")
            exportPath.text = decodeURIComponent(dir.replace(/^file:\/\//, "")) + "/" + name + ".bin"
            open()
        }
        function submit(replace) {
            exportResult.text = ""
            if (!replace && boxes.fileExists(exportPath.text)) {
                replaceDialog.open()
                return
            }
            if (!boxes.exportBoxBytes(exportPopup.index, exportPath.text, replace))
                exportResult.text = qsTr("The export could not start.")
        }

        objectName: "containerExportPopup"
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(480, parent.width - 2 * OvtStyle.spacing)
        modal: true
        padding: OvtStyle.spacing

        ColumnLayout {
            anchors.fill: parent
            spacing: OvtStyle.spacing
            Label {
                text: qsTr("Export the bytes of %1 to").arg(boxes.currentPath)
                color: OvtStyle.text
            }
            TextField {
                id: exportPath

                objectName: "containerExportPath"
                implicitHeight: OvtStyle.hitHeight(this)
                Layout.fillWidth: true
                Accessible.name: "File path"
                onAccepted: exportPopup.submit(false)
            }
            Label {
                id: exportResult

                objectName: "containerExportResult"
                visible: text !== ""
                color: OvtStyle.textMuted
                Layout.fillWidth: true
                wrapMode: Text.Wrap
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                Button {
                    objectName: "containerExportGo"
                    text: qsTr("Export")
                    enabled: !boxes.busy && exportPath.text !== ""
                    onClicked: exportPopup.submit(false)
                }
                Button {
                    text: qsTr("Close")
                    onClicked: exportPopup.close()
                }
            }
        }

        Dialog {
            id: replaceDialog

            palette: OvtStyle.popupPalette

            objectName: "containerExportReplace"
            parent: Overlay.overlay
            anchors.centerIn: parent
            modal: true
            title: qsTr("Replace file?")
            standardButtons: Dialog.Yes | Dialog.No
            onAccepted: exportPopup.submit(true)
            Label {
                width: 420
                wrapMode: Text.Wrap
                text: qsTr("%1 already exists. Replace it?").arg(exportPath.text)
            }
        }
    }

    Connections {
        target: boxes
        function onExportFinished(ok, path, message) {
            exportResult.text = ok ? qsTr("Saved %1").arg(path) : qsTr("Not saved: %1").arg(message)
        }
    }

    objectName: "containerPanel"
    implicitHeight: 300
    Accessible.name: "Container"

    readonly property var boxColumnWidths: [150, 96, 96, 92, 260, 44]
    readonly property var fieldColumnWidths: [170, 200, 80, 150]
    readonly property var severityColor: ["", "#c58a00", OvtStyle.error, OvtStyle.error]

    ContainerTreeModel {
        id: boxes

        objectName: "containerTree"
        sessions: StreamSessions
        selection: Selection
        jobs: JobsModel
        diagnostics: DiagnosticsModel
        // The children of a box that was not decoded have arrived: open it.
        onExpanded: function (index) {
            const row = boxTree.rowAtIndex(index)
            if (row >= 0)
                boxTree.expand(row)
        }
    }

    function openBox(row) {
        if (boxTree.isExpanded(row)) {
            boxTree.collapse(row)
            return
        }
        // An undecoded box expands in a job first; expanded(index) then opens it.
        if (!boxes.requestExpand(boxTree.modelIndex(Qt.point(0, row))))
            boxTree.expand(row)
    }

    // The §11.8 Container empty states: no file, loading, the load error, or the elementary-stream sentence.
    EmptyState {
        anchors.fill: parent
        visible: boxes.state !== "ready"
        text: boxes.state === "elementary" ? textFor("container")
              : boxes.state === "loading" ? qsTr("Reading the box tree…")
              : boxes.state === "error" ? boxes.errorText
              : qsTr("Open a file to see its boxes.")
    }

    // The Boxes view and the derived tabs (Tracks, Fragments: WI-1.460c; Encryption, HDR: WI-1.460d; Samples: WI-1.460e; Edit list: WI-1.460g).
    TabBar {
        id: tabs

        objectName: "containerTabs"
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        visible: boxes.state === "ready"
        TabButton { text: qsTr("Boxes") }
        TabButton { text: qsTr("Tracks") }
        TabButton { text: qsTr("Samples") }
        TabButton { text: qsTr("Edit list") }
        TabButton { text: qsTr("Fragments") }
        TabButton { text: qsTr("Encryption") }
        TabButton { text: qsTr("HDR") }
    }

    TracksTab {
        id: tracksTab

        anchors.top: tabs.bottom
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        visible: boxes.state === "ready" && tabs.currentIndex === 1
        boxes: boxes
        panelId: panel.panelId
    }

    SamplesTab {
        id: samplesTab

        anchors.top: tabs.bottom
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        visible: boxes.state === "ready" && tabs.currentIndex === 2
        boxes: boxes
        panelId: panel.panelId
        track: tracksTab.track
    }

    EditListTab {
        id: editListTab

        anchors.top: tabs.bottom
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        visible: boxes.state === "ready" && tabs.currentIndex === 3
        boxes: boxes
        panelId: panel.panelId
        track: tracksTab.track
    }

    FragmentsTab {
        id: fragmentsTab

        anchors.top: tabs.bottom
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        visible: boxes.state === "ready" && tabs.currentIndex === 4
        boxes: boxes
        panelId: panel.panelId
        track: tracksTab.track
    }

    EncryptionTab {
        id: encryptionTab

        anchors.top: tabs.bottom
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        visible: boxes.state === "ready" && tabs.currentIndex === 5
        boxes: boxes
        panelId: panel.panelId
        track: tracksTab.track
    }

    HdrTab {
        id: hdrTab

        anchors.top: tabs.bottom
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        visible: boxes.state === "ready" && tabs.currentIndex === 6
        boxes: boxes
        track: tracksTab.track
    }

    ColumnLayout {
        id: boxPane

        anchors.top: tabs.bottom
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        anchors.right: fieldPane.left
        visible: boxes.state === "ready" && tabs.currentIndex === 0
        spacing: 0
        // The column headers are as wide as the tree's columns, which can exceed this side: clip them, so they
        // never run under the field pane's box path and empty-state text.
        clip: true

        // Box search (§11.3.7): a fourcc or a field name; Enter goes to the next loaded match, wrapping.
        TextField {
            id: searchField

            objectName: "containerSearchField"
            Layout.fillWidth: true
            Layout.margins: 4
            placeholderText: qsTr("Find box or field (fourcc or field name)")
            property bool noMatch: false
            onTextChanged: noMatch = false
            onAccepted: noMatch = text.length > 0 && !boxes.findNext(text, panel.panelId)
            Accessible.name: "Find box or field"
        }
        Label {
            objectName: "containerSearchNoMatch"
            Layout.leftMargin: 4
            visible: searchField.noMatch
            text: qsTr("No loaded box or field matches “%1”.").arg(searchField.text)
            color: OvtStyle.textMuted
        }

        Row {
            Layout.fillWidth: true
            Repeater {
                model: [qsTr("Box"), qsTr("Offset"), qsTr("Size"), qsTr("Version / flags"), qsTr("Description"),
                        "⚠"]
                Label {
                    required property string modelData
                    required property int index
                    width: panel.boxColumnWidths[index]
                    leftPadding: 4
                    text: modelData
                    color: OvtStyle.textMuted
                    elide: Text.ElideRight
                }
            }
        }

        TreeView {
            id: boxTree

            objectName: "containerBoxTree"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            reuseItems: true
            boundsBehavior: Flickable.StopAtBounds
            model: boxes
            focus: true
            columnWidthProvider: column => panel.boxColumnWidths[column]
            rowHeightProvider: () => OvtStyle.minHitTarget
            ScrollBar.vertical: ScrollBar {}
            ScrollBar.horizontal: ScrollBar {}

            property int activeRow: -1

            delegate: Rectangle {
                id: cell

                required property TreeView treeView
                required property bool expanded
                required property bool hasChildren
                required property int depth
                required property int row
                required property int column
                required property string display
                required property string toolTip
                required property string path
                required property bool pending
                required property int severity

                readonly property bool selected: path.length > 0 && path === boxes.currentPath
                implicitWidth: 80
                implicitHeight: OvtStyle.minHitTarget
                color: selected ? OvtStyle.highlight
                       : severity >= 2 ? Qt.rgba(0.85, 0.2, 0.2, 0.15)
                       : severity === 1 ? Qt.rgba(0.95, 0.7, 0.1, 0.15) : "transparent"

                Row {
                    anchors.fill: parent
                    anchors.leftMargin: cell.column === 0 ? 4 + cell.depth * 14 : 4
                    spacing: 2

                    TreeArrow {
                        objectName: "containerTreeArrow"
                        anchors.verticalCenter: parent.verticalCenter
                        visible: cell.column === 0
                        opacity: cell.hasChildren && !cell.pending ? 1 : 0
                        expanded: cell.expanded
                        TapHandler {
                            onTapped: panel.openBox(cell.row)
                        }
                    }
                    BusyIndicator {
                        objectName: "containerExpandSpinner"
                        width: 14
                        height: 14
                        anchors.verticalCenter: parent.verticalCenter
                        visible: cell.column === 0 && cell.pending
                        running: visible
                    }
                    Label {
                        anchors.verticalCenter: parent.verticalCenter
                        width: parent.width - 32
                        elide: Text.ElideRight
                        text: cell.display
                        color: cell.selected ? OvtStyle.highlightedText
                               : cell.column === 5 ? panel.severityColor[Math.max(0, cell.severity)] || OvtStyle.text
                               : OvtStyle.text
                    }
                }
                HoverHandler {
                    id: hover
                }
                ToolTip.visible: hover.hovered && cell.toolTip.length > 0
                ToolTip.delay: 500
                ToolTip.text: cell.toolTip
                TapHandler {
                    onTapped: {
                        boxTree.activeRow = cell.row
                        boxTree.forceActiveFocus()
                        boxes.select(boxTree.modelIndex(Qt.point(0, cell.row)), panel.panelId)
                    }
                    onDoubleTapped: panel.openBox(cell.row)
                }
                // Right-click (long press on touch): the box's context menu (§11.3.7; WI-1.460f).
                ContextMenuArea {
                    onRequested: (x, y) => panel.openBoxMenu(cell.row)
                }
            }

            // ← / → collapse and expand the active row (§11.4.3: panel-local keys win while the panel has focus); claimed
            // here so that the window shortcut of Next / Previous frame does not take them (WI-1.469).
            Keys.onShortcutOverride: event => {
                if (activeRow >= 0 && event.modifiers === Qt.NoModifier
                        && (event.key === Qt.Key_Left || event.key === Qt.Key_Right))
                    event.accepted = true
            }

            Keys.onPressed: event => {
                if (activeRow < 0)
                    return
                if (event.key === Qt.Key_Left) {
                    collapse(activeRow)
                    event.accepted = true
                } else if (event.key === Qt.Key_Right) {
                    if (!isExpanded(activeRow))
                        panel.openBox(activeRow)
                    event.accepted = true
                }
            }
        }
    }

    // Right: the Field table of the current box, with the "hex" and "payload" buttons (WI-1.460b).
    ColumnLayout {
        id: fieldPane

        anchors.top: tabs.bottom
        anchors.bottom: parent.bottom
        anchors.right: parent.right
        width: Math.min(420, panel.width / 2)
        visible: boxes.state === "ready" && tabs.currentIndex === 0
        spacing: OvtStyle.spacing

        Label {
            Layout.fillWidth: true
            Layout.leftMargin: 4
            text: boxes.currentPath.length > 0 ? boxes.currentPath : qsTr("Select a box to see its fields.")
            color: boxes.currentPath.length > 0 ? OvtStyle.text : OvtStyle.textMuted
            elide: Text.ElideMiddle
        }

        Label {
            Layout.leftMargin: 4
            visible: boxes.fields.undecoded
            text: qsTr("fields: not decoded (unknown box)")
            color: OvtStyle.textMuted
        }

        TreeView {
            id: fieldTree

            objectName: "containerFieldTable"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            reuseItems: true
            boundsBehavior: Flickable.StopAtBounds
            model: boxes.fields
            property int activeRow: -1
            columnWidthProvider: column => panel.fieldColumnWidths[column]
            rowHeightProvider: () => OvtStyle.minHitTarget
            ScrollBar.vertical: ScrollBar {}
            ScrollBar.horizontal: ScrollBar {}

            // As in the Boxes tree: ← / → collapse and expand the active field and are claimed from the window's Next /
            // Previous frame shortcut while the table has focus (§11.4.3, WI-1.469).
            Keys.onShortcutOverride: event => {
                if (activeRow >= 0 && event.modifiers === Qt.NoModifier
                        && (event.key === Qt.Key_Left || event.key === Qt.Key_Right))
                    event.accepted = true
            }
            Keys.onPressed: event => {
                if (activeRow < 0 || event.modifiers !== Qt.NoModifier)
                    return
                if (event.key === Qt.Key_Left) {
                    collapse(activeRow)
                    event.accepted = true
                } else if (event.key === Qt.Key_Right) {
                    expand(activeRow)
                    event.accepted = true
                }
            }
            onModelChanged: activeRow = -1
            Connections {
                target: boxes.fields
                function onModelReset() { fieldTree.activeRow = -1 }
            }

            delegate: Rectangle {
                id: fieldCell

                required property TreeView treeView
                required property bool expanded
                required property bool hasChildren
                required property int depth
                required property int row
                required property int column
                required property string display
                required property string path

                readonly property bool selected: Selection.containerField && path === Selection.fieldPath
                implicitWidth: 80
                implicitHeight: OvtStyle.minHitTarget
                color: selected ? OvtStyle.highlight : "transparent"

                Row {
                    anchors.fill: parent
                    anchors.leftMargin: fieldCell.column === 0 ? 4 + fieldCell.depth * 14 : 4
                    spacing: 2

                    TreeArrow {
                        objectName: "containerFieldArrow"
                        anchors.verticalCenter: parent.verticalCenter
                        visible: fieldCell.column === 0
                        opacity: fieldCell.hasChildren ? 1 : 0
                        expanded: fieldCell.expanded
                        TapHandler {
                            onTapped: fieldCell.treeView.toggleExpanded(fieldCell.row)
                        }
                    }
                    Label {
                        anchors.verticalCenter: parent.verticalCenter
                        width: parent.width - 18
                        elide: Text.ElideRight
                        text: fieldCell.display
                        color: fieldCell.selected ? OvtStyle.highlightedText : OvtStyle.text
                    }
                }
                TapHandler {
                    onTapped: {
                        fieldTree.activeRow = fieldCell.row
                        fieldTree.forceActiveFocus()
                        boxes.fields.select(fieldTree.modelIndex(Qt.point(0, fieldCell.row)), panel.panelId)
                    }
                    onDoubleTapped: fieldCell.treeView.toggleExpanded(fieldCell.row)
                }
            }
        }

        RowLayout {
            Layout.margins: OvtStyle.spacing
            spacing: OvtStyle.spacing
            visible: boxes.currentPath.length > 0

            Button {
                id: hexButton

                objectName: "containerHexButton"
                implicitHeight: OvtStyle.hitHeight(this)
                text: qsTr("hex")
                contentItem: ArrowLabel { control: hexButton }
                onClicked: boxes.showBoxInHex(panel.panelId)
                Accessible.name: "Show the box in Hex"
            }
            Button {
                id: payloadButton

                objectName: "containerPayloadButton"
                implicitHeight: OvtStyle.hitHeight(this)
                visible: boxes.payloadSize > 0
                text: qsTr("raw payload %1 B").arg(boxes.payloadSize)
                contentItem: ArrowLabel { control: payloadButton }
                onClicked: boxes.showPayloadInHex(panel.panelId)
                Accessible.name: "Show the undecoded payload in Hex"
            }
        }
    }

    // A button's text followed by a drawn "▸" (#1863: Android's fonts have no U+25B8).
    component ArrowLabel: Row {
        required property var control

        spacing: 4
        Label {
            anchors.verticalCenter: parent.verticalCenter
            text: control.text
            font: control.font
            color: control.enabled ? OvtStyle.text : OvtStyle.textDisabled
        }
        TreeArrow {
            anchors.verticalCenter: parent.verticalCenter
            color: control.enabled ? OvtStyle.text : OvtStyle.textDisabled
        }
    }

    // Copy as JSON (Ctrl+Shift+C, WI-2.488c): the active box (the first box when none was clicked) as its `BoxNode` table.
    function copyJson() {
        const row = boxTree.activeRow >= 0 && boxTree.activeRow < boxTree.rows ? boxTree.activeRow : 0
        return CopyAsJson.copyRecord(panelId, boxes.boxTableJson(boxTree.modelIndex(Qt.point(0, row))))
    }
}
