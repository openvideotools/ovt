// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The context-menu gesture of §11.4.4 for a row, a cell or a tab: a right-click with a mouse, touchpad or stylus, or a
// 600 ms long-press on a touchscreen. Fills its parent and emits requested(x, y) in its parent's coordinates; the
// parent opens its menu there. A plain tap never requests the menu (#1602): a touch tap carries no mouse button, so a
// bare `TapHandler { acceptedButtons: Qt.RightButton }` fired on every tap.

import QtQuick

Item {
    id: root

    // Long-press time on a touchscreen, as TouchHandlers.longPressMs.
    property int longPressMs: 600

    signal requested(real x, real y)

    anchors.fill: parent

    TapHandler {
        objectName: "contextMenuRightClick"
        acceptedButtons: Qt.RightButton
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad | PointerDevice.Stylus
        onTapped: eventPoint => root.requested(eventPoint.position.x, eventPoint.position.y)
    }
    // A drag beyond the drag threshold cancels the press, so scrolling a list never opens a menu.
    TapHandler {
        objectName: "contextMenuLongPress"
        acceptedDevices: PointerDevice.TouchScreen
        longPressThreshold: root.longPressMs / 1000
        gesturePolicy: TapHandler.DragThreshold
        onLongPressed: root.requested(point.position.x, point.position.y)
    }
}
