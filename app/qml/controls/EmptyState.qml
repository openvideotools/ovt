// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The empty state of a panel (chapter 11 §11.8, WI-1.464): one centred sentence in the muted text colour. Every panel
// shows this control while it has nothing to display; the sentences are the specification's, via EmptyState.text(id).

import QtQuick
import QtQuick.Controls
import OvtStudio

Item {
    id: emptyState

    property string text: ""

    // The §11.8 sentence of a dock panel; "" for a panel that is never empty (Display Capabilities) or has none.
    function textFor(panelId) {
        switch (panelId) {
        case "timeline": return qsTr("Open a file to see its frames.")
        case "picture": return qsTr("Decoding first frame…")
        case "syntax": return qsTr("Select a unit in the Unit list or a frame.")
        case "hex": return qsTr("Select bytes, a unit, a box or a syntax field.")
        case "container": return qsTr("This file has no container (elementary stream).")
        case "selection_info": return qsTr("Click a block in the Picture (analysis required: press A).")
        case "block_samples": return qsTr("Select a block.")
        case "buffer": return qsTr("No HRD parameters in this stream")
        case "ref_graph": return qsTr("Index in progress…")
        case "statistics": return qsTr("No analysed frames in scope — press A.")
        case "metrics": return qsTr("Open a reference (Ctrl+Shift+O) or run a no-reference metric.")
        case "hdr": return qsTr("SDR content — measurements use 203 cd/m² reference white.")
        case "diagnostics": return qsTr("No diagnostics.")
        case "bookmarks": return qsTr("Press B to bookmark the current frame.")
        default: return ""
        }
    }

    // The text of a dock slot whose panel is not built yet. The Container slot has no panel until WI-1.460, so the §11.8
    // elementary-stream sentence would be false for an MP4 there; it says the view is unavailable instead. The other
    // unbuilt slots keep their §11.8 sentence.
    function placeholderTextFor(panelId, panelTitle) {
        const sentence = panelId === "container" ? "" : textFor(panelId)
        return sentence !== "" ? sentence : qsTr("%1 (not available yet)").arg(panelTitle)
    }

    Accessible.role: Accessible.StaticText
    Accessible.name: text

    Label {
        anchors.centerIn: parent
        width: Math.min(parent.width - 2 * OvtStyle.spacing, 480)
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.Wrap
        text: emptyState.text
        color: OvtStyle.textMuted
    }
}
