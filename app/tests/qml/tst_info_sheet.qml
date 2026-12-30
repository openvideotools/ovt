// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-A.461: the Android player's Info sheet (chapter 11 §11.5.8 item 4). It runs in the real AndroidShell with the
// compact layouts turned on as tst_player_shell.qml does (this desktop test is not Android). The sheet's reused
// panels need an analysis session for their contents; their rows are tested in app/tests/models. What is tested here
// is the sheet: its tabs, the Frame rows, the Block tab following the selection, the long-press, and that nothing
// reaches Overlay.overlay (a Popup there would drop the HDR picture to SDR, §11.5.5 item 3).

import QtQuick
import QtQuick.Controls
import QtQuick.Window
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "InfoSheet"
    when: windowShown

    Window {
        id: host

        width: 841
        height: 701
        visible: true
    }

    Component {
        id: shellComponent

        AndroidShell {
            width: 841
            height: 701
            insetsKnown: true
        }
    }

    // The open file's StreamIndexModel, as far as the Frame tab reads it.
    Component {
        id: indexStub

        QtObject {
            function frameDetails(decodeIndex) {
                if (decodeIndex !== 3)
                    return {}
                return {"decode": 3, "display": 5, "type": "P", "sizeBytes": 48211, "qp": 27, "temporalId": 1,
                        "poc": 10, "pts": 5, "key": false}
            }
        }
    }

    function initTestCase() {
        testSetup.attachSelection()
    }

    function init() {
        Project.closeAll()
        Settings.setValue("android", "layout", "player")
        Platform.widthDp = 841
    }

    function cleanup() {
        Selection.clearBlockSelection("test")
        Settings.setValue("android", "layout", "player")
        Platform.widthDp = 1280
    }

    function shown(item) {
        return item !== null && item.visible && item.opacity > 0 && item.width > 0 && item.height > 0
    }

    function createShell(size) {
        const shell = createTemporaryObject(shellComponent, host.contentItem, size || {})
        verify(shell !== null)
        shell.shellItem.compactEnabled = true
        tryVerify(function () { return shell.playerActive })
        return shell
    }

    function overlayChildrenShown(shell) {
        return Array.from(shell.Overlay.overlay.children).filter(c => c.visible).length
    }

    // The sheet, opened with the Info button of the top bar.
    function openInfo(shell) {
        const player = shell.playerItem
        const button = findChild(player, "playerInfo")
        tryVerify(function () { return shown(button) })
        mouseClick(button)
        compare(player.openSheet, "info")
        tryVerify(function () { return player.sheetItem !== null && player.sheetItem.objectName === "infoSheet" })
        return player.sheetItem
    }

    // AT1: the four tabs; the Frame tab lists the selected frame's type, number, size and QP.
    function test_tabsAndFrameRows() {
        const shell = createShell()
        const sheet = openInfo(shell)
        compare(sheet.tab, "frame")
        for (const id of ["frame", "block", "syntax", "stream"])
            verify(findChild(sheet, "infoTab_" + id) !== null, id)
        verify(shown(findChild(sheet, "infoFrameEmpty")))  // no frame yet
        sheet.streamIndex = createTemporaryObject(indexStub, testCase)
        sheet.decodeIndex = 3
        tryCompare(findChild(sheet, "infoFrame_type"), "text", "P")
        compare(findChild(sheet, "infoFrame_number").text, "#5 disp / #3 dec")
        compare(findChild(sheet, "infoFrame_size").text, "48211 B")
        compare(findChild(sheet, "infoFrame_qp").text, "27")
        sheet.decodeIndex = 4
        tryVerify(function () { return shown(findChild(sheet, "infoFrameEmpty")) })
    }

    // The chips switch tabs, and only the shown tab's panel exists.
    function test_chipsSwitchTabs() {
        const shell = createShell()
        const sheet = openInfo(shell)
        verify(findChild(sheet, "infoBlockTab").item === null)
        for (const id of ["block", "syntax", "stream", "frame"]) {
            mouseClick(findChild(sheet, "infoTab_" + id))
            compare(sheet.tab, id)
            compare(findChild(sheet, "infoBlockTab").active, id === "block")
            compare(findChild(sheet, "infoSyntaxTab").active, id === "syntax")
            compare(findChild(sheet, "infoStreamTab").active, id === "stream")
            // AT4 on every tab: nothing in Overlay.overlay.
            compare(overlayChildrenShown(shell), 0, id)
        }
    }

    // AT2: a block selected anywhere shows in the Block tab.
    function test_blockSelectionShowsTheBlockTab() {
        const shell = createShell()
        const sheet = openInfo(shell)
        compare(sheet.tab, "frame")
        Selection.selectBlock(7, -1, "test")
        tryCompare(sheet, "tab", "block")
        verify(findChild(sheet, "infoBlockTab").active)
        verify(findChild(sheet, "selectionInfoPanel") !== null)
        compare(overlayChildrenShown(shell), 0)
    }

    // AT3: with the controls hidden, a long-press on a block (the picture hands the sample to the player) opens the
    // sheet on Block for that block; nothing opens as a popup. Where no block is under the finger the player declines
    // and the picture pins the probe as before.
    function test_longPressOnABlockOpensBlock() {
        const shell = createShell()
        const player = shell.playerItem
        const picture = shell.shellItem.dockWorkspace.panelItem("picture")
        tryVerify(function () { return picture.longPressHandler !== null })
        verify(!player.controlsShown)
        compare(player.openSheet, "")
        const seen = []
        player.blockSelector = function (x, y) {
            seen.push(x + "," + y)
            if (x < 0 || x > 99)
                return false
            Selection.selectBlock(9, -1, "test")
            return true
        }
        verify(!picture.longPressHandler(500, 10))  // no block there
        compare(player.openSheet, "")
        verify(picture.longPressHandler(20, 30))
        compare(player.openSheet, "info")
        tryVerify(function () { return player.sheetItem !== null })
        compare(player.sheetItem.tab, "block")
        compare(Selection.blockId, 9)
        compare(seen.join(" "), "500,10 20,30")
        compare(overlayChildrenShown(shell), 0)
        // The sheet already open on another tab: a long-press brings Block back, for the same block too.
        mouseClick(findChild(player.sheetItem, "infoTab_stream"))
        compare(player.sheetItem.tab, "stream")
        verify(picture.longPressHandler(20, 30))
        compare(player.sheetItem.tab, "block")
        compare(player.openSheet, "info")
        compare(overlayChildrenShown(shell), 0)
    }

    // Back closes the sheet (§11.5.8 item 5).
    function test_backClosesTheSheet() {
        const shell = createShell()
        openInfo(shell)
        verify(shell.backConsumable)
        verify(shell.handleBack())
        compare(shell.playerItem.openSheet, "")
        compare(overlayChildrenShown(shell), 0)
    }

    // A window narrower than 600 dp gets a bottom sheet with a handle that peeks, then expands.
    function test_bottomSheetExpands() {
        const shell = createShell({"width": 411, "height": 800})
        Platform.widthDp = 411
        const sheet = openInfo(shell)
        const frame = findChild(shell.playerItem, "playerSheet")
        compare(frame.width, 411)
        compare(frame.height, 274)
        const handle = findChild(sheet, "infoSheetHandle")
        verify(shown(handle))
        mouseClick(handle)
        tryVerify(function () { return frame.height > 274 })
        compare(frame.y + frame.height, shell.playerItem.height)
        mouseClick(handle)
        tryCompare(frame, "height", 274)
    }
}
