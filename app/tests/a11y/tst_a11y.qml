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

    // WI-A.453c acceptance tests 1-3: the shell chrome on touch. At 900 and 840 dp (two-pane) the menu bar gives
    // way to the compact bar's "☰ Menu" button and the toolbar keeps its priority controls plus the "⋯" overflow;
    // every visible control of the toolbar, compact bar and status bar is >= 48 dp, and so are the items of both
    // menus. At 1300 dp the menu bar returns and its titles are >= 48 dp too.
    Component {
        id: androidShell

        AndroidShell {}
    }

    function scanItems(items, name) {
        const found = []
        for (const item of items)
            collectControls(item, found)
        verify(found.length > 0, name + " has no controls")
        for (const control of found) {
            verify(control.height >= 48, name + " " + control + " " + control.objectName + " " + control.text
                   + " height " + control.height)
            verify(control.width >= 48, name + " " + control + " " + control.objectName + " " + control.text
                   + " width " + control.width)
        }
        return found
    }

    function checkMenuItems(menu, name) {
        verify(menu.count > 0, name + " is empty")
        for (let i = 0; i < menu.count; ++i) {
            const item = menu.itemAt(i)
            if (item && item.visible && item.text !== undefined && item.text !== "")
                verify(item.height >= 48, name + " item " + item.text + " height " + item.height)
        }
    }

    function test_shell_chrome_has_48dip_targets() {
        compare(OvtStyle.minHitTarget, 48)
        const stage = createTemporaryObject(stageComponent, null)
        verify(stage !== null)
        const shell = androidShell.createObject(stage.contentItem, {width: 900, height: 700})
        verify(shell !== null, androidShell.errorString())
        shell.shellItem.compactEnabled = true
        Platform.widthDp = 900
        tryCompare(shell.shellItem, "layoutClass", "two")
        const menuBar = findChild(shell, "menuBar")
        tryVerify(function () { return !menuBar.visible })
        const toolBar = findChild(shell, "toolBar")
        const compactBar = findChild(shell, "compactBar")
        waitForRendering(shell)
        // The toolbar row fits the window: its controls need no more than the toolbar's width.
        const row = findChild(toolBar, "toolRow")
        verify(row.implicitWidth <= row.width + 0.5, "toolbar row needs " + row.implicitWidth + " of " + row.width)
        verify(!findChild(toolBar, "toolbarOpenReference").visible)
        scanItems([toolBar, compactBar, shell.footer], "chrome at 900 dp")

        // The overflow and the main menu: 48 dp items.
        const overflow = findChild(toolBar, "toolOverflow")
        verify(overflow.visible)
        overflow.clicked()
        const overflowMenu = findChild(toolBar, "toolOverflowMenu")
        tryVerify(function () { return overflowMenu.opened })
        checkMenuItems(overflowMenu, "overflow menu")
        overflowMenu.close()
        const menuButton = findChild(compactBar, "menuButton")
        verify(menuButton.visible)
        menuButton.clicked()
        const mainMenu = shell.shellItem.dockWorkspace.parent.mainMenu
        tryVerify(function () { return mainMenu && mainMenu.opened })
        compare(mainMenu.count, 8)
        checkMenuItems(mainMenu, "main menu")
        checkMenuItems(mainMenu.menuAt(0), "File menu")
        // A tap on "File" opens the File menu beside it and keeps the main menu open (Pixel Fold, 2026-12-22: the
        // non-cascading submenu Qt picks on Android closed everything). A touch tap, then a mouse click.
        verify(mainMenu.cascade && mainMenu.menuAt(0).cascade)
        const fileItem = mainMenu.itemAt(0)
        waitForRendering(fileItem)
        touchEvent(fileItem).press(0, fileItem, fileItem.width / 2, fileItem.height / 2).commit()
        touchEvent(fileItem).release(0, fileItem, fileItem.width / 2, fileItem.height / 2).commit()
        tryVerify(function () { return mainMenu.menuAt(0).opened }, 2000, "a tap on File opened no submenu")
        verify(mainMenu.opened, "a tap on File closed the main menu")
        mainMenu.menuAt(0).close()
        tryVerify(function () { return !mainMenu.menuAt(0).opened })
        mouseClick(fileItem)
        tryVerify(function () { return mainMenu.menuAt(0).opened }, 2000, "a click on File opened no submenu")
        verify(mainMenu.opened, "a click on File closed the main menu")
        mainMenu.close()

        // 840 dp (AT2): still two-pane; the toolbar row fits and the menu bar is the one "☰ Menu" button.
        stage.width = 840
        shell.width = 840
        Platform.widthDp = 840
        tryCompare(shell.shellItem, "layoutClass", "two")
        waitForRendering(shell)
        verify(!menuBar.visible)
        verify(menuButton.visible)
        compare(menuButton.text, "Menu")
        verify(row.implicitWidth <= row.width + 0.5, "toolbar row needs " + row.implicitWidth + " of " + row.width)
        verify(findChild(toolBar, "hdrOutputButton").visible)
        scanItems([toolBar, compactBar, shell.footer], "chrome at 840 dp")

        // Wide: the menu bar is back with 48 dp titles, and the full toolbar row.
        stage.width = 1300
        shell.width = 1300
        Platform.widthDp = 1300
        tryCompare(shell.shellItem, "layoutClass", "three")
        tryVerify(function () { return menuBar.visible })
        verify(findChild(toolBar, "toolbarOpenReference").visible)
        verify(!findChild(toolBar, "toolOverflow").visible)
        waitForRendering(shell)
        scanItems([menuBar], "menu bar at 1300 dp")
        shell.destroy()
    }
}
