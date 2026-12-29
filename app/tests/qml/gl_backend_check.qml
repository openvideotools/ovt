// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// #1875: the OpenGL lane (app/tests/CMakeLists.txt, label gl) runs the pixel tests on a real RHI. This file makes the
// lane fail if Qt drew with anything but OpenGL there, for example after falling back to the software scene graph.
// It is not named tst_*, so the offscreen suite never runs it.

import QtQuick
import QtTest

TestCase {
    id: testCase
    name: "GlBackend"
    when: windowShown
    width: 64
    height: 64

    Rectangle {
        id: probe
        anchors.fill: parent
        color: "red"
    }

    function test_the_scene_graph_draws_with_opengl() {
        compare(probe.GraphicsInfo.api, GraphicsInfo.OpenGL,
                "the OpenGL lane must draw with OpenGL (GraphicsInfo.api " + probe.GraphicsInfo.api + ")")
    }

    function test_a_grab_has_the_drawn_colour() {
        // grabImage(item) crops the window at the item's position in its parent (Qt 6.8.3), so grab the TestCase,
        // which the probe fills, as the pixel tests do. Under xcb the first frame can come after windowShown (the
        // first lane runs read white 24 ms in), so wait for it, up to 5 s.
        let pixel = ""
        tryVerify(function () {
            pixel = grabImage(testCase).pixel(8, 8)
            return Qt.colorEqual(pixel, "red")
        }, 5000, "pixel " + pixel)
    }
}
