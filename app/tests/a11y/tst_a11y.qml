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
    Component { id: streamInfo; StreamInfoPanel {} }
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

    // The Android cases scan the panel layout's chrome (§11.5.2), so each case starts in it; below 1200 dp the player
    // layout is the default (WI-A.460), and test_player_controls_have_48dip_targets switches to it for its own scan.
    // cleanup() puts back the value init() found (unset reads as the default, "player").
    property var layoutBefore: null

    function init() {
        Platform.widthDp = 900
        OvtStyle.touch = true
        layoutBefore = Settings.value("android", "layout", null)
        Settings.setValue("android", "layout", "panels")
    }
    function cleanup() {
        Platform.widthDp = 1280
        OvtStyle.touch = Qt.platform.os === "android"
        Settings.setValue("android", "layout", layoutBefore === null || layoutBefore === undefined ? "player"
                                                                                                 : layoutBefore)
        Project.closeAll()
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

    // A control and, for a SpinBox, its two step buttons: the style draws them as separate small arrows inside the
    // box, so a 48 dp box alone said nothing about them (24 x 12 dp each on the Pixel Fold, WI-A.453b).
    function checkTarget(control, name) {
        const label = name + " " + control + " " + control.objectName + " " + control.text
        verify(control.height >= 48, label + " height " + control.height)
        verify(control.width >= 48, label + " width " + control.width)
        for (const part of [control.up, control.down]) {
            if (part === undefined || part === null || !part.indicator || !part.indicator.visible)
                continue
            verify(part.indicator.height >= 48, label + " step button height " + part.indicator.height)
            verify(part.indicator.width >= 48, label + " step button width " + part.indicator.width)
        }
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
        for (const control of found)
            checkTarget(control, name)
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
            {tag: "stream_info", component: streamInfo, prepare: function (panel) {
                // The Copy buttons show once a stream is summarised.
                panel.model.showGroups([{title: "Stream", rows: [{key: "Codec", value: "H.265", link: "", tip: ""}]}])
                tryVerify(function () { return panel.visible && panel.model.state === "ready" })
            }},
            {tag: "syntax", component: syntax},
            {tag: "timeline", component: timeline},
            {tag: "units", component: units},
        ]
    }

    function test_at1_every_panel_has_48dip_targets(data) {
        compare(OvtStyle.minHitTarget, 48)
        scan(data.component, data.tag, data.prepare)
    }

    // The first-run banners sit above the dock workspace, outside every panel and the three bars, so neither scan
    // saw their Dismiss buttons (25 dp tall on the Pixel Fold, WI-A.453b).
    Component {
        id: banners

        FirstRunBanner {
            forceShow: true
        }
    }

    function test_first_run_banners_have_48dip_targets() {
        compare(OvtStyle.minHitTarget, 48)
        Settings.setValue("privacy", "first_run_banner_dismissed", false)
        const stage = createTemporaryObject(stageComponent, null)
        verify(stage !== null)
        const item = banners.createObject(stage.contentItem, {width: 900})
        verify(item !== null, banners.errorString())
        tryVerify(function () { return item.privacyShown })
        waitForRendering(item)
        const found = scanItems([item], "first-run banners")
        verify(found.some(function (c) { return c.objectName === "privacyBannerDismiss" }), "no Dismiss button")
        stage.destroy()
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
        for (const control of found)
            checkTarget(control, name)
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

    // WI-A.460 (§11.5.8, §11.6): the player layout's own controls, shown over a listed file at 900 dp, are 48 dp
    // targets too: the top bar's buttons and, with part b, the timeline strip's transport and overlay chip.
    function test_player_controls_have_48dip_targets() {
        compare(OvtStyle.minHitTarget, 48)
        Settings.setValue("android", "layout", "player")
        Project.openFile(Qt.resolvedUrl("tst_a11y.qml"))  // any file: the Project lists it whatever its contents
        const stage = createTemporaryObject(stageComponent, null)
        verify(stage !== null)
        const shell = androidShell.createObject(stage.contentItem, {width: 900, height: 700})
        verify(shell !== null, androidShell.errorString())
        shell.shellItem.compactEnabled = true
        Platform.widthDp = 900
        tryVerify(function () { return shell.playerActive })
        const player = shell.playerItem
        tryVerify(function () { return player.hasFile })
        player.showControls()
        tryVerify(function () { return player.controlsVisible })
        // The top bar fades in over 150 ms and counts as visible only once its opacity is above 0 (macOS CI found
        // nothing to scan when it looked straight away).
        tryCompare(findChild(player, "playerTopBar"), "opacity", 1)
        waitForRendering(shell)
        const found = scanItems([player], "player controls at 900 dp")
        verify(found.some(function (c) { return c.objectName === "playerOpen" }), "no Open button in the scan")
        shell.destroy()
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

    SignalSpy {
        id: recentSpy

        signalName: "recentOpenRequested"
    }

    function subMenuTitled(menu, title) {
        for (let i = 0; i < menu.count; ++i) {
            const sub = menu.menuAt(i)
            if (sub && sub.title === title)
                return sub
        }
        return null
    }

    // Opens File ▸ Open Recent from `fileMenu` and returns it, rebuilt from the current list.
    function openRecentMenu(fileMenu) {
        const recent = subMenuTitled(fileMenu, "Open Recent")
        verify(recent !== null, "File has no Open Recent")
        let entry = null
        for (let i = 0; i < fileMenu.count; ++i) {
            if (fileMenu.itemAt(i).subMenu === recent)
                entry = fileMenu.itemAt(i)
        }
        verify(entry !== null)
        waitForRendering(entry)
        mouseClick(entry)
        tryVerify(function () { return recent.opened }, 2000, "Open Recent did not open")
        return recent
    }

    function recentTexts(menu) {
        const texts = []
        for (let i = 0; i < menu.count; ++i)
            texts.push(menu.itemAt(i).text)
        return texts
    }

    // AT4 (#1273): on Android File ▸ Open Recent lists AndroidShell.recentDocuments (the RecentFiles.kt list the
    // Welcome page shows) by display name, in order, at 48 dp, through the "☰ Menu" at 840 dp and the menu bar at
    // 1300 dp; choosing one emits recentOpenRequested with its URI. Empty: "No recent files" and no Clear item.
    function test_at4_android_open_recent_lists_the_recent_documents() {
        const stage = createTemporaryObject(stageComponent, null)
        const shell = androidShell.createObject(stage.contentItem, {width: 840, height: 700})
        verify(shell !== null, androidShell.errorString())
        recentSpy.target = shell
        recentSpy.clear()
        shell.shellItem.actions.desktopRecents = false  // as on Android (Platform.isAndroid is false here)
        shell.recentDocuments = JSON.stringify([
            {"uri": "content://docs/document/a", "name": "a.mp4", "codec": "", "lastOpened": 2000},
            {"uri": "content://docs/document/b", "name": "b.hevc", "codec": "", "lastOpened": 1000}])
        shell.shellItem.compactEnabled = true
        stage.width = 840
        Platform.widthDp = 840
        tryCompare(shell.shellItem, "layoutClass", "two")
        const menuButton = findChild(findChild(shell, "compactBar"), "menuButton")
        menuButton.clicked()
        const mainMenu = shell.shellItem.dockWorkspace.parent.mainMenu
        tryVerify(function () { return mainMenu && mainMenu.opened })
        const fileMenu = mainMenu.menuAt(0)
        waitForRendering(mainMenu.itemAt(0))
        mouseClick(mainMenu.itemAt(0))
        tryVerify(function () { return fileMenu.opened })
        let recent = openRecentMenu(fileMenu)
        compare(recentTexts(recent), ["a.mp4", "b.hevc"])
        checkMenuItems(recent, "Open Recent at 840 dp")
        verify(recent.itemAt(0).enabled)
        waitForRendering(recent.itemAt(0))
        mouseClick(recent.itemAt(0))
        compare(recentSpy.count, 1)
        compare(recentSpy.signalArguments[0][0], "content://docs/document/a")
        tryVerify(function () { return !mainMenu.opened })  // choosing an entry closes the menus

        // Wide: the same list through the menu bar.
        stage.width = 1300
        shell.width = 1300
        Platform.widthDp = 1300
        tryCompare(shell.shellItem, "layoutClass", "three")
        const menuBar = findChild(shell, "menuBar")
        tryVerify(function () { return menuBar.visible })
        const barFile = menuBar.menuAt(0)
        waitForRendering(menuBar)
        mouseClick(menuBar.itemAt(0))
        tryVerify(function () { return barFile.opened })
        recent = openRecentMenu(barFile)
        compare(recentTexts(recent), ["a.mp4", "b.hevc"])
        checkMenuItems(recent, "Open Recent at 1300 dp")
        waitForRendering(recent.itemAt(1))
        mouseClick(recent.itemAt(1))
        compare(recentSpy.count, 2)
        compare(recentSpy.signalArguments[1][0], "content://docs/document/b")
        tryVerify(function () { return !barFile.opened })  // choosing an entry closes the menus

        // Empty: one disabled "No recent files", no Clear item.
        shell.recentDocuments = ""
        mouseClick(menuBar.itemAt(0))
        tryVerify(function () { return barFile.opened })
        recent = openRecentMenu(barFile)
        compare(recentTexts(recent), ["No recent files"])
        verify(!recent.itemAt(0).enabled)
        barFile.close()
        shell.destroy()
    }

    Component {
        id: keymapComponent

        KeymapDialog {}
    }

    SignalSpy {
        id: openSpy

        signalName: "openRequested"
    }

    // The toolbar's Open runs file.open (the system picker on Android, in the row at 1300 dp and in the "⋯" overflow
    // at 840 dp), and Escape closes the Keyboard map dialog (Pixel Fold, 2026-12-22: it stayed open).
    function test_toolbar_open_and_escape_closes_keyboard_map() {
        const stage = createTemporaryObject(stageComponent, null)
        const shell = androidShell.createObject(stage.contentItem, {width: 1300, height: 700})
        verify(shell !== null, androidShell.errorString())
        openSpy.target = shell
        openSpy.clear()
        shell.shellItem.compactEnabled = true
        stage.width = 1300
        Platform.widthDp = 1300
        tryCompare(shell.shellItem, "layoutClass", "three")
        const toolBar = findChild(shell, "toolBar")
        const open = findChild(toolBar, "toolbarOpen")
        tryVerify(function () { return open.visible && open.enabled })
        waitForRendering(open)
        mouseClick(open)
        compare(openSpy.count, 1)

        stage.width = 840
        shell.width = 840
        Platform.widthDp = 840
        tryCompare(shell.shellItem, "layoutClass", "two")
        verify(!open.visible)
        findChild(toolBar, "toolOverflow").clicked()
        const overflowMenu = findChild(toolBar, "toolOverflowMenu")
        tryVerify(function () { return overflowMenu.opened })
        const overflowOpen = findChild(toolBar, "toolOverflowOpen")
        verify(overflowOpen.enabled)
        waitForRendering(overflowOpen)
        mouseClick(overflowOpen)
        compare(openSpy.count, 2)

        shell.destroy()

        const keymap = keymapComponent.createObject(stage.contentItem)
        verify(keymap !== null, keymapComponent.errorString())
        keymap.open()
        tryVerify(function () { return keymap.opened })
        keyClick(Qt.Key_Escape)
        tryVerify(function () { return !keymap.opened }, 2000, "Escape left the Keyboard map open")
        keymap.destroy()
    }

    // Every submenu of the compact "Menu", down to its last item, lies inside the Fold's inner display in landscape
    // (2208 × 1840 px at 2.625 = 841 × 701 dp, status bar 42 dp, navigation bar 32 dp), or scrolls (Pixel Fold,
    // 2026-12-22: View, Help and Compare ran under the navigation bar). And a checkable item's label starts after
    // its check box.
    function test_menus_fit_the_fold_window() {
        const stage = createTemporaryObject(stageComponent, null, {width: 841, height: 701})
        verify(stage !== null)
        const shell = androidShell.createObject(stage.contentItem, {width: 841, height: 701, insetTop: 42,
                                                                     insetBottom: 32})
        verify(shell !== null, androidShell.errorString())
        shell.shellItem.compactEnabled = true
        Platform.widthDp = 841
        tryCompare(shell.shellItem, "layoutClass", "two")
        compare(OvtStyle.safeTop, 42)
        compare(OvtStyle.safeBottom, 32)
        waitForRendering(shell)
        const menuButton = findChild(shell, "menuButton")
        menuButton.clicked()
        const mainMenu = shell.shellItem.dockWorkspace.parent.mainMenu
        tryVerify(function () { return mainMenu && mainMenu.opened })
        let checked = 0
        const checkInside = function (menu, name) {
            const top = menu.parent.mapToItem(null, 0, menu.y).y
            verify(top >= 42 - 0.5, name + " starts at " + top + " under the status bar")
            verify(top + menu.height <= 701 - 32 + 0.5, name + " ends at " + (top + menu.height)
                   + " under the navigation bar")
            const list = menu.contentItem
            if (list.contentHeight + menu.topPadding + menu.bottomPadding > menu.height + 0.5) {
                verify(list.interactive, name + " is cut off and does not scroll")
                list.positionViewAtEnd()
                const last = menu.itemAt(menu.count - 1)
                const lastBottom = last.mapToItem(menu.contentItem, 0, last.height).y
                verify(lastBottom <= list.height + 0.5, name + ": the last item cannot be scrolled into view")
            }
            for (let i = 0; i < menu.count; ++i) {
                const item = menu.itemAt(i)
                if (item && item.checkable && item.indicator && item.contentItem.children.length > 1) {
                    const label = item.contentItem.children[1]
                    const labelX = label.mapToItem(item, 0, 0).x
                    verify(labelX >= item.indicator.x + item.indicator.width,
                           name + " item " + item.text + ": label at " + labelX + " under its check box")
                    ++checked
                }
            }
        }
        const openAll = function (menu, name) {
            for (let i = 0; i < menu.count; ++i) {
                const sub = menu.menuAt(i)
                if (!sub)
                    continue
                menu.contentItem.positionViewAtIndex(i, ListView.Contain)
                const item = menu.itemAt(i)
                waitForRendering(item)
                mouseClick(item)
                tryVerify(function () { return sub.opened }, 2000, name + " > " + sub.title + " did not open")
                waitForRendering(sub.contentItem)
                checkInside(sub, name + " > " + sub.title)
                openAll(sub, name + " > " + sub.title)
                sub.close()
                tryVerify(function () { return !sub.opened })
            }
        }
        checkInside(mainMenu, "Menu")
        openAll(mainMenu, "Menu")
        verify(checked > 0, "no checkable menu items were checked")
        mainMenu.close()
        shell.destroy()
    }
}
