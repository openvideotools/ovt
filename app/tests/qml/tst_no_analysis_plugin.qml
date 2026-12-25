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
    when: windowShown
    width: 600
    height: 300

    readonly property string reason: "No analysis plugin for H.264 is installed"

    Actions {
        id: actions
    }

    ShortcutLayer {
        id: layer

        actions: actions
    }

    StatusBar {
        id: bar

        width: testCase.width
        actions: actions
    }

    function findNote() {
        return findChild(bar, "statusNote")
    }

    function init() {
        Keymap.resetAll()
        actions.statusNote = ""
        OverlayModes.analysisUnavailableReason = reason
    }

    function cleanup() {
        OverlayModes.analysisUnavailableReason = ""
    }

    function test_disabledItemsCarryTheReason() {
        verify(AnalysisHost.store === null, "no analysis session in this test")
        verify(!actions.isEnabled("analysis.frame"))
        compare(actions.disabledReason("analysis.frame"), reason)
        compare(actions.disabledReason("analysis.gop"), reason)
        compare(actions.disabledReason("overlays.mode.f5"), reason)
        compare(actions.disabledReason("overlays.mode.f11"), "")  // Plain picture needs no analysis
        compare(actions.disabledReason("file.quit"), "")
    }

    function test_pressingAShowsTheReasonAndStartsNothing() {
        const before = JobsModel.activeCount
        keyClick(Qt.Key_A)
        compare(actions.statusNote, reason)
        const note = findNote()
        verify(note !== null)
        tryCompare(note, "visible", true)
        compare(note.text, reason)
        compare(JobsModel.activeCount, before)
        verify(AnalysisHost.store === null)
        // Once per press: the note goes again after a few seconds.
        actions.statusNoteTimer.interval = 50
        tryCompare(actions, "statusNote", "")
        actions.statusNoteTimer.interval = 4000
    }

    function test_noReasonNoNote() {
        OverlayModes.analysisUnavailableReason = ""
        compare(actions.disabledReason("analysis.frame"), "")
        keyClick(Qt.Key_A)
        compare(actions.statusNote, "")
    }
}
