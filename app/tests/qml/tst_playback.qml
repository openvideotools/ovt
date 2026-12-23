// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.470 (chapter 11 §11.2.3 Navigate ▸ Play/Pause, §11.2.4 toolbar and status bar, §11.4.3 Space; FR-DEC-009; #1368):
// Space, the Navigate menu action and the toolbar's Play/Pause button start and stop Playback over a REAL opened file;
// a step stops it; the status bar says it is playing. The pacing itself (fake clock) is test_playback.cpp.

import QtQuick
import QtQuick.Controls
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "Playback"
    width: 1200
    height: 400
    visible: true
    when: windowShown

    readonly property url clip: Qt.resolvedUrl("../../../core/tests/data/container_stream/h264.mp4")

    Actions {
        id: actions
    }

    ShortcutLayer {
        id: layer

        actions: actions
    }

    MainToolBar {
        id: toolBar

        width: 1200
    }

    StatusBar {
        id: statusBar

        y: 300
        width: 1200
    }

    function findByName(item, objectName) {
        if (item.objectName === objectName)
            return item
        const kids = item.children
        for (let i = 0; i < kids.length; ++i) {
            const found = findByName(kids[i], objectName)
            if (found)
                return found
        }
        return null
    }

    function initTestCase() {
        StreamSessions.bind(Project, JobsModel, AnalysisHost, Selection)
        FrameNavigator.bind(StreamSessions, Selection)
        Playback.bind(StreamSessions, Selection)
    }

    function cleanupTestCase() {
        // The singletons outlive this file: leave Space to the Picture panel for the files that run after it.
        Project.closeAll()
        Playback.bind(null, null)
    }

    function init() {
        Project.closeAll()
        Selection.clearSelection("test")
        Keymap.resetAll()
        layer.blocked = false
        Project.openFile(clip)
        tryVerify(function () { return FrameNavigator.available }, 20000)
        tryVerify(function () { return Playback.available })
        StreamSessions.activeIndex.displayOrder = false
        verify(FrameNavigator.goToPosition(0))
    }

    function cleanup() {
        Playback.pause()
        Project.closeAll()
    }

    function test_enabledOnlyWithAFile() {
        verify(actions.isEnabled("navigate.playPause"))
        const button = findByName(toolBar, "playPauseButton")
        verify(button !== null)
        verify(button.enabled)
        compare(button.text, "Play")
        Project.closeAll()
        tryVerify(function () { return !Playback.available })
        verify(!actions.isEnabled("navigate.playPause"))
        verify(!button.enabled)
    }

    function test_spaceTogglesPlayback() {
        verify(!Playback.playing)
        keyClick(Qt.Key_Space)
        verify(Playback.playing)
        const button = findByName(toolBar, "playPauseButton")
        compare(button.text, "Pause")
        verify(button.checked)
        const label = findByName(statusBar, "statusPlayback")
        verify(label.visible)
        verify(label.text.indexOf("Playing") === 0)
        keyClick(Qt.Key_Space)
        verify(!Playback.playing)
        compare(button.text, "Play")
        verify(!label.visible)
    }

    function test_toolbarButtonAndMenuAction() {
        const button = findByName(toolBar, "playPauseButton")
        mouseClick(button)
        verify(Playback.playing)
        mouseClick(button)
        verify(!Playback.playing)
        actions.trigger("navigate.playPause")
        verify(Playback.playing)
        actions.trigger("navigate.playPause")
        verify(!Playback.playing)
    }

    function test_playbackMovesTheSelectionAndAStepPausesIt() {
        const start = Selection.frameDisplayIndex
        Playback.play()
        verify(Playback.playing)
        // Real time: the frames of the in-tree clip are 1/25 s apart or less.
        tryVerify(function () { return Selection.frameDisplayIndex > start }, 5000)
        compare(Selection.origin, "playback")
        keyClick(Qt.Key_Right)  // a step: playback stops
        verify(!Playback.playing)
        compare(Selection.origin, "navigator")
    }

    function test_closingTheFileStopsPlayback() {
        Playback.play()
        verify(Playback.playing)
        Project.closeAll()
        tryVerify(function () { return !Playback.playing })
    }
}
