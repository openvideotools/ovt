// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-A.462: the player's Layers sheet and over-video cards (chapter 11 §11.5.8 item 4). The chips are the OverlayModes
// state, the cards have switches and pins kept in settings (`android.player_cards`, `android.player_pins`), a pinned
// card stays while the controls hide, and nothing here opens a popup (§11.5.5 items 2 and 3).

import QtQuick
import QtQuick.Controls
import QtQuick.Window
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "LayersSheet"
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
        Settings.setValue("android", "player_cards", ["frame", "issues"])
        Settings.setValue("android", "player_pins", [])
        Platform.widthDp = 841
    }

    function cleanup() {
        Settings.setValue("android", "layout", "player")
        Settings.setValue("android", "player_cards", ["frame", "issues"])
        Settings.setValue("android", "player_pins", [])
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

    function openLayers(shell) {
        const player = shell.playerItem
        player.openSheetNamed("layers")
        compare(player.openSheet, "layers")
        const sheet = findChild(player, "layersSheet")
        tryVerify(function () { return sheet !== null && sheet.width > 0 })
        // The layouts settle a turn later: the rows are one below another before anything is tapped.
        tryVerify(function () {
            const first = findChild(sheet, "layersPin_frame")
            const last = findChild(sheet, "layersPin_probe")
            return first !== null && last !== null && last.mapToItem(sheet, 0, 0).y > first.mapToItem(sheet, 0, 0).y
        })
        return sheet
    }

    function tap(item) {
        mouseClick(item)
    }

    // AT1: a chip sets the overlay mode, as F-key selection does; "Off" is F11, Plain picture (spec-question #1992).
    function test_chipsSetTheOverlayMode() {
        const shell = createShell()
        const sheet = openLayers(shell)
        verify(sheet.sheetWidth >= 344)
        OverlayModes.mode = 1
        const prediction = findChild(sheet, "layersChip_2")
        verify(prediction !== null)
        tap(prediction)
        compare(OverlayModes.mode, 2)
        verify(prediction.highlighted)
        verify(!findChild(sheet, "layersChip_1").highlighted)
        // The same state as the F-key: the chip follows a change made elsewhere.
        OverlayModes.mode = 5
        tryVerify(function () { return findChild(sheet, "layersChip_5").highlighted })
        compare(findChild(sheet, "layersChip_11").text, "Off")
        tap(findChild(sheet, "layersChip_11"))
        compare(OverlayModes.mode, 11)
        compare(findChild(sheet, "layersModeName").text, "Nothing drawn")
        // F12 stays reachable; every chip keeps a 48 dp target (§11.5.4).
        for (const key of [1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12]) {
            const chip = findChild(sheet, "layersChip_" + key)
            verify(chip !== null, "chip " + key)
            verify(chip.height >= 48 && chip.width >= 48, "chip " + key)
        }
        compare(overlayChildrenShown(shell), 0)
    }

    // AT2: a pinned card stays when the controls hide; an unpinned one hides with them.
    function test_pinnedCardStaysWhenTheControlsHide() {
        const shell = createShell()
        const player = shell.playerItem
        Project.openFile(Qt.resolvedUrl("tst_layers_sheet.qml"))
        tryVerify(function () { return player.hasFile })
        player.showControls()
        const frame = findChild(player, "playerCard_frame")
        const issues = findChild(player, "playerCard_issues")
        tryVerify(function () { return shown(frame) && shown(issues) })
        const sheet = openLayers(shell)
        const pin = findChild(sheet, "layersPin_frame")
        tap(pin)
        verify(player.cards.isPinned("frame"))
        compare(findChild(sheet, "layersPin_frame").text, "Pinned")
        player.closeSheet()
        player.cards.setPinned("bitrate", true)  // the card that reuses the Timeline chart
        player.hideControls()
        verify(!player.controlsVisible)
        tryVerify(function () { return shown(frame) })
        tryVerify(function () { return !shown(issues) })
        // Controls hidden, a card pinned: nothing is a child of Overlay.overlay (no tooltip from the bitrate chart).
        compare(overlayChildrenShown(shell), 0)
        // Unpinning hides it with the controls.
        player.cards.setPinned("frame", false)
        tryVerify(function () { return !shown(frame) })
        // A pin turns the card on.
        player.cards.setOn("bitrate", false)
        player.cards.setPinned("bitrate", true)
        verify(player.cards.isOn("bitrate"))
        tryVerify(function () { return shown(findChild(player, "playerCard_bitrate")) })
        compare(overlayChildrenShown(shell), 0)
        // Turning a card off unpins it.
        player.cards.setOn("bitrate", false)
        verify(!player.cards.isPinned("bitrate"))
    }

    // AT3: the cards and pins are settings, so they survive a relaunch; a repeated name counts once.
    function test_cardsAndPinsArePersisted() {
        const shell = createShell()
        const cards = shell.playerItem.cards
        const sheet = openLayers(shell)
        const probe = findChild(sheet, "layersSwitch_probe")
        verify(!probe.checked)
        tap(probe)
        verify(probe.checked)
        tap(findChild(sheet, "layersPin_probe"))
        compare(Settings.value("android", "player_cards", []), ["frame", "issues", "probe"])
        compare(Settings.value("android", "player_pins", []), ["probe"])
        // A second shell (a relaunch reads the same document) shows the same state.
        const again = createShell()
        verify(again.playerItem.cards.isOn("probe"))
        verify(again.playerItem.cards.isPinned("probe"))
        // The schema has no uniqueItems: duplicates and unknown names are dropped when reading.
        compare(cards.clean(["frame", "frame", "probe", "nonsense", "frame"]), ["frame", "probe"])
        compare(cards.clean("frame"), [])
    }

    // AT4: Overlay.overlay stays empty with the sheet open and the cards shown; Back closes the sheet.
    function test_noPopupAndBackCloses() {
        const shell = createShell()
        const player = shell.playerItem
        const sheet = openLayers(shell)
        verify(shell.backConsumable)
        compare(overlayChildrenShown(shell), 0)
        for (const name of ["layersSwitch_frame", "layersSwitch_bitrate", "layersSwitch_issues", "layersSwitch_probe",
                            "layersPin_frame", "layersPin_bitrate", "layersPin_issues", "layersPin_probe"]) {
            const item = findChild(sheet, name)
            verify(item !== null, name)
            verify(item.height >= 48, name)
        }
        for (const card of player.cards.names)
            player.cards.setOn(card, true)
        compare(overlayChildrenShown(shell), 0)
        verify(shell.handleBack())
        compare(player.openSheet, "")
        verify(!shell.backConsumable)
    }

    // The cards read what the player shows: the issue counts and the probe's read-out.
    function test_cardContent() {
        const shell = createShell()
        const player = shell.playerItem
        Project.openFile(Qt.resolvedUrl("tst_layers_sheet.qml"))
        tryVerify(function () { return player.hasFile })
        player.cards.setOn("probe", true)
        player.cards.setOn("issues", true)
        player.showControls()
        const cards = player.cards
        cards.errorCount = 2
        cards.warningCount = 1
        compare(findChild(player, "playerCardIssuesText").text, "2 errors · 1 warnings")
        cards.errorCount = 0
        cards.warningCount = 0
        compare(findChild(player, "playerCardIssuesText").text, "No issues")
        cards.probeText = "(10, 20) Y 64"
        compare(findChild(player, "playerCardProbeText").text, "(10, 20) Y 64")
    }
}
