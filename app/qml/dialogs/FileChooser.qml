// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The file chooser of File ▸ Open…, Open Reference…, the Welcome page's Open project… (chapter 11 §11.2.3,
// WI-1.454c) and Save Project As… (WI-1.454d). It is the Qt Quick Dialogs FileDialog (native where the platform has
// one) and hands the chosen file to Project: openFile for Open… and Open project…, openReference for Open
// Reference…, saveAs for Save Project As… (whose replace confirmation is the dialog's own). Android opens through the
// Storage Access Framework instead (WI-A.452b), so the actions are not enabled there.

import QtQuick
import QtQuick.Dialogs
import OvtStudio

FileDialog {
    id: chooser

    // "file" (Open…), "reference" (Open Reference…), "project" (Open project…) or "saveAs" (Save Project As…).
    property string mode: "file"

    objectName: "fileChooser"
    fileMode: mode === "saveAs" ? FileDialog.SaveFile : FileDialog.OpenFile
    defaultSuffix: mode === "saveAs" ? "ovtproj" : ""
    title: mode === "reference" ? qsTr("Open reference") : mode === "project" ? qsTr("Open project")
         : mode === "saveAs" ? qsTr("Save project as") : qsTr("Open file")
    nameFilters: mode === "project" || mode === "saveAs"
        ? [qsTr("OVT projects (*.ovtproj)"), qsTr("All files (*)")]
        : [qsTr("Video and streams (*.mp4 *.m4v *.mov *.mkv *.webm *.ts *.mts *.m2ts *.h264 *.264 *.h265 *.265 *.hevc *.obu *.ivf *.av1 *.y4m *.yuv *.ovtproj)"),
           qsTr("All files (*)")]

    // Opens the chosen file; also what the tests call, since they cannot click a native dialog.
    function choose(url) {
        const path = url.toString()
        if (path === "")
            return
        if (mode === "saveAs")
            Project.saveAs(path)
        else if (mode === "reference")
            Project.openReference(path)
        else
            Project.openFile(path)
    }

    onAccepted: choose(selectedFile)
}
