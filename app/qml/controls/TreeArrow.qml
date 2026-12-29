// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The expand arrow of a tree row (Syntax and Container panels) and the caret of the status bar's file menu: a small
// filled triangle, drawn rather than a font glyph. Android's fonts have no ▸ (U+25B8) or ▾ (U+25BE), so the text
// arrows showed a missing-glyph box on the Pixel Fold (#1863), like the ☰ of CompactLayout before it.
//
// Drawn from plain Rectangles: half of a square turned 45 degrees, cut along its diagonal by a clipping box. A
// QtQuick.Shapes triangle drew offscreen but nothing at all on the Pixel Fold (Mini run of 2026-12-28), and every
// other control here is made of Rectangles, which draw on every backend. Neither box is rotated, so the clip stays a
// scissor rectangle (no stencil), and no texture is needed per row, as a Canvas would (Reviewer D).

import QtQuick
import QtQuick.Shapes
import OvtStudio

Item {
    id: arrow

    // Points right when collapsed and down when expanded.
    property bool expanded: false
    property color color: OvtStyle.textMuted
    // The triangle's long side, in dp; it reaches half as far. The item keeps its own size (a 14 dp column in the trees).
    property real size: 10

    implicitWidth: 14
    implicitHeight: 14

    // TEMPORARY (#1875 lane demo, reverted in the next commit): the QtQuick.Shapes triangle that drew nothing on the
    // Pixel Fold. It draws in the offscreen (software) suite and must fail the OpenGL lane.
    Shape {
        objectName: "treeArrowCut"
        width: arrow.expanded ? arrow.size : arrow.size / 2
        height: arrow.expanded ? arrow.size / 2 : arrow.size
        anchors.centerIn: parent

        ShapePath {
            strokeWidth: -1
            fillColor: arrow.color
            startX: 0
            startY: 0
            PathLine { x: arrow.expanded ? arrow.size : arrow.size / 2; y: arrow.expanded ? 0 : arrow.size / 2 }
            PathLine { x: arrow.expanded ? arrow.size / 2 : 0; y: arrow.expanded ? arrow.size / 2 : arrow.size }
            PathLine { x: 0; y: 0 }
        }
    }
}
