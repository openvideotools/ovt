// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Touch column of the gesture table (chapter 11 §11.4.4, §11.5.3; WI-A.453): pinch (two fingers, centroid = the
// cursor of the mouse gesture), two-finger drag, long-press (600 ms) and two-finger tap. The item reports the
// gestures as signals; the panel decides what each one does, so the mouse and the touch paths end in the same
// controller call. Put it inside the item the gestures apply to and size it to that item (`anchors.fill: parent`).
//
// Only touch screens (and the touch pad's two-finger gestures) are accepted: a mouse press never starts a
// long-press, and the mouse wheel stays with the panel's `MouseArea` / `WheelHandler`. A stylus is a mouse with
// hover (§11.5.3), so it is not accepted here either.
//
// Coordinates of every signal are item-local, in item pixels.

import QtQuick

Item {
    id: root

    // Long-press duration of §11.4.4 (Ctrl+click, Shift+drag and right-click on a mouse).
    property int longPressMs: 600
    // A two-finger tap: both fingers down and up within this time, centroid moved less than `tapSlop`.
    property int twoFingerTapMs: 300
    property real tapSlop: 12
    // Gestures are off while false (a panel with nothing to zoom).
    property bool gesturesEnabled: true

    readonly property bool pinching: pinch.active
    // Two or more fingers are down: a panel's one-finger pan or range drag (the synthesized mouse drag) must not start,
    // and one that started before the second finger landed is taken back; the two-finger gestures own the touch.
    readonly property bool multiTouch: touchPoints >= 2
    // Fingers down on the item, counted by the two PointHandlers below. Not from the PinchHandler's grabs: with Qt
    // 6.8.3 it holds a passive grab of one point only while two fingers are down, so a count of grabs said 1 and the
    // one-finger pan went on under the pinch (#1522).
    readonly property int touchPoints: (finger1.active ? 1 : 0) + (finger2.active ? 1 : 0)
    // When the last two-finger gesture ended (Date.now()), for partOfMultiTouch().
    property double multiTouchEndedAt: 0

    onMultiTouchChanged: if (!multiTouch) multiTouchEndedAt = Date.now()

    // The fingers' centroid when the second finger landed: where a two-finger pan starts (#1688). A finger that
    // moved alone before that (a one-finger pan or nothing) is not part of the two-finger travel.
    property point twoFingerStart
    property bool twoFingerStartKnown: false

    onTouchPointsChanged: {
        if (touchPoints === 2) {
            const a = finger1.point.position
            const b = finger2.point.position
            twoFingerStart = Qt.point((a.x + b.x) / 2, (a.y + b.y) / 2)
            twoFingerStartKnown = true
        } else if (touchPoints === 0) {
            twoFingerStartKnown = false
        }
    }

    // True while two fingers are down and for a double-click interval after they lift. A double-click the panel
    // receives then is the first finger of that gesture paired with the next press (a drag straight after a pinch),
    // not a double-tap, and must not fit the view (WI-A.453b, reviewer R1).
    function partOfMultiTouch() {
        return multiTouch || Date.now() - multiTouchEndedAt <= Qt.styleHints.mouseDoubleClickInterval
    }

    // The zoom factor since the previous signal (> 1 zooms in) and the centroid it applies to.
    signal pinchZoom(real factor, real x, real y)
    // The centroid moved by (dx, dy) since the previous signal: the two-finger drag.
    signal pinchPan(real dx, real dy)
    // A finger stayed down for `longPressMs` without moving beyond the drag threshold.
    signal longPressed(real x, real y)
    // Two fingers tapped together: right-click on the mouse.
    signal twoFingerTapped(real x, real y)

    PinchHandler {
        id: pinch

        property real lastScale: 1
        property point lastCentroid

        enabled: root.gesturesEnabled
        target: null  // report only: the picture is moved by the controller, not by the handler
        acceptedDevices: PointerDevice.TouchScreen | PointerDevice.TouchPad
        minimumPointCount: 2
        maximumPointCount: 2
        // The rotation of two fingers is not a gesture of the table.
        minimumRotation: -1e9
        maximumRotation: 1e9

        onActiveChanged: {
            if (active) {
                lastScale = 1
                // The handler activates only once the fingers moved past the drag threshold, and on a slow device
                // that first move can be one large coalesced event. Pan from where the two-finger gesture began, so
                // the content follows its whole travel (#1688): counting from the activation point dropped it.
                // Not centroid.pressPosition: that averages each finger's own press point, so a finger that moved
                // alone first would add half its travel.
                const p = centroid.position
                const p0 = root.twoFingerStartKnown ? root.twoFingerStart : centroid.pressPosition
                lastCentroid = p
                if (p.x !== p0.x || p.y !== p0.y)
                    root.pinchPan(p.x - p0.x, p.y - p0.y)
            }
        }
        onActiveScaleChanged: {
            if (!active || activeScale <= 0 || lastScale <= 0)
                return
            const factor = activeScale / lastScale
            lastScale = activeScale
            if (factor !== 1)
                root.pinchZoom(factor, centroid.position.x, centroid.position.y)
        }
        onCentroidChanged: {
            if (!active)
                return
            const p = centroid.position
            const dx = p.x - lastCentroid.x
            const dy = p.y - lastCentroid.y
            lastCentroid = p
            if (dx !== 0 || dy !== 0)
                root.pinchPan(dx, dy)
        }
    }

    // Each PointHandler follows one finger (a passive grab, so nothing else loses the touch); two of them see the
    // second finger the moment it lands.
    PointHandler {
        id: finger1

        enabled: root.gesturesEnabled
        acceptedDevices: PointerDevice.TouchScreen | PointerDevice.TouchPad
    }
    PointHandler {
        id: finger2

        enabled: root.gesturesEnabled
        acceptedDevices: PointerDevice.TouchScreen | PointerDevice.TouchPad
    }

    // One finger held 600 ms. TapHandler's longPressThreshold also cancels the press when the finger drags
    // farther than the drag threshold, so a pan never turns into a long-press.
    TapHandler {
        id: longPress

        enabled: root.gesturesEnabled
        acceptedDevices: PointerDevice.TouchScreen
        longPressThreshold: root.longPressMs / 1000
        gesturePolicy: TapHandler.DragThreshold
        onLongPressed: {
            const p = point.position
            root.longPressed(p.x, p.y)
        }
    }

    // Two-finger tap. A second finger makes the PinchHandler take a passive grab of the touch points; if the fingers
    // lift within `twoFingerTapMs` and no pinch started, that was a tap. Decided on the first release.
    Connections {
        target: pinch
        enabled: root.gesturesEnabled

        property double downAt: 0
        property point downCentroid
        property int pointsDown: 0
        property bool pinched: false

        function onGrabChanged(transition, point) {
            if (transition === PointerDevice.GrabPassive) {
                pointsDown += 1
                if (pointsDown === 2) {
                    downAt = Date.now()
                    downCentroid = pinch.centroid.position
                    pinched = false
                }
            } else if (transition === PointerDevice.GrabExclusive) {
                pinched = true  // the pinch took the touch: not a tap
            } else if (transition === PointerDevice.UngrabPassive || transition === PointerDevice.CancelGrabPassive) {
                if (pointsDown === 2 && transition === PointerDevice.UngrabPassive && !pinched
                        && Date.now() - downAt <= root.twoFingerTapMs) {
                    const c = downCentroid
                    root.twoFingerTapped(c.x, c.y)
                }
                pointsDown = Math.max(0, pointsDown - 1)
            }
        }
    }
}
