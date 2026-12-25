// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// A SpinBox whose step buttons are touch targets (§11.5.4, WI-A.453b). The style draws its up and down arrows stacked
// at the right, each half the box's height and about 12 dp wide: on the Pixel Fold they measured 24 × 12 dp while
// the box was 48 dp tall. With OvtStyle.touch, − sits at the left and + at the right, each the box's full height and
// OvtStyle.minHitTarget wide. On the desktop the style's arrows stay.
//
// The field between them has room for four digits.
//
// The indicators are replaced once, when the box is created: OvtStyle.touch is fixed for the run on Android and set
// before the panels are created in the tests, and a style's own indicator cannot be put back afterwards.

import QtQuick
import QtQuick.Controls
import OvtStudio

SpinBox {
    id: control

    implicitHeight: OvtStyle.hitHeight(this)

    component StepButton: Rectangle {
        required property string glyph
        required property bool pressed
        required property bool hovered

        implicitWidth: OvtStyle.minHitTarget
        implicitHeight: OvtStyle.minHitTarget
        height: control.height
        color: pressed ? OvtStyle.border : (hovered ? OvtStyle.panel : "transparent")
        border.color: OvtStyle.border
        opacity: control.enabled ? 1 : 0.4

        Label {
            anchors.centerIn: parent
            text: parent.glyph
            color: OvtStyle.text
            font.pixelSize: 18
        }
    }

    Component {
        id: downButton

        StepButton {
            objectName: control.objectName + "Down"
            glyph: "\u2212"
            pressed: control.down.pressed
            hovered: control.down.hovered
            x: control.mirrored ? control.width - width : 0
        }
    }
    Component {
        id: upButton

        StepButton {
            objectName: control.objectName + "Up"
            glyph: "+"
            pressed: control.up.pressed
            hovered: control.up.hovered
            x: control.mirrored ? 0 : control.width - width
        }
    }

    Component.onCompleted: {
        if (!OvtStyle.touch)
            return
        down.indicator = downButton.createObject(control)
        up.indicator = upButton.createObject(control)
        leftPadding = OvtStyle.minHitTarget + OvtStyle.spacing
        rightPadding = OvtStyle.minHitTarget + OvtStyle.spacing
        // Room for at least four digits between the buttons: the style sizes the field to the text it shows, which
        // left the Syntax unit field 24 dp wide (Pixel Fold, WI-A.453b).
        implicitWidth = Qt.binding(function () {
            return leftPadding + rightPadding + Math.max(contentItem ? contentItem.implicitWidth : 0,
                                                         fourDigits.advanceWidth + 2 * OvtStyle.spacing)
        })
    }

    TextMetrics {
        id: fourDigits

        font: control.font
        text: "0000"
    }
}
