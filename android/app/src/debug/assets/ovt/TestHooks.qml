// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.577b (chapter 14 §14.10.4 steps 3b and 4; #2053): the read-outs of the Android smoke test. This file is in the
// DEBUG source set's assets (android/app/src/debug/assets/ovt/), so a release APK does not contain it, and nothing of
// it is in the app's QML: AndroidShell.qml loads this fixed asset URL when `debugHooks` is on, which only debuggable builds can set.
//
// It reads the LIVE panels of the panel layout, the ones DockWorkspace.panelItem() hands to the user (the layout
// itself is `layoutForTest` = "panels", written by the test): the Container panel's box model, the Syntax panel's
// tree and the Hex panel's highlight. Values (one `name=value` per line) are in `values`, which AndroidShell exposes
// as `debugHookValues`; a request is the `request` text "<name>:<sequence>" (`debugHookRequest`):
//   containerBoxes=<top-level box types, comma separated>       step 3b
//   hexHighlight=<first byte of the Hex view's highlighted span>  step 4 (absent while nothing is highlighted)
//   spsNode=<unit index>:<node path>:<bit offset>                   the node selectFirstSps selected
//   spsUnit=<unit index>                                            the first SPS unit (-1: none)
// selectFirstSps: selects the first node of the first SPS unit in the Syntax panel's tree through
// SyntaxTreeModel.select(), the call a tap on that row makes (Selection.setField). It does not touch the Hex view.
import QtQuick
import OvtStudio

Item {
    id: hooks

    // Set by AndroidShell's Loader.
    property var workspace: null
    property string request: ""
    property string values: ""
    property string selected: ""
    property int spsUnit: -1

    readonly property int boxPathRole: Qt.UserRole + 1 // ContainerTreeModel::PathRole
    readonly property int nodePathRole: Qt.UserRole + 3 // SyntaxTreeModel::PathRole
    readonly property int nodeBitOffsetRole: Qt.UserRole + 4 // SyntaxTreeModel::BitOffsetRole

    function panel(id) {
        if (workspace === null)
            return null
        DockModel.openPanel(id)
        return workspace.panelItem(id)
    }

    function topLevelBoxes() {
        const p = panel("container")
        if (p === null || p.boxes === undefined)
            return ""
        const model = p.boxes
        const names = []
        for (let row = 0; row < model.rowCount(); ++row) {
            const path = String(model.data(model.index(row, 0), boxPathRole))
            names.push(path.replace(/\[\d+\]$/, ""))
        }
        return names.join(",")
    }

    function firstSpsUnit(tree) {
        const count = tree.unitCount
        for (let unit = 0; unit < count; ++unit) {
            tree.unitIndex = unit
            if (/^#\d+ seq_parameter_set_rbsp$/.test(tree.unitLabel)) // H.264 NAL type 7, core/src/syntax/h264/nal_header.cpp
                return unit
        }
        return -1
    }

    // The first units' labels ("#<index> <type name>"), for the failure message when no SPS is found.
    function unitLabels(tree) {
        const labels = []
        const keep = tree.unitIndex
        for (let unit = 0; unit < Math.min(tree.unitCount, 8); ++unit) {
            tree.unitIndex = unit
            labels.push(tree.unitLabel)
        }
        tree.unitIndex = keep
        return labels.join("|")
    }

    property bool selectPending: false

    // Called by the request and again on each tick until it succeeds: the unit's tree may be parsed after the unit is
    // shown, so row 0 can be missing at first.
    function selectFirstSps() {
        panel("hex") // the Hex view exists before the selection, as it does for a user with the panel open
        const p = panel("syntax")
        if (p === null || p.syntaxTree === undefined) {
            selected = "-1:no syntax panel"
            return
        }
        const tree = p.syntaxTree
        const unit = spsUnit >= 0 ? spsUnit : firstSpsUnit(tree)
        spsUnit = unit
        if (unit < 0) {
            selected = "-1:units " + tree.unitCount + ":" + unitLabels(tree)
            return
        }
        if (tree.unitIndex !== unit)
            tree.unitIndex = unit
        const index = tree.index(0, 0)
        if (!index.valid || tree.nodeCount === 0) {
            selectPending = true // the tree of the unit is not there yet
            selected = "-1:no node yet, nodeCount " + tree.nodeCount + " state " + tree.state
            return
        }
        selectPending = false
        selected = unit + ":" + tree.data(index, nodePathRole) + ":" + tree.data(index, nodeBitOffsetRole)
        tree.select(index, "syntax")
    }

    function highlight() {
        const p = panel("hex")
        if (p === null || p.hex === undefined)
            return ""
        const span = p.hex.highlightedBitSpan
        return span.firstByte === undefined ? "" : String(span.firstByte)
    }

    onRequestChanged: {
        if (request.indexOf("selectFirstSps:") === 0) {
            selectPending = false
            spsUnit = -1
            selectFirstSps()
        }
    }

    Timer {
        interval: 250
        repeat: true
        running: hooks.workspace !== null
        onTriggered: {
            if (hooks.selectPending)
                hooks.selectFirstSps()
            const lines = ["containerBoxes=" + hooks.topLevelBoxes(), "spsUnit=" + hooks.spsUnit,
                           "spsNode=" + hooks.selected]
            const first = hooks.highlight()
            if (first.length > 0)
                lines.push("hexHighlight=" + first)
            hooks.values = lines.join("\n")
        }
    }
}
