// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Slot B of the Dual view (chapter 11 §11.3.2, FR-GUI-021; WI-2.489): a second PictureView (PictureHost + VideoSurface,
// EMBEDDED) with its own PictureController, overlay modes and FrameAnalysis store (all from the panel's
// DualViewController), decoding B's file. PicturePanel loads it by URL next to slot A while Dual view is on and
// destroys it when Dual view ends, so B's GPU memory is only held while it shows. Slot A is the panel's own surface.
//
// Input mirrors slot A's mouse gestures (§11.4.4): a left or middle drag pans, the wheel zooms about the pointer, a
// double-click fits. Whatever B's controller changes, the DualViewController mirrors to A for the locked properties.

import QtQuick
import QtQuick.Controls
import QtQuick.Window
import OvtStudio

Item {
    id: slot

    objectName: "dualViewPanel"

    // The panel's DualViewController.
    property var dual: null
    readonly property alias view: view
    readonly property real dpr: Screen.devicePixelRatio > 0 ? Screen.devicePixelRatio : 1

    clip: true

    PictureView {
        id: view

        anchors.fill: parent
        secondary: true
        controller: slot.dual ? slot.dual.controllerB : null
        overlayModes: slot.dual ? slot.dual.modesB : null
        overlayStore: !slot.dual ? null : (slot.dual.bSharesA ? AnalysisHost.store : slot.dual.analysisB.store)
        overlayFrame: slot.dual ? slot.dual.frameBDecodeIndex : -1
        fileId: slot.dual ? slot.dual.bFileId : ""
    }

    // B's viewport in device pixels.
    Binding {
        target: slot.dual ? slot.dual.controllerB : null
        property: "viewportWidth"
        value: slot.width * slot.dpr
    }
    Binding {
        target: slot.dual ? slot.dual.controllerB : null
        property: "viewportHeight"
        value: slot.height * slot.dpr
    }

    // B is A's own file (the only file open): the main window's feed already drives the session's decoder, and one
    // decoder is used by one thread at a time (FR-API-005), so slot B decodes with the session's second decoder.
    Binding {
        target: view.feed
        property: "secondDecoder"
        value: slot.dual ? slot.dual.bSharesA : false
    }

    // The frame B shows follows SelectionB (locked) or its own stepper. The feed decodes it as soon as B's stream has a
    // decoder; Qt.callLater runs after the feed's own first-picture request for the file.
    function wantB() {
        if (slot.dual && slot.dual.active && slot.dual.frameB >= 0)
            view.feed.request(-1, slot.dual.frameB)
    }
    Connections {
        target: slot.dual
        ignoreUnknownSignals: true

        function onFrameBWanted(displayIndex) { slot.wantB() }
        function onBFileChanged() { Qt.callLater(slot.wantB) }
    }
    Connections {
        target: StreamSessions

        function onIndexReady(id) {
            if (slot.dual && id === slot.dual.bFileId)
                Qt.callLater(slot.wantB)
        }
    }
    Component.onCompleted: Qt.callLater(wantB)

    Label {
        objectName: "dualLabelB"
        anchors { left: parent.left; top: parent.top; margins: OvtStyle.spacing }
        text: "B"
        color: "#FB8C00"
        font.bold: true
    }

    EmptyState {
        anchors.fill: parent
        visible: slot.dual !== null && slot.dual.bFileId === ""
        text: qsTr("Open a second file (Open as reference or distorted) to show it as B.")
    }

    // §11.3.2 States "error": B's decode failed.
    Label {
        objectName: "dualErrorB"
        anchors { horizontalCenter: parent.horizontalCenter; bottom: parent.bottom; bottomMargin: OvtStyle.spacing }
        visible: view.feed.error !== ""
        text: view.feed.error
        color: "#E53935"
    }

    MouseArea {
        id: input

        objectName: "dualInputB"
        property bool panning: false

        anchors.fill: parent
        acceptedButtons: Qt.LeftButton | Qt.MiddleButton
        hoverEnabled: true
        cursorShape: panning ? Qt.ClosedHandCursor : Qt.CrossCursor
        Accessible.role: Accessible.Graphic
        Accessible.name: qsTr("Picture B")

        function toDevice(v) { return v * slot.dpr }

        onPressed: function (mouse) {
            const c = slot.dual ? slot.dual.controllerB : null
            if (c && c.hasPicture) {
                panning = true
                c.beginPan(toDevice(mouse.x), toDevice(mouse.y))
            }
        }
        onPositionChanged: function (mouse) {
            const c = slot.dual ? slot.dual.controllerB : null
            if (!c)
                return
            c.hoverAt(toDevice(mouse.x), toDevice(mouse.y))
            if (panning)
                c.movePan(toDevice(mouse.x), toDevice(mouse.y))
        }
        onReleased: {
            if (panning && slot.dual)
                slot.dual.controllerB.endPan()
            panning = false
        }
        onCanceled: {
            if (panning && slot.dual)
                slot.dual.controllerB.endPan()
            panning = false
        }
        onExited: if (slot.dual) slot.dual.controllerB.leave()
        onDoubleClicked: if (slot.dual) slot.dual.controllerB.fitToView()
        onWheel: function (wheel) {
            if (slot.dual)
                slot.dual.controllerB.wheel(toDevice(wheel.x), toDevice(wheel.y), wheel.angleDelta.y)
            wheel.accepted = true
        }
    }
}
