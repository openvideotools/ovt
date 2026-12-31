// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Theme tokens of OVT Studio (chapter 11 §11.4.5, WI-1.450): the light and dark palettes, spacing and font
// sizes, chosen by Settings.theme ("system" follows the operating system's palette). Every text/background
// pair below is at least 4.5:1 (NFR-023, FR-GUI-024); app/tests/a11y/test_contrast.cpp (WI-0.568) checks them.
// Panels use these tokens and never literal colours. CMake flattens this file to the module root.

pragma Singleton

import QtQuick
import QtQuick.Controls
import OvtStudio

QtObject {
    id: style

    readonly property SystemPalette systemPalette: SystemPalette {
        colorGroup: SystemPalette.Active
    }

    // Android's night mode, as MainActivity reports it through AndroidShell (#1872); undefined elsewhere. Qt 6.8.3 tells
    // an embedded QtQuickView nothing about night mode, so the system palette stays light there.
    property var systemNight: undefined
    // "system" follows the operating system: Android's night mode where it is known, otherwise a dark window colour.
    readonly property bool dark: Settings.theme === "dark"
                                 || (Settings.theme !== "light"
                                     && (typeof systemNight === "boolean" ? systemNight
                                                                          : systemPalette.window.hslLightness < 0.5))

    // Surfaces
    readonly property color window: dark ? "#1b1f27" : "#f3f4f6"
    readonly property color panel: dark ? "#232834" : "#ffffff"
    readonly property color border: dark ? "#3a4150" : "#c7ccd4"
    // Text on window and panel
    readonly property color text: dark ? "#e8eaed" : "#1b1f24"
    readonly property color textMuted: dark ? "#aab2bf" : "#555d69"
    readonly property color textDisabled: dark ? "#9aa3b0" : "#5f6670"
    // Selection and focus. `highlight` carries white text (5.7:1), so it is #1565C0 in both themes; the translucent
    // row tints of §11.4.5 (#1E88E5 30 % in dark) are drawn by the panels over the panel colour.
    readonly property color accent: dark ? "#6aa9f5" : "#1565c0"
    readonly property color error: dark ? "#ff8a80" : "#b3261e"
    readonly property color highlight: "#1565c0"
    readonly property color highlightedText: "#ffffff"

    // The palette of every Popup (Menu, ComboBox list, Dialog, ToolTip), bound once in the Ovt* wrappers
    // (OvtPopup, OvtDialog, OvtComboBox, OvtToolTip, OvtDrawer, OvtContextMenu here, and OvtMenu) (#1872, #1885). A
    // popup takes its palette from its window, not from the item it belongs to, and Qt 6.8 does not pass a later
    // change of the window's palette on to a popup it has made. On Android the window is a plain QQuickWindow with the
    // platform's light palette, so in the dark theme a Menu stayed white under OvtStyle's pale text; on the desktop a
    // theme switch left the menus in the old theme. The roles are Main.qml's window palette, so the desktop looks as
    // before, plus brightText. placeholderText is bound at completion where the palette offers it: a Control's palette
    // has no such role on Qt 6.4, the oldest Qt the desktop tests build with. tools/tests/test_popup_palette_guard.py
    // checks every popup.
    readonly property Control paletteSource: Control {
        palette {
            window: style.window
            windowText: style.text
            base: style.panel
            alternateBase: style.window
            text: style.text
            button: style.panel
            buttonText: style.text
            brightText: style.text
            highlight: style.highlight
            highlightedText: style.highlightedText
            mid: style.border
            dark: style.border
            light: style.panel
            toolTipBase: style.panel
            toolTipText: style.text
        }
        Component.onCompleted: {
            if ("placeholderText" in palette)
                palette.placeholderText = Qt.binding(() => style.textMuted)
        }
    }
    readonly property var popupPalette: paletteSource.palette

    // Metrics (dip)
    readonly property int spacing: 6
    readonly property int radius: 3
    readonly property int fontSize: 13
    // §11.5.4: 48 dip hit areas on touch, 24 dip with a mouse. `touch` follows the platform; tests set it to run the
    // touch layout on a desktop.
    property bool touch: Qt.platform.os === "android"
    // The parts of the window under the system bars and display cutout (dp). AndroidShell binds them to its insets;
    // popups that position themselves against the window (OvtMenu) keep out of them. 0 on the desktop.
    property real safeLeft: 0
    property real safeTop: 0
    property real safeRight: 0
    property real safeBottom: 0
    readonly property int minHitTarget: touch ? 48 : 24

    // The implicit size of a control raised to the hit target (WI-A.453b): `implicitHeight: OvtStyle.hitHeight(this)`.
    // Never smaller than the control's natural size (background, or content plus padding), so the mouse layout keeps
    // its look and only a touch layout grows.
    function hitHeight(c) {
        const content = (c.implicitContentHeight !== undefined ? c.implicitContentHeight : c.contentHeight) || 0
        return Math.max(minHitTarget, (c.implicitBackgroundHeight || 0) + (c.topInset || 0) + (c.bottomInset || 0),
                        content + (c.topPadding || 0) + (c.bottomPadding || 0))
    }
    function hitWidth(c) {
        const content = (c.implicitContentWidth !== undefined ? c.implicitContentWidth : c.contentWidth) || 0
        return Math.max(minHitTarget, (c.implicitBackgroundWidth || 0) + (c.leftInset || 0) + (c.rightInset || 0),
                        content + (c.leftPadding || 0) + (c.rightPadding || 0))
    }
}
