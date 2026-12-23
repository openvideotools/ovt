// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The file chooser of File ▸ Open…, Open Reference… and the Welcome page's Open project… (chapter 11 §11.2.3,
// WI-1.454c). It is the Qt Quick Dialogs FileDialog (native where the platform has one) and hands the chosen file to
// Project: openFile for Open… and Open project…, openReference for Open Reference…. Android opens through the
// Storage Access Framework instead (WI-A.452b), so the actions are not enabled there.
//
// SPEC-ASSUMPTION(#1275): WI-1.454c; the follow-up of WI-1.454 step 5 is switched on here.

import QtQuick
import QtQuick.Dialogs
import OvtStudio

FileDialog {
    id: chooser

    // "file" (Open…), "reference" (Open Reference…) or "project" (Open project…).
    property string mode: "file"

    objectName: "fileChooser"
    fileMode: FileDialog.OpenFile
    title: mode === "reference" ? qsTr("Open reference") : mode === "project" ? qsTr("Open project") : qsTr("Open file")
    nameFilters: mode === "project"
        ? [qsTr("OVT projects (*.ovtproj)"), qsTr("All files (*)")]
        : [qsTr("Video and streams (*.mp4 *.m4v *.mov *.mkv *.webm *.ts *.mts *.m2ts *.h264 *.264 *.h265 *.265 *.hevc *.obu *.ivf *.av1 *.y4m *.yuv *.ovtproj)"),
           qsTr("All files (*)")]

    // Opens the chosen file; also what the tests call, since they cannot click a native dialog.
    function choose(url) {
        const path = url.toString()
        if (path === "")
            return
        if (mode === "reference")
            Project.openReference(path)
        else
            Project.openFile(path)
    }

    onAccepted: choose(selectedFile)
}
