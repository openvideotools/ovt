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
//
// #1388 (reviewer D's ruling, delivered with WI-1.454e): launched with a media file while an older untitled autosave
// exists, Recover keeps that file, and nothing autosaves until the prompt is answered.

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

    // #1866: a file the operating system hands to the app while the recovery prompt is up waits for the answer; it is
    // then opened like any file (here a second file, so it asks "Open as").
    function test_systemOpenWaitsForTheRecoveryPrompt() {
        const window = createTemporaryObject(mainComponent, null)
        verify(window !== null)
        Project.openFile(clip)
        tryVerify(function () { return StreamSessions.activeIndex !== null && StreamSessions.activeIndex.frameCount > 0 }, 20000)
        const path = projectPath("c.ovtproj")
        verify(Project.saveAs(path))
        addBookmark()
        verify(Project.autosaveNow())
        verify(Project.hasRecovery())

        verify(testSetup.launchShell(path))
        tryVerify(function () { return testSetup.shellRecoveryShown() }, 5000, "the recovery prompt")
        const before = testSetup.shellFileCount()
        testSetup.shellOpenFromSystem(other.toString())
        wait(200)
        verify(!testSetup.shellOpenAsVisible())  // held: the prompt is still up
        compare(testSetup.shellFileCount(), before)
        testSetup.shellChooseRecovery(false)
        tryVerify(function () { return testSetup.shellOpenAsVisible() }, 5000, "the held file asks Open as")
        testSetup.closeShell()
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

    // #1388 (reviewer D's ruling): launched with a media file while an older untitled autosave exists. The autosave
    // holds `clip` (A); the shell is launched with `which` (B, or A again).
    function untitledAutosaveOf(file) {
        Project.openFile(file)
        verify(Project.path === "")
        verify(Project.autosaveNow())
        verify(Project.hasRecovery())
        Project.closeAll()  // leaves the autosave; the test engine now holds nothing
        return Platform.configDir + "/untitled.ovtproj.autosave"
    }

    function shellNames() {
        return testSetup.shellFiles().map(f => f.name)
    }

    function shellActiveName() {
        const files = testSetup.shellFiles()
        const active = testSetup.shellActiveFile()
        const found = files.find(f => f.id === active)
        return found ? found.name : ""
    }

    // Recover keeps the launch file: A and B, B active and listed once; the prompt names B and needs a choice.
    function test_recoverKeepsTheLaunchFile() {
        untitledAutosaveOf(clip)
        verify(testSetup.launchShell(other))
        tryVerify(function () { return testSetup.shellRecoveryShown() }, 5000, "the recovery prompt")
        verify(testSetup.shellRecoveryProperty("message").indexOf("The file you opened (h264.mp4) is added") >= 0,
               testSetup.shellRecoveryProperty("message"))
        compare(testSetup.shellRecoveryProperty("closePolicy"), Popup.NoAutoClose)
        testSetup.shellChooseRecovery(true)
        tryVerify(function () { return testSetup.shellFileCount() === 2 }, 5000)
        compare(shellNames().sort(), ["h264.mp4", "hevc.mp4"])
        compare(shellActiveName(), "h264.mp4")
        compare(testSetup.shellFiles().find(f => f.name === "h264.mp4").role, "distorted")
        verify(!testSetup.shellRecoveryShown())
    }

    // Launched with the file the autosave already holds: it is listed once and active.
    function test_recoverWithTheSameFileListsItOnce() {
        untitledAutosaveOf(clip)
        verify(testSetup.launchShell(clip))
        tryVerify(function () { return testSetup.shellRecoveryShown() }, 5000, "the recovery prompt")
        testSetup.shellChooseRecovery(true)
        tryVerify(function () { return testSetup.shellFileCount() === 1 }, 5000)
        wait(50)
        compare(shellNames(), ["hevc.mp4"])
        compare(shellActiveName(), "hevc.mp4")
    }

    // Discard keeps only the launch file, deletes the autosave, and the next launch shows no prompt.
    function test_discardKeepsOnlyTheLaunchFile() {
        untitledAutosaveOf(clip)
        verify(testSetup.launchShell(other))
        tryVerify(function () { return testSetup.shellRecoveryShown() }, 5000, "the recovery prompt")
        testSetup.shellChooseRecovery(false)
        compare(shellNames(), ["h264.mp4"])
        verify(!Project.hasRecovery())
        testSetup.closeShell()

        verify(testSetup.launchShell(other))
        tryVerify(function () { return testSetup.shellFileCount() === 1 }, 5000)
        wait(100)
        verify(!testSetup.shellRecoveryShown())
    }

    // While the prompt is open nothing autosaves: the autosave on offer keeps its bytes.
    function test_noAutosaveWhileThePromptIsOpen() {
        const autosave = untitledAutosaveOf(clip)
        const before = testSetup.fileDigest(autosave)
        verify(before !== "")
        verify(testSetup.launchShell(other))
        tryVerify(function () { return testSetup.shellRecoveryShown() }, 5000, "the recovery prompt")
        verify(!testSetup.shellAutosaveNow())
        compare(testSetup.fileDigest(autosave), before)
        testSetup.shellChooseRecovery(true)
        verify(testSetup.shellAutosaveNow())  // resumed once answered
        verify(testSetup.fileDigest(autosave) !== before)
    }

    // D2 on WI-1.454e: Escape on the prompt (no launch file) decides later. The offered autosave is set aside and
    // offered again at the next start, and autosaving resumes on the usual path without touching it.
    function test_escapeSetsTheAutosaveAsideAndAutosaveResumes() {
        const autosave = untitledAutosaveOf(clip)
        const aside = autosave + ".prev"
        const before = testSetup.fileDigest(autosave)
        verify(testSetup.launchShell())
        tryVerify(function () { return testSetup.shellRecoveryShown() }, 5000, "the recovery prompt")
        compare(testSetup.shellRecoveryProperty("closePolicy"), Popup.CloseOnEscape)
        testSetup.shellPressEscape()
        tryVerify(function () { return !testSetup.shellRecoveryShown() }, 5000, "the prompt closes on Escape")
        compare(testSetup.fileDigest(aside), before)
        verify(testSetup.shellAutosaveNow())  // resumed
        verify(testSetup.fileDigest(autosave) !== "")
        compare(testSetup.fileDigest(aside), before)  // the next autosave leaves it alone
        testSetup.closeShell()

        // That session's own autosave goes the way closing an unsaved project removes it; the one set aside is offered.
        Project.discardAutosave()
        verify(Project.hasRecovery())
        verify(testSetup.launchShell())
        tryVerify(function () { return testSetup.shellRecoveryShown() }, 5000, "offered again")
        testSetup.shellChooseRecovery(true)
        tryVerify(function () { return testSetup.shellFileCount() === 1 }, 5000)
        compare(shellNames(), ["hevc.mp4"])
    }
}
