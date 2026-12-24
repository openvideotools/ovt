// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-A.453b acceptance test 1 (chapter 11 §11.5.4): Given every panel open at 900 dp width with the touch layout,
// Then every visible control is at least 48 x 48 dip. The Picture panel is scanned by tst_touch.qml (part a). The
// panels are opened without a file, so the scan covers the controls that exist then; controls that appear with
// content (list delegates) are scanned by the delegates' own heights, which the panels give with OvtStyle.hitHeight.

import QtQuick
import QtQuick.Controls
import QtQuick.Window
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "A11y"
    when: windowShown

    QtObject {
        id: fakeActions

        signal activated(string id)

        function isEnabled(id) { return false }
        function shortcutText(id) { return "" }
        function trigger(id) {}
    }

    // One entry per non-Picture panel of the dock registry (AppShell.qml panelComponents).
    Component { id: bookmarks; BookmarksPanel {} }
    Component { id: diagnostics; DiagnosticsPanel {} }
    Component { id: displayCaps; DisplayCapsPanel {} }
    Component { id: hdr; HdrPanel {} }
    Component { id: histogram; HistogramPanel {} }
    Component { id: legend; LegendPanel {} }
    Component { id: hex; HexPanel { shellActions: fakeActions } }
    Component { id: refGraph; RefGraphPanel {} }
    Component { id: statistics; StatisticsPanel {} }
    Component { id: syntax; SyntaxPanel {} }
    Component { id: timeline; TimelinePanel {} }
    Component { id: units; UnitListPanel {} }

    Component {
        id: stageComponent

        Window {
            width: 900
            height: 700
            visible: true
        }
    }

    function init() {
        Platform.widthDp = 900
        OvtStyle.touch = true
    }
    function cleanup() {
        Platform.widthDp = 1280
        OvtStyle.touch = Qt.platform.os === "android"
    }

    // By properties, not instanceof: a style's Button is a Button_QMLTYPE that "instanceof AbstractButton" does not match
    // in every Qt version. AbstractButton: checkable + down; ComboBox: popup; SpinBox: stepSize + editable; TextField:
    // placeholderText.
    function isControl(item) {
        return (item.checkable !== undefined && item.down !== undefined) || item.popup !== undefined
                || (item.stepSize !== undefined && item.editable !== undefined) || item.placeholderText !== undefined
    }

    function collectControls(item, found) {
        if (!item.visible)
            return
        if (isControl(item))
            found.push(item)
        for (let i = 0; i < item.children.length; ++i)
            collectControls(item.children[i], found)
    }


    // A short outline of the item tree (class, visibility, size) for the failure message.
    function describe(item, depth) {
        let text = "\n" + " ".repeat(depth) + item + " v=" + item.visible + " " + item.width + "x" + item.height
        if (depth < 4) {
            for (let i = 0; i < item.children.length && i < 8; ++i)
                text += describe(item.children[i], depth + 1)
        }
        return text
    }

    function scan(component, name, prepare) {
        const stage = createTemporaryObject(stageComponent, null)
        verify(stage !== null)
        const panel = component.createObject(stage.contentItem, {width: 900, height: 700})
        verify(panel !== null, name + " did not load: " + component.errorString())
        if (prepare)
            prepare(panel)
        waitForRendering(panel)
        wait(50)
        const found = []
        collectControls(panel, found)
        verify(found.length > 0, name + " has no controls; " + describe(panel, 0))
        for (const control of found) {
            verify(control.height >= 48, name + " " + control + " " + control.objectName + " " + control.text + " height "
                   + control.height)
            verify(control.width >= 48, name + " " + control + " " + control.objectName + " " + control.text + " width "
                   + control.width)
        }
        stage.destroy()
    }

    function test_at1_every_panel_has_48dip_targets_data() {
        return [
            {tag: "bookmarks", component: bookmarks},
            {tag: "diagnostics", component: diagnostics},
            {tag: "display_caps", component: displayCaps},
            {tag: "hdr", component: hdr},
            {tag: "histogram", component: histogram},
            {tag: "overlay_legend", component: legend},
            {tag: "hex", component: hex, prepare: function (panel) {
                // The controls of the Hex panel show once it has bytes (hex.hasSource).
                panel.hex.openBytes("hex panel a11y scan, some bytes to show\n".repeat(40))
                tryVerify(function () { return panel.table.visible })
            }},
            {tag: "ref_graph", component: refGraph},
            {tag: "statistics", component: statistics},
            {tag: "syntax", component: syntax},
            {tag: "timeline", component: timeline},
            {tag: "units", component: units},
        ]
    }

    function test_at1_every_panel_has_48dip_targets(data) {
        compare(OvtStyle.minHitTarget, 48)
        scan(data.component, data.tag, data.prepare)
    }
}
