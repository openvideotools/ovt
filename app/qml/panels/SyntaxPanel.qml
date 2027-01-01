// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Syntax panel (chapter 11 §11.3.4, WI-1.457): the header syntax of the selected unit as a tree with spec names,
// values (Dec|Hex), descriptors, bit spans, derived values and spec references. The filter box filters off-thread
// (SyntaxFilterProxy, 150 ms debounce; matches are expanded); Expand all / Collapse all / Expand to level N; a click
// sets Selection.setField so that Hex highlights the bits; right-click copies the value, the row or the subtree as
// JSON. Keys: ←/→ collapse/expand, `*` expands the subtree, Ctrl+F focuses the filter. Labels are SyntaxNode.name,
// untranslated (FR-GUI-102). The TreeView is virtualised (FR-GUI-013). All of it is computed in the models.

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

Item {
    id: panel

    // The StreamIndexModel of the open file (null: empty panel).
    property var streamIndex: null
    property string panelId: "syntax"
    // Off inside the player's Info sheet (§11.5.8 item 4): no tooltip, row menu or spec reference popup.
    property bool popups: true
    readonly property alias syntaxTree: syntaxTree
    readonly property alias filter: filter
    readonly property alias tree: tree
    readonly property alias rowMenu: rowMenu

    objectName: "syntaxPanel"
    implicitHeight: 300
    Accessible.name: "Syntax"

    readonly property var columnWidths: [260, 110, 64, 96, 200, 120]
    // SyntaxTreeModel::ColSpec.
    readonly property int specColumn: 5
    readonly property var severityIcon: ["", "⚠", "✖", "✖"]

    SyntaxTreeModel {
        id: syntaxTree

        objectName: "syntaxTree"
        streamIndex: panel.streamIndex
        selection: Selection
        sessions: StreamSessions
    }

    SyntaxFilterProxy {
        id: filter

        tree: syntaxTree
        // Matches are expanded automatically (§11.3.4).
        onFilterApplied: if (filterText.length > 0) tree.expandRecursively()
    }

    function sourceAt(row) {
        return filter.sourceIndex(tree.modelIndex(Qt.point(0, row)))
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: OvtStyle.spacing

        // One row when it fits; on a narrow panel the buttons take a second row, so nothing runs off the panel
        // (the Pixel Fold, WI-A.453b). Only implicit widths decide, so the switch cannot feed back into itself.
        GridLayout {
            id: toolRows

            readonly property bool stacked: panel.width < unitRow.wantedWidth + buttonRow.oneLineWidth + columnSpacing

            Layout.fillWidth: true
            columns: stacked ? 1 : 2
            columnSpacing: OvtStyle.spacing
            rowSpacing: OvtStyle.spacing

            RowLayout {
                id: unitRow

                // The unit box, a short name and a usable filter.
                readonly property real wantedWidth: unitSpin.implicitWidth + 260 + 200 + 2 * spacing

                Layout.fillWidth: true
                spacing: OvtStyle.spacing

                OvtSpinBox {
                    id: unitSpin

                    implicitHeight: OvtStyle.hitHeight(this)
                    objectName: "syntaxUnitSpin"
                    from: 0
                    to: Math.max(0, syntaxTree.unitCount - 1)
                    enabled: syntaxTree.unitCount > 0
                    value: Math.max(0, syntaxTree.unitIndex)
                    editable: true
                    onValueModified: Selection.selectUnit(value, panel.panelId)
                    Accessible.name: "Unit"
                }
                // The unit box comes first and the name after it, elided: with the name first the box moved with every
                // unit and a long name pushed it off the panel (Pixel Fold, WI-A.453b).
                Label {
                    objectName: "syntaxUnit"
                    text: syntaxTree.unitIndex < 0 ? qsTr("Unit: none") : qsTr("Unit: %1").arg(syntaxTree.unitLabel)
                    // Up to 260 px of the name, then an ellipsis; the filter takes the rest and is never pushed out.
                    elide: Text.ElideRight
                    // A fill item that never grows past its preferred width: a fixed-width item would not shrink. The
                    // layout rounds widths down to whole pixels, so the width is rounded up first, or a name that fits
                    // would still be elided.
                    Layout.fillWidth: true
                    Layout.preferredWidth: Math.min(Math.ceil(implicitWidth), 260)
                    Layout.maximumWidth: Math.min(Math.ceil(implicitWidth), 260)
                    Layout.minimumWidth: Math.min(implicitWidth, OvtStyle.minHitTarget)

                    // §11.3.4: double-click a VCL unit → seek to its frame.
                    TapHandler {
                        onDoubleTapped: syntaxTree.seekToFrame()
                    }
                }
                TextField {
                    id: filterField

                    implicitHeight: OvtStyle.hitHeight(this)
                    objectName: "syntaxFilter"
                    Layout.fillWidth: true
                    Layout.minimumWidth: 120
                    placeholderText: qsTr("Filter: name, value or name == value")
                    onTextChanged: filter.filterText = text
                    Accessible.name: "Syntax filter"
                }
            }
            // A Flow, so that on a narrow dock (307 px, the default right area of a 1280 px window) the buttons wrap
            // instead of widening the whole tool area past the panel.
            Flow {
                id: buttonRow

                readonly property real oneLineWidth: {
                    let w = 0
                    for (let i = 0; i < children.length; ++i) {
                        if (children[i].visible)
                            w += children[i].implicitWidth + spacing
                    }
                    return Math.max(0, w - spacing)
                }

                Layout.fillWidth: toolRows.stacked
                Layout.preferredWidth: oneLineWidth
                spacing: OvtStyle.spacing

                Button {
                    implicitHeight: OvtStyle.hitHeight(this)
                    implicitWidth: OvtStyle.hitWidth(this)
                    text: qsTr("Expand all")
                    onClicked: tree.expandRecursively()
                }
                Button {
                    implicitHeight: OvtStyle.hitHeight(this)
                    implicitWidth: OvtStyle.hitWidth(this)
                    text: qsTr("Collapse all")
                    onClicked: tree.collapseRecursively()
                }
                OvtSpinBox {
                    id: levelSpin

                    implicitHeight: OvtStyle.hitHeight(this)
                    objectName: "syntaxLevel"
                    from: 1
                    to: 16
                    value: 2
                    Accessible.name: "Expand to level"
                }
                Button {
                    objectName: "syntaxExpandToLevel"  // the syntax_tree_hex_selected screenshot scene clicks it (WI-1.576)
                    implicitHeight: OvtStyle.hitHeight(this)
                    implicitWidth: OvtStyle.hitWidth(this)
                    text: qsTr("Expand to level")
                    onClicked: {
                        tree.collapseRecursively()
                        tree.expandRecursively(-1, levelSpin.value)
                    }
                }
                Button {
                    implicitHeight: OvtStyle.hitHeight(this)
                    implicitWidth: OvtStyle.hitWidth(this)
                    objectName: "syntaxHex"
                    text: syntaxTree.hexValues ? "Hex" : "Dec"
                    checkable: true
                    checked: syntaxTree.hexValues
                    onToggled: syntaxTree.hexValues = checked
                    Accessible.name: "Show values in hexadecimal"
                }
                Button {
                    implicitHeight: OvtStyle.hitHeight(this)
                    implicitWidth: OvtStyle.hitWidth(this)
                    text: qsTr("Copy JSON")
                    enabled: syntaxTree.nodeCount > 0
                    onClicked: panel.copy(syntaxTree.subtreeJson(syntaxTree.indexOfRow(0)))
                }
            }
        }

        HorizontalHeaderView {
            Layout.fillWidth: true
            syncView: tree
            clip: true
            model: ["Name", "Value", "Descr", "Bits (off:len)", "Derived / enum", "Spec"]
        }

        Label {
            visible: syntaxTree.nodeCount === 0
            text: syntaxTree.unitIndex < 0 ? qsTr("Select a unit to see its syntax") : qsTr("This unit records no syntax")
            color: OvtStyle.textMuted
            Layout.alignment: Qt.AlignHCenter
        }

        TreeView {
            id: tree

            objectName: "syntaxTreeView"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            reuseItems: true
            boundsBehavior: Flickable.StopAtBounds
            model: filter
            focus: true
            columnWidthProvider: column => panel.columnWidths[column]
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
                required property string specRef
                required property int severity
                required property string diagnosticText

                readonly property bool selected: !Selection.containerField && path === Selection.fieldPath && path.length > 0
                implicitWidth: 80
                implicitHeight: OvtStyle.minHitTarget
                // Diagnostics tint the row (§11.4.5).
                color: selected ? OvtStyle.highlight
                       : severity >= 2 ? Qt.rgba(0.85, 0.2, 0.2, 0.15)
                       : severity === 1 ? Qt.rgba(0.95, 0.7, 0.1, 0.15) : "transparent"

                Row {
                    anchors.fill: parent
                    anchors.leftMargin: cell.column === 0 ? 4 + cell.depth * 14 : 4
                    spacing: 2

                    TreeArrow {
                        objectName: "syntaxTreeArrow"
                        anchors.verticalCenter: parent.verticalCenter
                        visible: cell.column === 0
                        opacity: cell.hasChildren ? 1 : 0
                        expanded: cell.expanded
                        TapHandler {
                            onTapped: cell.treeView.toggleExpanded(cell.row)
                        }
                    }
                    Label {
                        objectName: "syntaxDiagnosticIcon"
                        anchors.verticalCenter: parent.verticalCenter
                        visible: cell.column === 0 && cell.severity >= 1
                        text: panel.severityIcon[Math.max(0, cell.severity)]
                        color: cell.severity >= 2 ? OvtStyle.error : "#c58a00"
                        HoverHandler {
                            id: iconHover
                        }
                        ToolTip.visible: panel.popups && iconHover.hovered
                        ToolTip.text: cell.diagnosticText
                    }
                    Label {
                        anchors.verticalCenter: parent.verticalCenter
                        width: parent.width - 32
                        elide: Text.ElideRight
                        text: cell.display
                        color: cell.selected ? OvtStyle.highlightedText : OvtStyle.text
                    }
                }
                HoverHandler {
                    id: hover
                }
                // FR-SYN-017: spec_ref, descriptor and the glossary sentence; nothing else.
                readonly property bool tipVisible: panel.popups && hover.hovered && toolTip.length > 0 && !iconHover.hovered
                ToolTip.visible: tipVisible
                ToolTip.delay: 500
                ToolTip.text: cell.toolTip
                TapHandler {
                    onTapped: {
                        tree.activeRow = cell.row
                        tree.forceActiveFocus()
                        syntaxTree.select(panel.sourceAt(cell.row), panel.panelId)
                        // The Spec column opens the spec reference popup (§11.3.4, WI-1.467).
                        if (panel.popups && cell.column === panel.specColumn)
                            specRefPopup.open(cell.specRef, cell)
                    }
                    onDoubleTapped: cell.treeView.toggleExpanded(cell.row)
                }
                ContextMenuArea {
                    enabled: panel.popups
                    onRequested: (x, y) => panel.openRowMenu(cell.row, cell)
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
                    expand(activeRow)
                    event.accepted = true
                } else if (event.text === "*") {
                    expandRecursively(activeRow)
                    event.accepted = true
                }
            }
        }
    }

    Menu {
        id: rowMenu

        palette: OvtStyle.popupPalette

        property int row: -1
        property string specRef: ""
        property Item anchorCell: null

        function openFor(r, ref, cell) {
            row = r
            specRef = ref
            anchorCell = cell
            popup()
        }

        MenuItem {
            text: qsTr("Copy value")
            onTriggered: panel.copy(syntaxTree.valueText(panel.sourceAt(rowMenu.row)))
        }
        MenuItem {
            text: qsTr("Copy row")
            onTriggered: panel.copy(syntaxTree.rowText(panel.sourceAt(rowMenu.row)))
        }
        MenuItem {
            text: qsTr("Copy subtree JSON")
            onTriggered: panel.copy(syntaxTree.subtreeJson(panel.sourceAt(rowMenu.row)))
        }
        MenuItem {
            objectName: "syntaxCopyCommandItem"
            text: qsTr("Copy as command")
            visible: CommandBuilder.available
            enabled: CommandBuilder.available
            onTriggered: CommandBuilder.copyCommand(panel.panelId, "syntax")
        }
        MenuItem {
            text: qsTr("Show in Hex")
            onTriggered: syntaxTree.select(panel.sourceAt(rowMenu.row), panel.panelId)
        }
        MenuItem {
            objectName: "goToSpecRef"
            text: qsTr("Go to spec ref")
            enabled: rowMenu.specRef.length > 0
            onTriggered: specRefPopup.open(rowMenu.specRef, rowMenu.anchorCell)
        }
    }

    SpecRefPopup {
        id: specRefPopup
    }

    function openRowMenu(row, cell) {
        rowMenu.openFor(row, cell.specRef, cell)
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

    Shortcut {
        sequence: StandardKey.Find
        enabled: panel.activeFocus || tree.activeFocus || filterField.activeFocus
        onActivated: filterField.forceActiveFocus()
    }

    // Copy as JSON (Ctrl+Shift+C, WI-2.488c): the subtree of the active row, else of the root (the whole unit).
    function copyJson() {
        const row = tree.activeRow >= 0 && tree.activeRow < tree.rows ? tree.activeRow : 0
        return CopyAsJson.copyRecord(panelId, syntaxTree.subtreeJson(sourceAt(row)))
    }
}
