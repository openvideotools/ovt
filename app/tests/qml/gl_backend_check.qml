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
    // The size of the pixel tests' windows (tst_status_bar_fit): xcb windows that small are a setup nobody else uses.
    width: 900
    height: 200

    Rectangle {
        anchors.fill: parent
        color: "white"
    }

    Rectangle {
        id: probe
        x: 40
        y: 30
        width: 64
        height: 64
        color: "red"
    }

    function test_the_scene_graph_draws_with_opengl() {
        compare(probe.GraphicsInfo.api, GraphicsInfo.OpenGL,
                "the OpenGL lane must draw with OpenGL (GraphicsInfo.api " + probe.GraphicsInfo.api + ")")
    }

    function test_a_grab_has_the_drawn_colour() {
        // grabImage(item) crops the window at the item's position in its parent (Qt 6.8.3), so grab the whole
        // TestCase and look at the probe's centre, as the pixel tests do. Under xcb the first frame can come after
        // windowShown, so look again for up to 5 s, and say what the grab held if it never turns red.
        const at = probe.mapToItem(testCase, probe.width / 2, probe.height / 2)
        let seen = ""
        for (let i = 0; i < 50; ++i) {
            const image = grabImage(testCase)
            const pixel = image.pixel(Math.round(at.x), Math.round(at.y))
            if (Qt.colorEqual(pixel, "red"))
                return
            seen = image.width + "x" + image.height + " grab, pixel " + pixel + " at the probe's centre, " +
                   image.pixel(2, 2) + " at (2, 2)"
            wait(100)
        }
        fail("the probe's red never reached a grab: " + seen)
    }
}
