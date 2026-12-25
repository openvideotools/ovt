// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// SPEC-ASSUMPTION(#1623): a stream that can never be analysed (no analysis plugin for its codec). The Analyse items and
// the analysis modes carry the reason; pressing A shows it once in the status bar and starts nothing. The model side
// (n/a (plugin), one Diagnostics row, no pending state) is test_stream_session.cpp.

import QtQuick
import QtQuick.Controls
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "NoAnalysisPlugin"
    visible: true
    when: windowShown
    width: 600
    height: 300

    readonly property string reason: "No analysis plugin for H.264 is installed"

    Actions {
        id: shellActions
    }

    ShortcutLayer {
        id: layer

        actions: shellActions
    }

    StatusBar {
        id: bar

        width: testCase.width
        actions: shellActions
    }

    Component {
        id: menuComponent

        OvtMenu {}
    }

    function findNote() {
        return findChild(bar, "statusNote")
    }

    function init() {
        Keymap.resetAll()
        shellActions.statusNote = ""
        OverlayModes.analysisUnavailableReason = reason
    }

    function cleanup() {
        OverlayModes.analysisUnavailableReason = ""
    }

    function test_disabledItemsCarryTheReason() {
        verify(AnalysisHost.store === null, "no analysis session in this test")
        verify(!shellActions.isEnabled("analysis.frame"))
        compare(shellActions.disabledReason("analysis.frame"), reason)
        compare(shellActions.disabledReason("analysis.gop"), reason)
        compare(shellActions.disabledReason("overlays.mode.f5"), reason)
        compare(shellActions.disabledReason("overlays.mode.f11"), "")  // Plain picture needs no analysis
        compare(shellActions.disabledReason("file.quit"), "")
    }

    // Review of #1639: the reason is a second line under the disabled menu item, and screen readers get it too.
    function test_menuItemShowsTheReasonAsASecondLine() {
        const menu = createTemporaryObject(menuComponent, testCase, {
            "actions": shellActions, "menuComponent": menuComponent,
            "entries": [{"id": "analysis.frame", "text": "Analyse current frame", "checkable": false},
                        {"id": "file.quit", "text": "Quit", "checkable": false}]})
        verify(menu !== null)
        menu.populate()
        menu.open()
        tryCompare(menu, "opened", true)
        const analyse = menu.itemAt(0)
        verify(analyse !== null)
        verify(!analyse.enabled)
        const line = findChild(analyse, "menuItemReason")
        verify(line !== null)
        verify(line.visible)
        compare(line.text, reason)
        compare(analyse.Accessible.description, reason)
        const quit = menu.itemAt(1)
        const none = findChild(quit, "menuItemReason")
        verify(none !== null)
        verify(!none.visible)  // no reason, no second line
        compare(quit.Accessible.description, "")
        menu.close()
    }

    function test_pressingAShowsTheReasonAndStartsNothing() {
        const before = JobsModel.activeCount
        keyClick(Qt.Key_A)
        compare(shellActions.statusNote, reason)
        const note = findNote()
        verify(note !== null)
        tryCompare(note, "visible", true)
        compare(note.text, reason)
        compare(JobsModel.activeCount, before)
        verify(AnalysisHost.store === null)
        // Once per press: the note goes again after a few seconds.
        shellActions.statusNoteTimer.interval = 50
        tryCompare(shellActions, "statusNote", "")
        shellActions.statusNoteTimer.interval = 4000
    }

    function test_noReasonNoNote() {
        OverlayModes.analysisUnavailableReason = ""
        compare(shellActions.disabledReason("analysis.frame"), "")
        keyClick(Qt.Key_A)
        compare(shellActions.statusNote, "")
    }
}
