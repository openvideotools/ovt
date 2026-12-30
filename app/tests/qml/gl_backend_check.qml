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
    // Only the backend is checked here: tst_status_bar_fit and tst_navigate grab pixels on this lane and prove that
    // drawing works. A plain grab here read white on xcb + llvmpipe (#1892), which no pixel test relies on.
    width: 900
    height: 200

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
}
