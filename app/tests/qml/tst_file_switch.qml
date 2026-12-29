// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.454e (chapter 11 §11.2.3, §11.2.4, §11.8), through the real main window with real MP4s: the status bar's file
// menu and File ▸ Switch File make another open file the active one, and the views follow it; File ▸ Close All Files
// closes the project, asking first only when it has unsaved changes, also while an analysis and an export run.
// Ctrl+Shift+W reaching file.closeAll is the §11.4.3 row test of tst_Shortcuts.qml.

import QtQuick
import QtQuick.Controls
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "FileSwitch"
    when: windowShown

    readonly property url clip: Qt.resolvedUrl("../../../core/tests/data/container_stream/hevc.mp4")
    readonly property url other: Qt.resolvedUrl("../../../core/tests/data/container_stream/h264.mp4")

    Component {
        id: mainComponent

        Main {
            visible: true
            title: "OVT Studio"
        }
    }

    SignalSpy {
        id: exportSpy

        target: ExportActions
        signalName: "finished"
    }

    function init() {
        Project.closeAll()
        Project.discardRecovery()
        exportSpy.clear()
    }

    function cleanup() {
        Project.discardRecovery()
        Project.closeAll()
    }

    // The track the status bar names follows the active file once its index is ready: H.265 for hevc.mp4, H.264 for
    // h264.mp4.
    function activeTrackIs(codec) {
        return StreamSessions.activeIndex !== null && StreamSessions.trackText.indexOf(codec) >= 0
    }

    // A window with `clip` (distorted) and `other` (reference) open and indexed; `clip` is the active file. Each index is
    // seen through the active file (StreamSessions activates a file once its index is ready).
    function windowWithTwoFiles() {
        const window = createTemporaryObject(mainComponent, null)
        verify(window !== null)
        Project.openFile(clip)
        tryVerify(function () { return activeTrackIs("H.265") }, 20000, "hevc.mp4 indexed")
        Project.openReference(other)
        compare(Project.fileCount, 2)
        compare(Project.activeFile, Project.files[0].id)
        Project.activeFile = Project.files[1].id
        tryVerify(function () { return activeTrackIs("H.264") }, 20000, "h264.mp4 indexed")
        Project.activeFile = Project.files[0].id
        tryVerify(function () { return activeTrackIs("H.265") }, 5000)
        return window
    }

    // AT1: with two files open the status bar's file name is a menu of the open files; picking the other one makes it
    // the active file, and the stream views follow it.
    function test_statusBarMenuSwitchesTheActiveFile() {
        const window = windowWithTwoFiles()
        const button = findChild(window, "statusFile")
        verify(button !== null)
        verify(button.enabled)
        compare(button.text, "hevc.mp4")
        verify(findChild(window, "statusFileCaret").visible)  // the menu caret is drawn (#1863)
        tryVerify(function () { return activeTrackIs("H.265") }, 5000, StreamSessions.trackText)

        button.clicked()
        const menu = findChild(window, "statusFileMenu")
        tryVerify(function () { return menu.opened })
        compare(menu.count, 2)
        compare(menu.itemAt(0).text, "hevc.mp4 · distorted")  // Open Reference makes the first file the distorted one
        compare(menu.itemAt(1).text, "h264.mp4 · reference")
        verify(menu.itemAt(0).checked)
        verify(!menu.itemAt(1).checked)
        menu.itemAt(1).triggered()
        menu.close()

        compare(Project.activeFile, Project.files[1].id)
        compare(button.text, "h264.mp4")
        tryVerify(function () { return activeTrackIs("H.264") }, 5000, StreamSessions.trackText)
        verify(menu.itemAt(1).checked)
        verify(!menu.itemAt(0).checked)

        // Picking the active file again keeps it active and checked.
        button.clicked()
        tryVerify(function () { return menu.opened })
        menu.itemAt(1).toggle()
        menu.itemAt(1).toggled()
        menu.itemAt(1).triggered()
        menu.close()
        compare(Project.activeFile, Project.files[1].id)
        verify(menu.itemAt(1).checked)
        verify(!menu.itemAt(0).checked)
    }

    // AT2: File ▸ Switch File lists the same files, the active one checked, and switches the same way.
    function test_fileMenuSwitchFile() {
        const window = windowWithTwoFiles()
        const actions = window.menuBar.actions
        const items = actions.switchFileItems()
        compare(items.length, 2)
        compare(items[0].text, "hevc.mp4 · distorted")
        compare(items[1].text, "h264.mp4 · reference")
        const first = items[0].id
        const second = items[1].id
        verify(actions.isEnabled(second))
        verify(actions.isChecked(first))
        verify(!actions.isChecked(second))

        actions.trigger(second)
        compare(Project.activeFile, Project.files[1].id)
        verify(actions.isChecked(second))
        tryVerify(function () { return activeTrackIs("H.264") }, 5000, StreamSessions.trackText)
        actions.trigger(first)
        compare(Project.activeFile, Project.files[0].id)
        tryVerify(function () { return activeTrackIs("H.265") }, 5000, StreamSessions.trackText)

        // A file that closed is no longer offered; with one file the status bar name is plain.
        Project.removeFile(Project.files[1].id)
        verify(!actions.isEnabled(second))
        compare(actions.switchFileItems().length, 1)
        verify(!findChild(window, "statusFile").enabled)
        compare(findChild(window, "statusFile").text, "hevc.mp4")
        verify(!findChild(window, "statusFileCaret").visible)
        Project.closeAll()
        compare(actions.switchFileItems()[0].text, "No file open")
        verify(!actions.isEnabled("file.switch.none"))
        compare(findChild(window, "statusFile").text, "No file open")
    }

    // AT3: Close All Files on a project with unsaved changes asks first; Cancel keeps both files, Discard closes both and
    // the Welcome page returns.
    function test_closeAllAsksWhenDirty() {
        const window = windowWithTwoFiles()
        const actions = window.menuBar.actions
        const confirm = window.closeConfirmItem
        verify(Project.dirty)
        verify(actions.isEnabled("file.closeAll"))

        actions.trigger("file.closeAll")
        tryVerify(function () { return confirm.opened })
        verify(confirm.closingAll)
        compare(Project.fileCount, 2)  // nothing closes before the answer
        confirm.standardButton(Dialog.Cancel).clicked()
        tryVerify(function () { return !confirm.opened })
        compare(Project.fileCount, 2)

        actions.trigger("file.closeAll")
        tryVerify(function () { return confirm.opened })
        confirm.standardButton(Dialog.Discard).clicked()
        tryVerify(function () { return !confirm.opened })
        compare(Project.fileCount, 0)
        compare(Project.path, "")
        verify(!Project.hasRecovery())
        tryVerify(function () { return StreamSessions.sessionCount() === 0 })
        tryVerify(function () {
            const welcome = findChild(window, "welcomePage")
            return welcome !== null && welcome.visible && welcome.width > 0
        }, 5000, "the Welcome page")
        verify(!actions.isEnabled("file.closeAll"))
    }

    // AT4: a clean (saved) project closes all its files without asking.
    function test_closeAllCleanProjectDoesNotAsk() {
        const window = windowWithTwoFiles()
        const actions = window.menuBar.actions
        const confirm = window.closeConfirmItem
        verify(Project.saveAs(Platform.configDir + "/e.ovtproj"))
        verify(!Project.dirty)
        actions.trigger("file.closeAll")
        verify(!confirm.opened)
        compare(Project.fileCount, 0)
        tryVerify(function () { return StreamSessions.sessionCount() === 0 })
    }

    // Close All Files while an analysis and an export of the files run: the jobs are cancelled, the export reports
    // its result (written whole, or failed because the file closed, never a partial file), nothing is left running,
    // and the shell opens a file again afterwards.
    function test_closeAllWhileAnalysisAndExportRun() {
        const window = windowWithTwoFiles()
        const actions = window.menuBar.actions
        const target = Platform.configDir + "/close_all_container.json"
        verify(!ExportActions.exists(target))
        // The analysis jobs need an analysis plugin for the codec; without one only the export runs.
        if (AnalysisHost.store !== null) {
            for (let i = 0; i < 8; ++i)
                AnalysisHost.analyseFrame(i)
        }
        verify(ExportActions.run("file.export.containerJson", target, "", false))
        verify(Project.saveAs(Platform.configDir + "/f.ovtproj"))  // clean: Close All runs at once
        actions.trigger("file.closeAll")
        compare(Project.fileCount, 0)

        tryVerify(function () { return exportSpy.count === 1 }, 5000, "the export reports")
        const ok = exportSpy.signalArguments[0][2]
        if (ok)
            verify(ExportActions.exists(target), "a finished export wrote its file")
        else
            verify(!ExportActions.exists(target) && exportSpy.signalArguments[0][3].indexOf("closed") >= 0,
                   exportSpy.signalArguments[0][3])
        verify(!ExportActions.busy)
        tryVerify(function () { return JobsModel.activeCount === 0 }, 5000, "no job left running")
        tryVerify(function () { return StreamSessions.sessionCount() === 0 })
        verify(AnalysisHost.store === null)
        compare(testSetup.partFiles(Platform.configDir), [])  // no temporary export file left behind

        Project.openFile(clip)
        tryVerify(function () { return StreamSessions.activeIndex !== null && StreamSessions.activeIndex.frameCount > 0 }, 20000)
    }
}
