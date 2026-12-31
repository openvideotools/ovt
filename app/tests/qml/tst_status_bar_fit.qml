// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// #1865: on a window too narrow for every status bar item (the unfolded Pixel Fold, 841 dp, or a narrow desktop
// window) the informational labels shorten with an ellipsis and the Diagnostics button stays whole inside the bar.
// #1863: the tree arrow and the file menu caret are drawn (TreeArrow), not font glyphs Android lacks.

import QtQuick
import QtQuick.Controls
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "StatusBarFit"
    visible: true
    when: windowShown
    width: 900
    height: 200

    Actions {
        id: shellActions
    }

    StatusBar {
        id: bar

        width: testCase.width
        actions: shellActions
    }

    Component {
        id: arrowComponent

        // On a plain white patch below the bar: a grab is a crop of the window, so nothing else may be behind it.
        Rectangle {
            property alias arrow: arrowItem

            y: bar.height + 20
            width: arrowItem.implicitWidth
            height: arrowItem.implicitHeight
            color: "white"

            TreeArrow {
                id: arrowItem

                color: "black"
            }
        }
    }

    function cleanup() {
        shellActions.statusNote = ""
        bar.cursorText = ""
        bar.zoomText = ""
        bar.width = testCase.width
    }

    function insideBar(item) {
        const p = item.mapToItem(bar, 0, 0)
        return p.x >= 0 && p.x + item.width <= bar.width + 0.5
    }

    function test_narrowBarKeepsTheDiagnosticsButtonWhole() {
        // Long enough to overflow a 900 px bar in any font (Qt 6.4's default font is narrower than 6.8's).
        shellActions.statusNote = "A note long enough to fill the status bar of a narrow window on its own, and then some "
                + "more, and then a little more again so that even a wide window has to shorten it"
        const note = findChild(bar, "statusNote")
        const diagnostics = findChild(bar, "statusDiagnostics")
        for (const w of [900, 600, 411]) {  // 411: a phone in portrait
            bar.width = w
            waitForRendering(bar)
            verify(insideBar(diagnostics), "Diagnostics inside a " + w + " px bar")
            verify(diagnostics.width >= diagnostics.implicitWidth - 0.01, "Diagnostics not shortened at " + w)
            verify(insideBar(note), "the note inside a " + w + " px bar")
            verify(note.truncated, "the note is shortened at " + w)
            verify(note.width >= Math.min(note.implicitWidth, 48))
        }
    }

    // #2008: on the 1280 dp panel layout (the Android emulator) a probe's read-out kept only "· 2572…" of its nit
    // value. The read-out now keeps its whole text and the note shortens instead; on a narrower bar it shortens too,
    // and never pushes Diagnostics off the bar.
    function test_cursorReadoutKeepsItsNitValueAt1280() {
        shellActions.statusNote = "A note long enough to fill the status bar of a narrow window on its own, and then some "
                + "more, and then a little more again so that even a wide window has to shorten it, and a 1280 px one too"
        bar.cursorText = "Probe x 952 y 518 · Y 0x275 U 0x125 V 0x2AD · 2572 nit"
        bar.zoomText = "Zoom 100%"
        const cursor = findChild(bar, "statusCursor")
        const note = findChild(bar, "statusNote")
        const diagnostics = findChild(bar, "statusDiagnostics")
        bar.width = 1280
        waitForRendering(bar)
        verify(cursor.visible)
        verify(!cursor.truncated, "the read-out is whole in a 1280 px bar")
        verify(cursor.width >= Math.ceil(cursor.implicitWidth) - 0.01)
        verify(note.truncated, "the note shortens instead")
        verify(insideBar(cursor) && insideBar(diagnostics))
        for (const w of [841, 600]) {  // 841: the unfolded Pixel Fold
            bar.width = w
            waitForRendering(bar)
            verify(insideBar(diagnostics), "Diagnostics inside a " + w + " px bar")
            verify(diagnostics.width >= diagnostics.implicitWidth - 0.01, "Diagnostics not shortened at " + w)
            verify(insideBar(cursor), "the read-out inside a " + w + " px bar")
        }
    }

    function test_wideBarShortensNothing() {
        shellActions.statusNote = "Short note"
        bar.width = 1600
        waitForRendering(bar)
        const note = findChild(bar, "statusNote")
        verify(!note.truncated)
        verify(note.width >= note.implicitWidth)
    }

    // Counts the drawn pixels of `item`'s grab in each half of it: those that differ from the grab's top-left corner,
    // which the arrow never covers (the arrow sits on a plain patch).
    function drawnPixels(item) {
        // grabImage(item) crops the window at the item's position in its PARENT (seen with Qt 6.8.3), so crop the whole window here.
        const image = grabImage(testCase)
        const origin = item.mapToItem(testCase, 0, 0)
        const x0 = Math.round(origin.x)
        const y0 = Math.round(origin.y)
        const w = Math.round(item.width)
        const h = Math.round(item.height)
        const bg = image.pixel(x0, y0)
        const drawn = function (c) { return Math.abs(c.r - bg.r) + Math.abs(c.g - bg.g) + Math.abs(c.b - bg.b) > 0.3 }
        const counts = { all: 0, left: 0, right: 0, top: 0, bottom: 0 }
        for (let y = 0; y < h; ++y) {
            for (let x = 0; x < w; ++x) {
                if (!drawn(image.pixel(x0 + x, y0 + y)))
                    continue
                ++counts.all
                if (x < w / 2) ++counts.left
                else ++counts.right
                if (y < h / 2) ++counts.top
                else ++counts.bottom
            }
        }
        return counts
    }

    // #1863: the arrow must really draw. A QtQuick.Shapes version passed a check of its properties here and drew
    // nothing on the Pixel Fold, so this looks at the pixels: a filled triangle of about size * size / 4 dp², pointing
    // right (its long side, and most of its pixels, on the left) or down (most on top).
    function test_treeArrowIsDrawnAndTurnsWhenExpanded() {
        const patch = createTemporaryObject(arrowComponent, testCase)
        verify(patch !== null)
        const arrow = patch.arrow
        verify(arrow.implicitWidth > 0 && arrow.implicitHeight > 0)
        waitForRendering(arrow)
        const area = arrow.size * arrow.size / 4
        let px = drawnPixels(arrow)
        verify(px.all >= area * 0.6 && px.all <= area * 1.6, "collapsed arrow draws " + px.all + " px")
        verify(px.left > 2 * px.right, "points right: " + JSON.stringify(px))
        verify(Math.abs(px.top - px.bottom) <= px.all / 5, "balanced top and bottom: " + JSON.stringify(px))
        arrow.expanded = true
        waitForRendering(arrow)
        px = drawnPixels(arrow)
        verify(px.all >= area * 0.6 && px.all <= area * 1.6, "expanded arrow draws " + px.all + " px")
        verify(px.top > 2 * px.bottom, "points down: " + JSON.stringify(px))
        verify(Math.abs(px.left - px.right) <= px.all / 5, "balanced left and right: " + JSON.stringify(px))
    }

    function test_fileCaretOnlyWithAMenu() {
        compare(Project.fileCount, 0)
        verify(!findChild(bar, "statusFileCaret").visible)
        compare(findChild(bar, "statusFileLabel").text, "No file open")
    }
}
