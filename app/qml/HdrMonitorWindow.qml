// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The HDR monitor window (chapter 11 §11.2.1, §11.10 WI-1.463b): a second ApplicationWindow holding only a Picture
// panel, opened by View ▸ HDR monitor window and typically dragged to an HDR display. Desktop only (CMake leaves this
// file out of the Android build). State lives in the HdrMonitor singleton (hdr_monitor_window.h):
//
//   - the panel's PictureController is bound to the same Selection as the main window, and its PictureHost follows
//     the main window's host (PictureView.qml, `monitor`), so stepping in the main window updates this window on its
//     next frame;
//   - the panel has its own NativeSurfaceHost, requested by this window's Ctrl+H (HdrMonitor.hdrOutput) and described
//     by this window's display (HdrMonitor.caps, probed while this window is active), so only the focused window
//     switches to NATIVE; the UI chrome stays SDR (FR-HDR-101);
//   - the geometry is kept in the layout (DockModel.monitorWindow): closing and reopening puts the window back.

import QtQuick
import QtQuick.Controls
import QtQuick.Window
import OvtStudio

ApplicationWindow {
    id: monitorWindow

    objectName: "hdrMonitorWindow"

    // The main window's Actions: window shortcuts this window does not handle itself go there (Ctrl+O, Ctrl+Q, …).
    property var mainActions: null
    readonly property alias panel: panel
    // The window's shortcuts call this; tests call it too.
    readonly property alias keyRouter: keyRouter
    // False until the saved geometry was applied, so that the window system's first placement is not saved over it.
    property bool geometryRestored: false

    title: qsTr("HDR monitor")
    width: 960
    height: 540
    minimumWidth: 320
    minimumHeight: 180
    color: OvtStyle.window
    visible: true

    // The saved rect, if it still lies on a screen (a display may have been unplugged since).
    function restoreGeometry() {
        const r = DockModel.monitorWindow
        if (r.width > 0 && r.height > 0) {
            const screens = Qt.application.screens
            for (let i = 0; i < screens.length; ++i) {
                const s = screens[i]
                if (r.x < s.virtualX + s.width && r.x + r.width > s.virtualX && r.y < s.virtualY + s.height
                        && r.y + r.height > s.virtualY) {
                    monitorWindow.x = r.x
                    monitorWindow.y = r.y
                    monitorWindow.width = r.width
                    monitorWindow.height = r.height
                    break
                }
            }
        }
        geometryRestored = true
    }

    function saveGeometry() {
        if (geometryRestored && visible && width > 0 && height > 0)
            DockModel.monitorWindow = Qt.rect(x, y, width, height)
    }

    Component.onCompleted: restoreGeometry()
    onXChanged: saveGeometry()
    onYChanged: saveGeometry()
    onWidthChanged: saveGeometry()
    onHeightChanged: saveGeometry()
    onActiveChanged: HdrMonitor.active = active
    onScreenChanged: HdrMonitor.screenChanged()
    onClosing: {
        saveGeometry()
        HdrMonitor.open = false
    }

    PicturePanel {
        id: panel

        anchors.fill: parent
        panelId: "picture"
        monitor: true
    }

    EmptyState {
        objectName: "hdrMonitorEmpty"
        anchors.fill: parent
        visible: Project.fileCount === 0
        text: qsTr("Open a file in the main window to show its picture here.")
    }

    // Ctrl+H applies to this window (step 2); the Picture's zoom and plane keys to this window's Picture; every other
    // window shortcut does what it does in the main window.
    QtObject {
        id: keyRouter

        function trigger(id) {
            if (id === "view.hdrOutput")
                HdrMonitor.toggleHdrOutput()
            else if (!panel.controller.handleAction(id) && monitorWindow.mainActions)
                monitorWindow.mainActions.trigger(id)
        }
    }

    ShortcutLayer {
        actions: keyRouter
    }
}
