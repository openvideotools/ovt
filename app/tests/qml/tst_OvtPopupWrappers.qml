// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// #1885: each popup wrapper hands OvtStyle's palette to its popup, with no binding at the use site. A ComboBox's list
// is a popup of its own, so OvtComboBox binds `popup.palette`. The window here keeps the style's light palette (as the
// Android QtQuickView does), so a wrapper that lost its binding shows OvtStyle's dark-theme text on it. The pixels of
// each kind are read by tst_popup_contrast; this file checks the wiring of the six wrappers and of OvtMenu.

import QtQuick
import QtQuick.Controls
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "OvtPopupWrappers"
    width: 400
    height: 300
    visible: true
    when: windowShown

    Item {
        id: holder

        anchors.fill: parent

        OvtPopup { id: popup }
        OvtDialog { id: dialog }
        OvtToolTip { id: tip }
        OvtDrawer { id: drawer }
        OvtContextMenu { id: contextMenu }
        OvtComboBox { id: combo }
    }

    function test_wrappers_take_the_theme_palette_data() {
        return [
            {tag: "Popup", object: popup},
            {tag: "Dialog", object: dialog},
            {tag: "ToolTip", object: tip},
            {tag: "Drawer", object: drawer},
            {tag: "Menu", object: contextMenu},
            {tag: "ComboBox list", object: combo.popup}
        ]
    }

    function test_wrappers_take_the_theme_palette(data) {
        compare(data.object.palette.windowText, OvtStyle.text)
        compare(data.object.palette.window, OvtStyle.window)
        compare(data.object.palette.highlight, OvtStyle.highlight)
    }
}
