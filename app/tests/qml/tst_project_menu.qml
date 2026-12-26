// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.454d (chapter 11 §11.2.3, §11.2.6, §11.8), through the real main window with a real MP4: Save Project As…
// writes the project through the file chooser and a fresh shell restores it; an autosave newer than its project is
// offered for recovery at start-up (Recover restores it, Discard deletes it); Close File closes the active file and
// the last one returns to the Welcome page; Save Project on an untitled project shows the Save As chooser.
//
// The acceptance tests of WI-1.454d as ruled on #1275 (spec pass 85). "Killed and relaunched" is a fresh shell
// (a second engine with its own Project, Bookmarks and Settings) started on the project file, while the first one
// is left as it is: nothing it holds is written on the way.

import QtQuick
import QtQuick.Controls
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "ProjectMenu"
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

    function init() {
        Project.closeAll()
        Project.discardRecovery()
    }

    function cleanup() {
        testSetup.closeShell()
        Project.discardRecovery()
        Project.closeAll()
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

    function projectPath(name) {
        return Platform.configDir + "/" + name
    }

    // Navigate ▸ Add Bookmark on frame 0 of the open file.
    function addBookmark() {
        Selection.selectFrame(0, 0, "test")
        verify(Bookmarks.addBookmark() !== "", "a bookmark on frame 0")
    }

    // Qt's Qt Quick file dialog: in the window's overlay (Qt 6.4) or in a popup window of its own (Qt 6.8; see
    // tst_file_menu.qml).
    function dialogItem(window, objectName) {
        let found = null
        tryVerify(function () {
            found = findByName(window.contentItem.parent, objectName)
            const popup = testSetup.popupWindowContent()
            if (found === null && popup !== null)
                found = findByName(popup, objectName)
            return found !== null && found.visible
        }, 5000, "Qt's file dialog shows " + objectName)
        return found
    }

    function findByText(item, text) {
        if (item.text === text && item.clicked !== undefined)
            return item
        const kids = item.children
        for (let i = 0; i < kids.length; ++i) {
            const found = findByText(kids[i], text)
            if (found)
                return found
        }
        return null
    }

    // A window with `clip` open and indexed, and one bookmark on its current frame.
    function windowWithBookmark() {
        const window = createTemporaryObject(mainComponent, null)
        verify(window !== null)
        Project.openFile(clip)
        tryVerify(function () { return StreamSessions.activeIndex !== null && StreamSessions.activeIndex.frameCount > 0 }, 20000)
        addBookmark()
        compare(Bookmarks.bookmarkCount, 1)
        return window
    }

    // Drives the chooser in save mode as a person does: the action is triggered, the FileDialog shows in save mode, the
    // name is typed into its file name field (without the suffix, which the dialog adds) and Save is pressed. The
    // controls are Qt's own; the test sets the text and emits the button's click (TestCase events go to the test
    // window). `name` is a new file in the config directory, so the dialog's replace confirmation does not appear.
    function saveThroughChooser(window, id, name) {
        const chooser = window.fileChooserItem
        chooser.currentFolder = "file://" + Platform.configDir
        window.menuBar.actions.trigger(id)
        tryVerify(function () { return chooser.visible })
        compare(chooser.mode, "saveAs")
        compare(chooser.fileMode, 2)  // FileDialog.SaveFile
        const field = dialogItem(window, "fileNameTextField")
        field.text = name.replace(/\.ovtproj$/, "")
        field.textEdited()  // what typing emits
        field.editingFinished()
        const save = findByText(field.parent.parent, "Save")
        verify(save !== null)
        tryVerify(function () { return save.enabled })
        save.clicked()
        tryVerify(function () { return !chooser.visible })
    }

    // AT1: Save Project As… writes a.ovtproj through the chooser; a fresh shell started on it restores the file and the
    // bookmark.
    function test_saveAsThenRelaunchRestoresFileAndBookmark() {
        const window = windowWithBookmark()
        const path = projectPath("a.ovtproj")
        saveThroughChooser(window, "file.saveAs", "a.ovtproj")
        compare(Project.path, path)
        verify(!Project.dirty)
        verify(!Project.hasRecovery())

        verify(testSetup.launchShell(path))
        tryVerify(function () { return testSetup.shellFileCount() === 1 }, 5000)
        tryVerify(function () { return testSetup.shellBookmarkCount() === 1 }, 5000)
        verify(!testSetup.shellRecoveryShown())  // a clean save leaves nothing to recover
    }

    // AT2: an autosave newer than its project is offered at start-up; Recover restores it; Discard (a separate run)
    // deletes it, and the next start shows no prompt.
    function test_recoveryPromptRecoverAndDiscard() {
        const window = createTemporaryObject(mainComponent, null)
        verify(window !== null)
        Project.openFile(clip)
        tryVerify(function () { return StreamSessions.activeIndex !== null && StreamSessions.activeIndex.frameCount > 0 }, 20000)
        const path = projectPath("b.ovtproj")
        verify(Project.saveAs(path))  // the project as saved: no bookmark
        addBookmark()
        verify(Project.dirty)
        verify(Project.autosaveNow())  // the autosave holds the bookmark; the app then "crashes"
        verify(Project.hasRecovery())

        verify(testSetup.launchShell(path))
        tryVerify(function () { return testSetup.shellRecoveryShown() }, 5000, "the recovery prompt")
        compare(testSetup.shellBookmarkCount(), 0)
        testSetup.shellChooseRecovery(true)
        tryVerify(function () { return testSetup.shellBookmarkCount() === 1 }, 5000, "the autosaved bookmark")
        verify(!testSetup.shellRecoveryShown())
        testSetup.closeShell()

        verify(testSetup.launchShell(path))
        tryVerify(function () { return testSetup.shellRecoveryShown() }, 5000, "the prompt again: Recover kept the autosave")
        testSetup.shellChooseRecovery(false)
        verify(!testSetup.shellRecoveryShown())
        verify(!Project.hasRecovery())  // the same <path>.autosave is gone
        compare(testSetup.shellBookmarkCount(), 0)
        testSetup.closeShell()

        verify(testSetup.launchShell(path))
        tryVerify(function () { return testSetup.shellFileCount() === 1 }, 5000)
        wait(100)
        verify(!testSetup.shellRecoveryShown())
    }

    // AT3: with a main file and a reference open, Close File with the reference active closes only the reference;
    // closing the last file returns to the Welcome page and leaves no stream session. Only the close that would
    // empty an unsaved project asks.
    function test_closeFileClosesTheActiveFile() {
        const window = createTemporaryObject(mainComponent, null)
        verify(window !== null)
        const actions = window.menuBar.actions
        const confirm = window.closeConfirmItem
        verify(!actions.isEnabled("file.close"))
        Project.openFile(clip)
        Project.openReference(other)
        compare(Project.fileCount, 2)
        tryVerify(function () { return StreamSessions.sessionCount() === 2 }, 5000)
        verify(actions.isEnabled("file.close"))
        tryVerify(function () { return !findChild(window, "welcomePage").visible })

        Project.activeFile = Project.files[1].id
        compare(Project.files[1].role, "reference")
        actions.trigger("file.close")
        verify(!confirm.opened)
        compare(Project.fileCount, 1)
        compare(Project.files[0].name, "hevc.mp4")
        tryVerify(function () { return StreamSessions.sessionCount() === 1 })

        verify(Project.dirty)
        actions.trigger("file.close")
        tryVerify(function () { return confirm.opened })
        compare(Project.fileCount, 1)  // nothing closes before the answer
        confirm.standardButton(Dialog.Discard).clicked()
        tryVerify(function () { return !confirm.opened })
        compare(Project.fileCount, 0)
        compare(Project.path, "")
        tryVerify(function () { return StreamSessions.sessionCount() === 0 })
        tryVerify(function () {
            const welcome = findChild(window, "welcomePage")
            return welcome !== null && welcome.visible && welcome.width > 0
        }, 5000, "the Welcome page")
        verify(!actions.isEnabled("file.close"))
    }

    // Cancel keeps the project; a saved, clean project closes its last file without asking.
    function test_closeLastFileCancelAndCleanProject() {
        const window = createTemporaryObject(mainComponent, null)
        verify(window !== null)
        const actions = window.menuBar.actions
        const confirm = window.closeConfirmItem
        Project.openFile(clip)
        actions.trigger("file.close")
        tryVerify(function () { return confirm.opened })
        confirm.standardButton(Dialog.Cancel).clicked()
        tryVerify(function () { return !confirm.opened })
        compare(Project.fileCount, 1)

        verify(Project.saveAs(projectPath("c.ovtproj")))
        verify(!Project.dirty)
        actions.trigger("file.close")
        verify(!confirm.opened)
        compare(Project.fileCount, 0)
    }

    // AT4: Save Project on an untitled project shows the Save As chooser; on a saved project it saves in place.
    function test_saveUntitledShowsSaveAs() {
        const window = createTemporaryObject(mainComponent, null)
        verify(window !== null)
        const actions = window.menuBar.actions
        const chooser = window.fileChooserItem
        verify(!actions.isEnabled("file.save"))
        Project.openFile(clip)
        compare(Project.path, "")
        verify(actions.isEnabled("file.save"))
        verify(actions.isEnabled("file.saveAs"))
        verify(actions.isEnabled("file.newWindow"))

        saveThroughChooser(window, "file.save", "d.ovtproj")
        compare(Project.path, projectPath("d.ovtproj"))
        verify(!Project.dirty)

        Project.setRole(Project.files[0].id, "single")  // a change
        verify(Project.dirty)
        actions.trigger("file.save")
        verify(!chooser.visible)
        verify(!Project.dirty)
    }
}
