// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-A.463: the player's More sheet (chapter 11 §11.5.8 item 4). Every enabled action of the menu bar's menus is a row
// of the sheet, "Panel layout" switches back to the panel layout, and nothing of it lives in Overlay.overlay (§11.5.5
// item 2: a popup there would drop the HDR picture to SDR). Set up as tst_player_shell.qml does.

import QtQuick
import QtQuick.Controls
import QtQuick.Window
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "MoreSheet"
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

    function initTestCase() {
        testSetup.attachSelection()
    }

    function init() {
        Project.closeAll()
        Settings.setValue("android", "layout", "player")
        Platform.widthDp = 841
    }

    function cleanup() {
        testSetup.stopJobWaiting()
        Settings.setValue("android", "layout", "player")
        Platform.widthDp = 1280
    }

    function createShell() {
        const shell = createTemporaryObject(shellComponent, host.contentItem)
        verify(shell !== null)
        shell.shellItem.compactEnabled = true
        tryVerify(function () { return shell.playerActive })
        return shell
    }

    // A touch tap on the middle of an item, as a finger does it.
    function tap(item) {
        const touch = touchEvent(item)
        touch.press(0, item, item.width / 2, item.height / 2).commit()
        wait(20)
        touch.release(0, item, item.width / 2, item.height / 2).commit()
    }

    // Scrolls the sheet's list until a row is on screen.
    function reveal(sheet, row) {
        const list = findChild(sheet, "moreSheetList")
        list.contentY = Math.min(list.contentHeight - list.height, Math.max(0, row.mapToItem(list.contentItem, 0, 0).y - 100))
        tryVerify(function () { return row.mapToItem(list, 0, 0).y >= 0 && row.mapToItem(list, 0, 0).y < list.height - 48 })
    }

    function overlayChildrenShown(shell) {
        return Array.from(shell.Overlay.overlay.children).filter(c => c.visible).length
    }

    function openMore(shell) {
        const player = shell.playerItem
        player.showControls()
        const button = findChild(player, "playerMore")
        tryVerify(function () { return button.visible && button.width > 0 })
        player.openSheetNamed("more")
        tryCompare(player, "openSheet", "more")
        tryVerify(function () { return player.sheetItem !== null && player.sheetItem.rows.length > 0 })
        // The Column positions its rows when the window next polishes.
        tryVerify(function () { return findChild(player.sheetItem, "moreSheetList").contentHeight > 1000 })
        return player.sheetItem
    }

    // The ids of every item of the menus, submenus and the dynamic ones included, as the sheet lists them.
    function allIds(actions, entries, out) {
        for (const e of entries) {
            if (e.separator === true)
                continue
            if (e.items === undefined) {
                out.push(e.id)
                continue
            }
            let items = e.items
            if (e.recent === true)
                items = actions.recentItems()
            else if (e.switchFiles === true)
                items = actions.switchFileItems()
            allIds(actions, items, out)
        }
        return out
    }

    // AT1: every enabled action id of the compact Menu is reachable in the sheet.
    function test_everyEnabledActionIsARow() {
        Project.openFile(Qt.resolvedUrl("tst_more_sheet.qml"))
        const shell = createShell()
        const actions = shell.shellItem.actions
        const sheet = openMore(shell)
        let ids = []
        for (const menu of actions.menus)
            allIds(actions, menu.items, ids)
        verify(ids.length > 100)
        let enabled = 0
        for (const id of ids) {
            if (!actions.isEnabled(id))
                continue
            ++enabled
            const row = findChild(sheet, "moreRow:" + id)
            verify(row !== null, "no row for " + id)
            verify(row.rowEnabled, id)
            verify(row.height >= 48 && row.width > 0, id)  // §11.5.4
        }
        verify(enabled > 50)
        // The sheet is a plain Item of the player, with nothing in Overlay.overlay.
        compare(overlayChildrenShown(shell), 0)
    }

    // A row runs its action: a toggle keeps the sheet open and changes its check, a plain action closes the sheet.
    function test_rowsRunActions() {
        Project.openFile(Qt.resolvedUrl("tst_more_sheet.qml"))
        const shell = createShell()
        const actions = shell.shellItem.actions
        const sheet = openMore(shell)
        const player = shell.playerItem
        const before = actions.isChecked("view.pictureOnly")
        const toggle = findChild(sheet, "moreRow:view.pictureOnly")
        verify(toggle !== null && toggle.checkable)
        reveal(sheet, toggle)
        tap(toggle)
        tryVerify(function () { return actions.isChecked("view.pictureOnly") !== before })
        tryVerify(function () { return findChild(player.sheetItem, "moreRow:view.pictureOnly").checked !== before })
        compare(player.openSheet, "more")
        DockModel.pictureOnly = false
        const goTo = findChild(sheet, "moreRow:edit.goTo")
        reveal(sheet, goTo)
        tap(goTo)
        tryCompare(player, "openSheet", "")
    }

    // AT2: Panel layout switches the layout.
    function test_panelLayoutSwitches() {
        Project.openFile(Qt.resolvedUrl("tst_more_sheet.qml"))
        const shell = createShell()
        const sheet = openMore(shell)
        const r = findChild(sheet, "morePanelLayout")
        tap(r)
        tryVerify(function () { return !shell.playerActive })
        compare(Settings.value("android", "layout", "player"), "panels")
        compare(shell.playerItem.openSheet, "")
    }

    // The Cancel button of the job row that is still running (finished rows hide theirs), or null.
    function runningCancel(sheet) {
        const jobs = findChild(sheet, "moreJobs")
        for (let i = 0; i < jobs.count; ++i) {
            const cancel = findChild(jobs.itemAt(i), "moreJobCancel")
            if (cancel !== null && cancel.visible)
                return cancel
        }
        return null
    }

    // A running job shows a Cancel row; a touch tap on it cancels the job (the Jobs popover's Cancel).
    function test_jobCancelRow() {
        Project.openFile(Qt.resolvedUrl("tst_more_sheet.qml"))
        JobsModel.cancelAll()
        tryVerify(function () { return JobsModel.activeCount === 0 })
        const shell = createShell()
        testSetup.startWaitingJob("waiting job")
        tryVerify(function () { return JobsModel.activeCount === 1 })
        const sheet = openMore(shell)
        tryVerify(function () { return runningCancel(sheet) !== null })
        verify(!findChild(sheet, "moreNoJobs").visible)
        tap(runningCancel(sheet))
        tryVerify(function () { return JobsModel.activeCount === 0 })
        tryVerify(function () { return runningCancel(sheet) === null })
        compare(overlayChildrenShown(shell), 0)
    }

    // Jobs: the section shows "No jobs" when idle; Back (closeSheet) closes the sheet; AT3: Overlay.overlay stays empty.
    function test_jobsAndBack() {
        Project.openFile(Qt.resolvedUrl("tst_more_sheet.qml"))
        const shell = createShell()
        const sheet = openMore(shell)
        compare(findChild(sheet, "moreNoJobs").visible, JobsModel.rowCount() === 0)
        compare(overlayChildrenShown(shell), 0)
        verify(shell.playerItem.closeSheet())
        tryCompare(shell.playerItem, "openSheet", "")
        verify(!shell.playerItem.closeSheet())
        compare(overlayChildrenShown(shell), 0)
        // Opened again, the sheet is a fresh one.
        openMore(shell)
        compare(overlayChildrenShown(shell), 0)
    }
}
