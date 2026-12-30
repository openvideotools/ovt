// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Stream Info panel (chapter 11 §11.3.8, WI-1.461) without a file: the empty state. The rows and the copy texts
// are tested in app/tests/models/test_stream_summary.cpp.

import QtQuick
import QtQuick.Window
import QtTest
import OvtStudio

TestCase {
    id: testCase

    name: "StreamInfo"
    when: windowShown

    Component {
        id: panelComponent

        StreamInfoPanel {
            property Window stage: Window {
                width: 400
                height: 480
                visible: true
            }
            parent: stage.contentItem
            width: 400
            height: 480
        }
    }

    function test_empty_state() {
        const panel = createTemporaryObject(panelComponent, testCase)
        verify(panel)
        compare(panel.model.state, "empty")
        compare(panel.model.groups.length, 0)
        compare(panel.model.emptyText, "No stream (open a file).")
    }

    function test_ready_state() {
        const panel = createTemporaryObject(panelComponent, testCase)
        verify(panel)
        panel.model.showGroups([
            {title: "Stream", rows: [{key: "Codec", value: "H.265", link: "", tip: ""},
                                     {key: "Peak bit rate (1 s)", value: "9.00 Mb/s", link: "timeline",
                                      tip: "sliding window"}]},
            {title: "Colour", rows: [{key: "Format", value: "HDR10", link: "hdr", tip: ""}]}])
        compare(panel.model.state, "ready")
        const codec = findChild(panel, "value_Stream_Codec")
        verify(codec)
        compare(codec.text, "H.265")
        const hdrLink = findChild(panel, "value_Colour_Format")
        verify(hdrLink)
        compare(hdrLink.text, "HDR10")
        verify(findChild(panel, "copyTextButton").visible)
        verify(findChild(panel, "copyJsonButton").visible)
        compare(panel.model.text(), "Stream\n  Codec: H.265\n  Peak bit rate (1 s): 9.00 Mb/s\nColour\n  Format: HDR10\n")
        verify(panel.model.json().indexOf("\"HDR10\"") >= 0)
        // A link row opens its panel.
        DockModel.closePanel("hdr")
        verify(DockModel.openPanels.indexOf("hdr") < 0)
        mouseClick(hdrLink)
        verify(DockModel.openPanels.indexOf("hdr") >= 0)
    }
}
