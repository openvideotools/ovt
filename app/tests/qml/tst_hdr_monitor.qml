// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// WI-1.463b (chapter 11 §11.10): View ▸ HDR monitor window opens a second window holding only a Picture panel (AT1,
// window half; the picture following is ovt_tests_app_picture), Ctrl+H applies to the focused window only (AT2, state
// half; the XDR run is docs/acceptance/wi/WI-1.463b.md), and closing and reopening keeps the window's geometry (step 3).

import QtQuick
import QtQuick.Controls
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "HdrMonitor"
    when: windowShown

    Component {
        id: mainComponent

        Main {
            visible: true
            title: "OVT Studio"
        }
    }

    function createMain() {
        const window = createTemporaryObject(mainComponent, null)
        verify(window !== null)
        return window
    }

    function cleanup() {
        HdrMonitor.open = false
        HdrView.reset()
        DisplayCaps.setCaps({"hdr_capable": false, "reason": "", "source": "none"})
        HdrMonitor.caps.setCaps({"hdr_capable": false, "reason": "", "source": "none"})
        DockModel.monitorWindow = Qt.rect(0, 0, 0, 0)
    }

    function sameRect(r, x, y, w, h) {
        return r.x === x && r.y === y && r.width === w && r.height === h
    }

    function viewMenuEntry(actions, id) {
        for (const menu of actions.menus) {
            if (menu.text !== "View")
                continue
            for (const entry of menu.items)
                if (entry.id === id)
                    return entry
        }
        return null
    }

    // AT1, window half: the checkable View entry opens a second window with a Picture panel and no Welcome page.
    function test_viewMenuOpensSecondWindow() {
        const window = createMain()
        const actions = window.menuBar.actions
        const entry = viewMenuEntry(actions, "view.hdrMonitor")
        verify(entry !== null)
        compare(entry.text, "HDR monitor window")
        verify(entry.checkable)
        verify(actions.isEnabled("view.hdrMonitor"))
        verify(!actions.isChecked("view.hdrMonitor"))
        compare(window.hdrMonitorWindow, null)

        actions.trigger("view.hdrMonitor")
        verify(HdrMonitor.open)
        verify(actions.isChecked("view.hdrMonitor"))
        const monitor = window.hdrMonitorWindow
        verify(monitor !== null)
        compare(monitor.objectName, "hdrMonitorWindow")
        verify(monitor !== window)
        tryVerify(() => monitor.visible)
        compare(monitor.panel.monitor, true)
        compare(monitor.panel.controller.selection, Selection)  // bound to the main window's selection
        const welcome = findChild(monitor, "welcomePage")
        verify(welcome !== null)
        verify(!welcome.visible)
        verify(findChild(monitor, "hdrMonitorEmpty").visible)  // no file open

        actions.trigger("view.hdrMonitor")
        verify(!HdrMonitor.open)
        tryCompare(window, "hdrMonitorWindow", null)
    }

    // The window's close button unchecks the menu entry.
    function test_closingTheWindowUnchecks() {
        const window = createMain()
        HdrMonitor.open = true
        const monitor = window.hdrMonitorWindow
        verify(monitor !== null)
        monitor.close()
        verify(!HdrMonitor.open)
        verify(!window.menuBar.actions.isChecked("view.hdrMonitor"))
    }

    // AT2, state half: main window on an SDR display, monitor window on an XDR display. Ctrl+H in the monitor window
    // requests NATIVE for that window only; the main window's request (HdrView.hdrOutput) does not move.
    function test_ctrlHAppliesToTheFocusedWindow() {
        const window = createMain()
        const actions = window.menuBar.actions
        DisplayCaps.setCaps({"hdr_capable": false, "reason": "display has no EDR headroom", "source": "NSScreen"})
        HdrMonitor.open = true
        const monitor = window.hdrMonitorWindow
        verify(monitor !== null)
        HdrMonitor.caps.setCaps({"hdr_capable": true, "headroom": 4, "potential_headroom": 16, "source": "NSScreen"})

        monitor.keyRouter.trigger("view.hdrOutput")
        verify(HdrMonitor.hdrOutput)
        verify(!HdrView.hdrOutput)
        verify(!actions.isChecked("view.hdrOutput"))

        // The main window's Ctrl+H on its SDR display does nothing (R-ARCH-2) and leaves the monitor alone.
        actions.trigger("view.hdrOutput")
        verify(!HdrView.hdrOutput)
        verify(HdrMonitor.hdrOutput)

        monitor.keyRouter.trigger("view.hdrOutput")
        verify(!HdrMonitor.hdrOutput)

        // The monitor window's other keys: the Picture's zoom goes to its own Picture, not the main window's.
        const mainPanel = findChild(window, "picturePanel")
        verify(mainPanel !== null)
        mainPanel.controller.planeMode = 0
        monitor.panel.controller.planeMode = 0
        monitor.keyRouter.trigger("view.plane.y")
        compare(monitor.panel.controller.planeMode, 1)
        compare(mainPanel.controller.planeMode, 0)
    }

    // Step 3: closing and reopening keeps the window geometry (DockModel.monitorWindow, saved with the layout).
    function test_reopenKeepsGeometry() {
        const window = createMain()
        HdrMonitor.open = true
        let monitor = window.hdrMonitorWindow
        verify(monitor !== null)
        monitor.x = 120
        monitor.y = 80
        monitor.width = 400
        monitor.height = 260
        // The window system reports the move and resize asynchronously.
        tryVerify(() => sameRect(DockModel.monitorWindow, 120, 80, 400, 260))
        HdrMonitor.open = false
        tryCompare(window, "hdrMonitorWindow", null)
        verify(sameRect(DockModel.monitorWindow, 120, 80, 400, 260))

        HdrMonitor.open = true
        monitor = window.hdrMonitorWindow
        verify(monitor !== null)
        compare(monitor.x, 120)
        compare(monitor.y, 80)
        compare(monitor.width, 400)
        compare(monitor.height, 260)
    }
}
