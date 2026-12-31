// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Android player layout (chapter 11 §11.5.8, WI-A.460): below 1200 dp the Picture panel fills the window and
// everything else sits over it or in its letterbox bands. The panel item stays the workspace's (DockWorkspace
// `reservedPanel` keeps the groups off it); this item only re-parents it, so the panel layout gets back the same
// item, with its frame, zoom and selection, when the player is switched off (§11.2.5 `android.layout`).
//
// §11.5.5 items 2 and 3: nothing here is a child of Overlay.overlay. The controls, scrims and sheets are plain Items,
// SDR pixels of the Qt window that the hardware composer blends over the HDR sibling, so NATIVE stays on under them
// (overlay proof on the Pixel Fold, WI-A.464 records it). No Popup, Menu, ComboBox or ToolTip may live in here.

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

Item {
    id: player

    // The dock workspace whose Picture panel the player shows, and the shell's Actions.
    required property Item workspace
    property var actions: null
    // On while the player layout applies (AndroidShell `playerActive`).
    property bool active: false
    // The system bars and cutout (dp) the controls keep clear of; the picture itself runs under them.
    property real insetLeft: 0
    property real insetTop: 0
    property real insetRight: 0
    property real insetBottom: 0

    // §11.5.8 item 2: the controls. Shown by a tap, hidden by a tap or 3 s after the last touch while playing. With no
    // file, or with a sheet open, they stay.
    property bool controlsShown: false
    readonly property bool hasFile: Project.fileCount > 0
    readonly property bool controlsVisible: active && (controlsShown || !hasFile || openSheet.length > 0)
    property int hideDelay: 3000
    // Playback.playing (WI-1.470); a property so that tests can stand in for a playing file.
    property bool playing: Playback.playing
    // The sheet open now ("" for none) and the sheets there are, by name (Info, Layers, More: WI-A.461 to WI-A.463).
    property string openSheet: ""
    property var sheetComponents: ({})
    // The tab the Info sheet opens on ("" for its default, Frame); a long-press on a block opens it on "block" (WI-A.461).
    property string sheetTab: ""
    readonly property Item sheetItem: sheetLoader.item
    // The over-video cards and their switches and pins (WI-A.462); the Layers sheet edits them.
    readonly property alias cards: playerCards
    readonly property Item openButton: topBar.openButton

    // The Picture panel while the player holds it.
    readonly property Item picture: active && workspace ? workspace.panelItem("picture") : null
    readonly property var host: picture !== null && picture.host ? picture.host : null

    // §11.5.8 item 3: the controls sit in the letterbox bands when the fitted picture leaves room for them, otherwise
    // over the picture on scrims. The picture is centred, so the two bands are equal; zoomed in, there are none.
    readonly property real topBarHeight: 56
    property real bottomBarHeight: 104
    property real pictureAspect: host !== null && host.pictureWidth > 0 && host.pictureHeight > 0
                                 ? host.pictureWidth / host.pictureHeight : 16 / 9
    readonly property bool fitted: host === null || host.zoom === 0
    readonly property real band: fitted && pictureAspect > 0 ? Math.max(0, (height - Math.min(height, width / pictureAspect)) / 2) : 0
    readonly property bool letterbox: band >= bottomBarHeight + insetBottom && band >= topBarHeight + insetTop

    signal sheetOpened(string name)

    function showControls() {
        controlsShown = true
        poke()
    }
    function hideControls() {
        controlsShown = false
    }
    function toggleControls() {
        if (controlsShown)
            hideControls()
        else
            showControls()
    }
    // Any use of a control counts as a touch: the 3 s start again.
    function poke() {
        if (hideArmed)
            hideTimer.restart()
    }
    readonly property bool hideArmed: controlsShown && playing && openSheet.length === 0 && hasFile
    onHideArmedChanged: hideArmed ? hideTimer.restart() : hideTimer.stop()

    function openSheetNamed(name) {
        if (sheetComponents[name] === undefined)
            return
        sheetTab = ""
        openSheet = openSheet === name ? "" : name
        if (openSheet.length > 0)
            player.sheetOpened(name)
    }
    // §11.5.8 item 5: Back closes the topmost sheet; false when none was open.
    function closeSheet() {
        if (openSheet.length === 0)
            return false
        openSheet = ""
        sheetTab = ""
        return true
    }

    // §11.5.8 item 4 Info: a long-press (FR-AND-011) on the picture selects the block under the finger and opens the
    // Info sheet on its Block tab. The Picture panel calls it with the luma sample; false (no sheet, no analysis, or
    // no block there) leaves the long-press to pin the probe.
    // Accepted spec-question #1981 (§11.5.8 item 4): the Picture panel has no block hit test, so the player asks SelectionInfoModel.
    property var blockSelector: (x, y) => blockPicker.selectBlockAt(x, y)
    function blockLongPress(x, y) {
        if (!active || sheetComponents["info"] === undefined || !blockSelector(x, y))
            return false
        sheetTab = ""  // a change, so that an open sheet moves to its Block tab at once
        sheetTab = "block"
        if (openSheet !== "info") {
            openSheet = "info"
            player.sheetOpened("info")
        }
        return true
    }
    SelectionInfoModel {
        id: blockPicker

        store: AnalysisHost.store
        selection: Selection
    }

    // Takes the Picture panel from its dock group, or gives it back.
    property Item heldPicture: null
    function take() {
        workspace.reservedPanel = "picture"
        const item = workspace.panelItem("picture")
        item.parent = stage
        item.anchors.fill = stage
        item.visible = true
        item.bare = true
        item.welcomeTopMargin = Qt.binding(() => topBar.height)
        item.longPressHandler = player.blockLongPress
        // The tone-map badge sits below the top bar while it shows, else below the status bar or cutout (#2005).
        item.badgeTopMargin = Qt.binding(() => controlsVisible ? topBar.height : insetTop)
        item.badgeRightMargin = Qt.binding(() => insetRight)
        heldPicture = item
        console.log("OVT: player layout on")
    }
    function release() {
        if (heldPicture !== null) {
            heldPicture.bare = false
            heldPicture.welcomeTopMargin = 0
            heldPicture.longPressHandler = null
            heldPicture.badgeTopMargin = 0
            heldPicture.badgeRightMargin = 0
            heldPicture = null
        }
        openSheet = ""
        if (workspace && workspace.reservedPanel === "picture")
            workspace.reservedPanel = ""  // the groups place the panel again
        console.log("OVT: player layout off")
    }
    onActiveChanged: active ? take() : release()
    Component.onCompleted: if (active) take()
    Component.onDestruction: if (heldPicture !== null) release()

    visible: active

    Timer {
        id: hideTimer

        interval: player.hideDelay
        onTriggered: player.hideControls()
    }

    Rectangle {
        anchors.fill: parent
        color: "#000000"
    }

    // The picture (the Picture panel's item, re-parented here by take()).
    Item {
        id: stage

        objectName: "playerStage"
        anchors.fill: parent
    }

    // A touch tap on the picture toggles the controls; drags, pinches and long presses are the picture's (§11.4.4).
    // The handlers sit on a layer above the picture and take only passive grabs: the press goes on to the Picture's own
    // handlers below, which a handler on this item, their parent, would never see once they accept it. With a mouse a
    // click or a move shows the controls (§11.5.8 item 7): a click that hid them would bring them back as the mouse
    // moved. Qt turns a touch into a hover and, where nothing accepts it, a mouse press too, so the mouse side waits
    // briefly and gives way to a touch.
    property double lastTouch: 0
    readonly property int touchEcho: 800
    function afterTouch() {
        return Date.now() - lastTouch < touchEcho
    }
    Item {
        id: tapLayer

        objectName: "playerTapLayer"
        anchors.fill: parent

        TapHandler {
            objectName: "playerTap"
            enabled: player.active && player.hasFile
            acceptedDevices: PointerDevice.TouchScreen
            gesturePolicy: TapHandler.DragThreshold
            onPressedChanged: {
                player.lastTouch = Date.now()
                mouseShow.stop()
            }
            onTapped: {
                player.lastTouch = Date.now()
                if (player.openSheet.length === 0)  // with a sheet open a tap selects (the sheet shows it)
                    player.toggleControls()
            }
        }
        TapHandler {
            objectName: "playerClick"
            enabled: player.active && player.hasFile
            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
            gesturePolicy: TapHandler.DragThreshold
            onTapped: mouseShow.restart()
        }
        HoverHandler {
            property point last: Qt.point(-1, -1)
            enabled: player.active && player.hasFile
            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
            // A move, not a hover the scene sends again because an item appeared under a still mouse.
            onPointChanged: {
                const p = point.position
                if (hovered && (Math.abs(p.x - last.x) > 2 || Math.abs(p.y - last.y) > 2))
                    mouseShow.restart()
                last = p
            }
        }
        Timer {
            id: mouseShow

            interval: 120
            onTriggered: if (!player.afterTouch()) player.showControls()
        }
    }

    // ---- Over-video cards (PlayerCards.qml, WI-A.462): pinned ones stay while the controls are hidden ----------------
    PlayerCards {
        id: playerCards

        anchors.fill: parent
        player: player
    }

    // ---- Top bar: file and codec, Open, Layers, Info, More (PlayerTopBar.qml, §11.5.8 item 3) ------------------------
    PlayerTopBar {
        id: topBar

        objectName: "playerTopBar"
        anchors { left: parent.left; right: parent.right; top: parent.top }
        shell: player
        height: player.topBarHeight + player.insetTop
        opacity: player.controlsVisible ? 1 : 0
        visible: opacity > 0
        Behavior on opacity { NumberAnimation { duration: 150 } }
    }

    // ---- Bottom controls: the timeline strip and the transport (PlayerTransport.qml) ---------------------------------
    Item {
        id: bottomBar

        objectName: "playerBottomBar"
        anchors { left: parent.left; right: parent.right; bottom: parent.bottom }
        height: player.bottomBarHeight + player.insetBottom
        opacity: player.controlsVisible && player.hasFile ? 1 : 0
        visible: opacity > 0
        Behavior on opacity { NumberAnimation { duration: 150 } }
        readonly property bool overPicture: !player.letterbox

        Rectangle {
            objectName: "playerBottomScrim"
            anchors.fill: parent
            visible: bottomBar.overPicture
            gradient: Gradient {
                GradientStop { position: 0.0; color: "#00000000" }
                GradientStop { position: 1.0; color: "#b3000000" }
            }
        }
        MouseArea {
            anchors.fill: parent
            onPressed: player.poke()
        }
        PlayerTransport {
            id: transport

            objectName: "playerTransport"
            anchors { fill: parent; bottomMargin: player.insetBottom + 4; leftMargin: player.insetLeft
                      rightMargin: player.insetRight }
            actions: player.actions
            openLayers: player.sheetComponents["layers"] !== undefined ? () => player.openSheetNamed("layers") : null
            poke: player.poke
        }
    }

    // ---- Sheets (§11.5.8 item 4): plain Items, never popups ----------------------------------------------------------
    Loader {
        id: sheetLoader

        objectName: "playerSheet"
        active: player.openSheet.length > 0
        sourceComponent: active ? player.sheetComponents[player.openSheet] : null
        // At 600 dp and wider a side sheet between the bars, narrower a bottom sheet.
        readonly property bool side: player.width >= 600
        x: side ? player.width - width - player.insetRight - 8 : 0
        y: side ? topBar.height + 8 : player.height - height
        width: side ? (item && item.sheetWidth ? item.sheetWidth : 312) : player.width
        height: side ? Math.max(0, player.height - topBar.height - bottomBar.height - 16)
                     : Math.min(player.height - topBar.height, item && item.sheetHeight ? item.sheetHeight : 274)
        onLoaded: item.player = Qt.binding(() => player)
    }
}
