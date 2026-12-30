// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// #1872 (NFR-023): every kind of popup draws its text at 4.5:1 or more against its own background, in both themes,
// read from drawn pixels. A popup takes its palette from the window, not from the item it belongs to, and Qt 6.8 does
// not pass a later change of the window's palette on; this window keeps Fusion's light palette, as the Android
// QtQuickView does, so a popup that misses OvtStyle.popupPalette shows OvtStyle's dark-theme text on white.
// The pixels come from a crop of the window grab: grabImage(item) crops at the item's position in its parent on
// Qt 6.8.3. Runs on the software scene graph here, and by hand under OpenGL (xvfb-run, QSG_RHI_BACKEND=opengl).

import QtQuick
import QtQuick.Controls
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "PopupContrast"
    width: 900
    height: 700
    visible: true
    when: windowShown

    Actions {
        id: shellActions
    }

    Component {
        id: menuComponent

        OvtMenu {}
    }

    Item {
        id: holder

        anchors.fill: parent

        Menu {
            id: plainMenu

            palette: OvtStyle.popupPalette

            MenuItem { text: "Mean line"; checkable: true }
            MenuItem { text: "Display order" }
        }
        ComboBox {
            id: combo

            popup.palette: OvtStyle.popupPalette
            x: 300
            model: ["Bits", "QP", "Temporal id"]
        }
        Dialog {
            id: dialog

            palette: OvtStyle.popupPalette
            x: 400
            y: 300
            title: "Go to frame"
            standardButtons: Dialog.Ok

            Label { text: "Frame number, display order" }
        }
        ToolTip {
            id: tip

            palette: OvtStyle.popupPalette
            x: 20
            y: 600
            text: "No range selected: drag over the bars"
        }
        Popup {
            id: plainPopup

            palette: OvtStyle.popupPalette
            x: 600
            y: 50

            Label { text: "Spec reference §11.3.1" }
        }
    }

    TimelinePanel {
        id: timeline

        x: 450
        y: 450
        width: 300
        height: 120
    }

    function luminance(c) {
        const lin = v => v <= 0.04045 ? v / 12.92 : Math.pow((v + 0.055) / 1.055, 2.4)
        return 0.2126 * lin(c.r) + 0.7152 * lin(c.g) + 0.0722 * lin(c.b)
    }

    function ratio(a, b) {
        const la = luminance(a)
        const lb = luminance(b)
        return (Math.max(la, lb) + 0.05) / (Math.min(la, lb) + 0.05)
    }

    // The background (the most common colour) and the best text contrast against it inside `item`'s area.
    function measure(item) {
        const image = grabImage(testCase)
        const at = item.mapToItem(testCase, 0, 0)
        const counts = {}
        const pixels = []
        for (let y = Math.ceil(at.y) + 2; y < Math.floor(at.y + item.height) - 2; ++y) {
            for (let x = Math.ceil(at.x) + 2; x < Math.floor(at.x + item.width) - 2; ++x) {
                const c = image.pixel(x, y)
                pixels.push(c)
                const key = c.toString()
                counts[key] = (counts[key] || 0) + 1
            }
        }
        let background = null
        let most = 0
        for (const c of pixels) {
            if (counts[c.toString()] > most) {
                most = counts[c.toString()]
                background = c
            }
        }
        let best = 1
        for (const c of pixels)
            best = Math.max(best, ratio(background, c))
        return {background: background, contrast: best}
    }

    // The shown Text items (Label included) under `item` with some text, to measure the text itself.
    function texts(item, out) {
        if (!item || !item.visible)
            return out
        if ("lineCount" in item && "renderType" in item && item.text !== "" && item.width > 4 && item.height > 4)
            out.push(item)
        const kids = item.children ?? []
        for (let i = 0; i < kids.length; ++i)
            texts(kids[i], out)
        // children is a list, not an Array, on Qt 6.4
        if (item.contentItem && item.contentItem !== item && Array.prototype.indexOf.call(kids, item.contentItem) < 0)
            texts(item.contentItem, out)
        return out
    }

    // `role` is the palette role the style fills the popup with: base for a Menu, toolTipBase for a ToolTip (both
    // OvtStyle.panel), window for a Popup, a Dialog and a ComboBox list (OvtStyle.window), as on the desktop window.
    function checkPopup(name, popup, open, theme, role) {
        open()
        tryVerify(() => popup.opened, 2000, name + " opens")
        waitForRendering(popup.contentItem)
        const area = popup.background ?? popup.contentItem
        const m = measure(area)
        const at = name + " in the " + theme + " theme: background " + m.background + ", text " + m.contrast.toFixed(2) + ":1"
        const expected = role === "window" ? OvtStyle.window : OvtStyle.panel
        verify(ratio(m.background, expected) < 1.02, at + " (the theme's " + role + " is " + expected + ")")
        verify(m.contrast >= 4.5, at)
        // Each line of text on its own: a pale label on a white menu showed as 1.2:1 while a black one beside it
        // passed (Pixel Fold, dark theme).
        const labels = texts(popup.contentItem, [])
        verify(labels.length > 0, name + " shows some text")
        for (const label of labels.slice(0, 6)) {
            const t = measure(label)
            verify(t.contrast >= 4.5, name + " text \"" + label.text + "\" in the " + theme + " theme: "
                   + t.contrast.toFixed(2) + ":1 on " + t.background)
        }
        popup.close()
        tryVerify(() => !popup.visible, 2000, name + " closes")
    }

    function test_popupsReadInBothThemes_data() {
        return [{"tag": "light", "theme": "light"}, {"tag": "dark", "theme": "dark"}]
    }

    function test_popupsReadInBothThemes(data) {
        const themeWas = Settings.theme
        let viewMenu = null
        try {
            Settings.theme = data.theme
            compare(OvtStyle.dark, data.theme === "dark")
            // The menu bar's own menu, made the way OvtMenuBar and CompactLayout make it (View holds plain,
            // checkable and submenu items).
            const view = shellActions.menus.find(entry => entry.text.replace("&", "") === "View")
            verify(view !== undefined, "a View menu")
            viewMenu = menuComponent.createObject(holder, {"title": view.text, "entries": view.items,
                                                           "actions": shellActions, "menuComponent": menuComponent})
            viewMenu.populate()
            checkPopup("Menu > View", viewMenu, () => viewMenu.popup(holder, 20, 20), data.theme, "panel")
            checkPopup("a plain Menu", plainMenu, () => plainMenu.popup(holder, 20, 20), data.theme, "panel")
            const more = findChild(timeline, "timelineMoreMenu")
            checkPopup("the Timeline's More menu", more, () => more.open(), data.theme, "panel")
            checkPopup("a ComboBox list", combo.popup, () => combo.popup.open(), data.theme, "window")
            checkPopup("a Dialog", dialog, () => dialog.open(), data.theme, "window")
            checkPopup("a ToolTip", tip, () => tip.open(), data.theme, "panel")
            checkPopup("a Popup", plainPopup, () => plainPopup.open(), data.theme, "window")
        } finally {
            if (viewMenu)
                viewMenu.destroy()
            Settings.theme = themeWas
        }
    }

    // A theme switch reaches a popup made before it: the same Menu, opened in light, then reopened in dark. The window
    // palette alone does not do that on Qt 6.8 (#1872).
    function test_aThemeSwitchReachesAnOpenedMenu() {
        const themeWas = Settings.theme
        try {
            Settings.theme = "light"
            checkPopup("a plain Menu", plainMenu, () => plainMenu.popup(holder, 20, 20), "light", "panel")
            const lightPanel = Qt.color(String(OvtStyle.panel))  // a copy, not a reference to the property
            Settings.theme = "dark"
            verify(ratio(OvtStyle.panel, lightPanel) > 4, "the dark panel differs from the light one")
            checkPopup("the same Menu reopened", plainMenu, () => plainMenu.popup(holder, 20, 20), "dark", "panel")
        } finally {
            Settings.theme = themeWas
        }
    }

    // The roles the desktop window had before (Main.qml), so the desktop's popups look as they did; placeholderText
    // where the Qt version offers it on a Control's palette.
    function test_popupPaletteMatchesTheWindowPalette() {
        const p = OvtStyle.popupPalette
        compare(p.window, OvtStyle.window)
        compare(p.base, OvtStyle.panel)
        compare(p.text, OvtStyle.text)
        compare(p.toolTipBase, OvtStyle.panel)
        if ("placeholderText" in p)
            compare(p.placeholderText, OvtStyle.textMuted)
    }
}
