// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The player's over-video cards (chapter 11 §11.5.8 item 4 Layers, WI-A.462): Frame card, Bitrate graph, Issues badge
// and Pixel probe. Which cards are on and which are pinned live in settings (§11.2.5 `android.player_cards` and
// `android.player_pins`); a pinned card stays while the controls are hidden, an unpinned one shows with them. The cards
// are plain Items that take no touch, so the picture's gestures reach the picture through them (§11.5.5 items 2 and 3:
// no Popup, Menu or ToolTip). The same object is the Layers sheet's model: `isOn`, `isPinned`, `setOn`, `setPinned`.

import QtQuick
import QtQuick.Layouts
import OvtStudio

Item {
    id: cards

    // The PlayerShell, set by it.
    property Item player: null
    // The card ids, in the order the Layers sheet lists them.
    readonly property var names: ["frame", "bitrate", "issues", "probe"]
    readonly property var titles: ({"frame": qsTr("Frame card"), "bitrate": qsTr("Bitrate graph"),
                                    "issues": qsTr("Issues badge"), "probe": qsTr("Pixel probe")})
    // The open file's StreamIndexModel and the selected frame; properties so that a test can stand in for both.
    property var streamIndex: StreamSessions.activeIndex
    property int decodeIndex: Selection.frameDecodeIndex
    // The pixel probe's read-out (the Picture panel's, §11.3.2); a property for tests.
    property string probeText: player !== null && player.picture !== null && player.picture.readout !== undefined
                               ? player.picture.readout : ""
    property int errorCount: DiagnosticsModel.errorCount
    property int warningCount: DiagnosticsModel.warningCount

    // The settings lists as read: the schema has no uniqueItems (§11.2.5), so a repeated name counts once, and a
    // name that is not a card is dropped.
    function clean(list) {
        const out = []
        if (!Array.isArray(list))
            return out
        for (const n of list) {
            if (names.indexOf(n) >= 0 && out.indexOf(n) < 0)
                out.push(n)
        }
        return out
    }
    function read(key, fallback) {
        void Settings.revision
        const v = Settings.value("android", key, fallback)
        return clean(v && v.length !== undefined && typeof v !== "string" ? Array.from(v) : fallback)
    }
    readonly property var enabled: read("player_cards", ["frame", "issues"])
    readonly property var pinned: read("player_pins", [])

    function isOn(name) { return enabled.indexOf(name) >= 0 }
    function isPinned(name) { return pinned.indexOf(name) >= 0 }
    // A pinned card is a card that is on: pinning one turns it on, turning it off unpins it.
    function setOn(name, on) {
        const list = enabled.filter(n => n !== name)
        if (on)
            list.push(name)
        Settings.setValue("android", "player_cards", names.filter(n => list.indexOf(n) >= 0))
        if (!on && isPinned(name))
            Settings.setValue("android", "player_pins", pinned.filter(n => n !== name))
    }
    function setPinned(name, on) {
        const list = pinned.filter(n => n !== name)
        if (on)
            list.push(name)
        Settings.setValue("android", "player_pins", names.filter(n => list.indexOf(n) >= 0))
        if (on && !isOn(name))
            setOn(name, true)
    }
    // Whether a card shows now: on, and either pinned or the controls are shown.
    function shows(name) {
        return player !== null && player.active && player.hasFile && isOn(name)
               && (isPinned(name) || player.controlsVisible)
    }

    objectName: "playerCards"
    visible: player !== null && player.active

    readonly property color fill: "#e6181d24"
    readonly property color textColor: "#ffffff"

    component Card: Rectangle {
        property string cardName: ""
        objectName: "playerCard_" + cardName
        Layout.preferredWidth: 232
        implicitHeight: content.implicitHeight + 16
        radius: 12
        color: cards.fill
        visible: cards.shows(cardName)
        default property alias content: content.data
        Accessible.role: Accessible.StaticText
        Accessible.name: cards.titles[cardName]

        ColumnLayout {
            id: content

            anchors { left: parent.left; right: parent.right; top: parent.top; margins: 8 }
            spacing: 4
        }
    }

    ColumnLayout {
        anchors { left: parent.left; top: parent.top; leftMargin: 8 + (player ? player.insetLeft : 0)
                  topMargin: 8 + (player ? player.topBarHeight + player.insetTop : 0) }
        spacing: 8

        Card {
            cardName: "frame"

            Text {
                Layout.fillWidth: true
                text: cards.streamIndex && cards.decodeIndex >= 0 ? cards.streamIndex.frameSummary(cards.decodeIndex) : "–"
                color: cards.textColor
                wrapMode: Text.WordWrap
                font.family: "monospace"
                font.pixelSize: OvtStyle.fontSize - 1
            }
        }
        Card {
            cardName: "bitrate"

            Text {
                text: qsTr("Bitrate")
                color: "#aab2bf"
                font.pixelSize: OvtStyle.fontSize - 2
            }
            // The chart's `hovered` signal is not connected: the Timeline panel's hover ToolTip (a popup) is not carried over.
            TimelineChart {
                objectName: "playerCardBitrate"
                Layout.fillWidth: true
                Layout.preferredHeight: 48
                model: cards.streamIndex
                selectedFrame: cards.decodeIndex
                meanLine: false
                meanColor: "#ffffff"
            }
        }
        Card {
            cardName: "issues"

            Text {
                objectName: "playerCardIssuesText"
                Layout.fillWidth: true
                text: cards.errorCount + cards.warningCount === 0 ? qsTr("No issues")
                      : qsTr("%1 errors · %2 warnings").arg(cards.errorCount).arg(cards.warningCount)
                color: cards.errorCount > 0 ? "#ff8a80" : cards.warningCount > 0 ? "#ffd180" : cards.textColor
                font.pixelSize: OvtStyle.fontSize
            }
        }
        Card {
            cardName: "probe"

            Text {
                objectName: "playerCardProbeText"
                Layout.fillWidth: true
                text: cards.probeText.length > 0 ? cards.probeText : qsTr("Long-press the picture to probe a pixel")
                color: cards.textColor
                wrapMode: Text.WordWrap
                font.family: "monospace"
                font.pixelSize: OvtStyle.fontSize - 1
            }
        }
    }
}
