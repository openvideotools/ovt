// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The toolbar of the main window (chapter 11 §11.2.4; WI-1.450). Factored out of Main.qml by WI-A.450 so that the
// desktop ApplicationWindow and the Android Item root (AndroidShell.qml) show the same toolbar.
//
// Touch (WI-A.453c; §11.5.4): every control is at least OvtStyle.minHitTarget (48 dp with OvtStyle.touch). In the
// compact layouts of §11.5.2 (`layoutClass` "two" or "vertical", below 1200 dp) a row of 48 dp targets does not fit,
// so the row keeps Play/Pause, Step ◁/▷, Fit, the plane and overlay-mode combo boxes, HDR output and Jobs; the rest
// (Open, Open Reference, the frame box, Dec/Disp, Zoom −/+ and the compare mode) move into the "⋯" overflow menu,
// where they trigger the same actions.

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

ToolBar {
    id: toolBar

    // The zoom, plane, overlay and compare controls trigger the same `actions` as the menus and keys and show its state
    // (WI-1.469b); without them those controls stay off.
    readonly property bool hasFile: Project.fileCount > 0
    // The compare modes need a B picture (#1468): the Picture panel reports it through actions.compareAvailable.
    readonly property bool compareAvailable: hasFile && actions !== null && actions.compareAvailable
    readonly property string compareReason: !hasFile ? qsTr("open a file first")
                                          : actions !== null && actions.dualViewActive ? qsTr("not in Dual view")
                                          : qsTr("open a reference first")

    function fire(id) {
        if (actions)
            actions.trigger(id)
    }

    // The Jobs indicator was clicked: the shell opens or closes the Jobs popover.
    signal jobsClicked()
    // The shell's Actions (Main.qml, AndroidShell.qml).
    property var actions: null

    // The shell's layout class (§11.5.2): "three" keeps the full row.
    property string layoutClass: "three"
    readonly property bool compact: layoutClass === "two" || layoutClass === "vertical"

    readonly property var compareNames: ["Single", "Side by side", "Split vertical", "Split horizontal", "Overlay",
                                         "Difference", "Flicker"]
    readonly property var compareIds: ["compare.single", "compare.sideBySide", "compare.splitVertical",
                                       "compare.splitHorizontal", "compare.overlay", "compare.difference",
                                       "compare.flicker"]

    objectName: "toolBar"
    Accessible.name: "Toolbar"

    // A tool button raised to the hit target (§11.5.4); the mouse layout keeps its natural size.
    component HitButton: ToolButton {
        implicitWidth: OvtStyle.hitWidth(this)
        implicitHeight: OvtStyle.hitHeight(this)
    }

    RowLayout {
        objectName: "toolRow"
        anchors.fill: parent
        anchors.leftMargin: OvtStyle.spacing
        anchors.rightMargin: OvtStyle.spacing
        spacing: 2

        // Left to right as in §11.2.4; each control is disabled until its work item lands.
        // Open and Open Reference trigger File ▸ Open… and Open Reference… (WI-1.454c), here and in the overflow menu.
        // On Android Open runs the system document picker (Actions.openHandler, WI-A.452b); Open Reference stays
        // disabled there.
        HitButton {
            objectName: "toolbarOpen"
            text: "Open"
            enabled: toolBar.actions !== null && toolBar.actions.isEnabled("file.open")
            visible: !toolBar.compact
            onClicked: toolBar.actions.trigger("file.open")
        }
        HitButton {
            objectName: "toolbarOpenReference"
            text: "Open Reference"
            enabled: toolBar.actions !== null && toolBar.actions.isEnabled("file.openReference")
            visible: !toolBar.compact
            onClicked: toolBar.actions.trigger("file.openReference")
        }
        ToolSeparator { visible: !toolBar.compact }
        // Play/Pause (WI-1.470): plays the active file at 1×; lit while playing.
        HitButton {
            objectName: "playPauseButton"
            text: Playback.playing ? "Pause" : "Play"
            checkable: true
            checked: Playback.playing
            enabled: Playback.available
            Layout.preferredWidth: 64  // "Play" and "Pause" take the same room, so the bar does not shift
            Accessible.name: "Play/Pause"
            onClicked: Playback.toggle()
        }
        // Step ◁ / ▷ and the frame box (WI-1.469): one frame in the current order, like ← / →; the box shows the
        // selected frame's position in that order (0-based, Spec rc122 (#1368)) and goes to the one typed.
        HitButton {
            objectName: "stepBackButton"
            text: "Step ◁"
            enabled: FrameNavigator.canStepBack
            Accessible.name: "Step back"
            onClicked: FrameNavigator.navigate("navigate.previous")
        }
        HitButton {
            objectName: "stepForwardButton"
            text: "Step ▷"
            enabled: FrameNavigator.canStepForward
            Accessible.name: "Step forward"
            onClicked: FrameNavigator.navigate("navigate.next")
        }
        OvtSpinBox {
            objectName: "frameSpinBox"
            enabled: FrameNavigator.available
            editable: true
            from: 0
            to: Math.max(0, FrameNavigator.frameCount - 1)
            value: Math.max(0, FrameNavigator.position)
            visible: !toolBar.compact
            implicitHeight: OvtStyle.hitHeight(this)
            Layout.preferredWidth: OvtStyle.touch ? 150 : 84
            Accessible.name: "Frame"
            onValueModified: FrameNavigator.goToPosition(value)
        }
        // Decode / display order (FR-GUI-005): lit in display order; the O key, View ▸ Order and the Timeline's
        // combo drive the same order.
        HitButton {
            objectName: "orderButton"
            text: "Dec/Disp"
            visible: !toolBar.compact
            checkable: true
            checked: FrameNavigator.displayOrder
            enabled: FrameNavigator.available
            Accessible.name: "Decode or display order"
            Accessible.description: FrameNavigator.displayOrder ? "Display order" : "Decode order"
            onClicked: {
                FrameNavigator.toggleOrder()
                checked = Qt.binding(() => FrameNavigator.displayOrder)  // the click toggled it; the order decides
            }
        }
        ToolSeparator { visible: !toolBar.compact }
        HitButton { objectName: "zoomOutButton"; text: "−"; Accessible.name: "Zoom out"; visible: !toolBar.compact; enabled: toolBar.hasFile && toolBar.actions !== null; onClicked: toolBar.fire("view.zoom.out") }
        HitButton { objectName: "zoomFitButton"; text: "Fit"; enabled: toolBar.hasFile && toolBar.actions !== null; onClicked: toolBar.fire("view.zoom.fit") }
        HitButton { objectName: "zoomInButton"; text: "+"; Accessible.name: "Zoom in"; visible: !toolBar.compact; enabled: toolBar.hasFile && toolBar.actions !== null; onClicked: toolBar.fire("view.zoom.in") }
        ComboBox {
            popup.palette: OvtStyle.popupPalette
            objectName: "planeCombo"
            model: ["YUV", "Y", "U", "V", "Gray"]
            readonly property var ids: ["view.plane.yuv", "view.plane.y", "view.plane.u", "view.plane.v", "view.plane.gray"]
            enabled: toolBar.hasFile && toolBar.actions !== null
            currentIndex: toolBar.actions ? toolBar.actions.planeMode : 0
            implicitHeight: OvtStyle.hitHeight(this)
            Layout.preferredWidth: 72
            Accessible.name: "Plane"
            onActivated: index => {
                toolBar.fire(ids[index])
                currentIndex = Qt.binding(() => toolBar.actions ? toolBar.actions.planeMode : 0)
            }
        }
        ToolSeparator { visible: !toolBar.compact }
        // F1–F12 (§11.4.2); a mode the plugin cannot serve is listed as n/a and does nothing.
        ComboBox {
            popup.palette: OvtStyle.popupPalette
            objectName: "overlayModeCombo"
            model: {
                const names = []
                // OverlayModes.mode is read so that the names are rebuilt with its `changed`, which also reports the plugin's
                // available modes (modeText() itself notifies nothing).
                for (let k = 1; k <= 12 && OverlayModes.mode >= 1; ++k)
                    names.push("F" + k + " " + OverlayModes.modeText(k))
                return names
            }
            enabled: toolBar.hasFile && toolBar.actions !== null
            currentIndex: OverlayModes.mode - 1
            implicitHeight: OvtStyle.hitHeight(this)
            Layout.preferredWidth: 130
            Accessible.name: "Overlay mode"
            onActivated: index => {
                toolBar.fire("overlays.mode.f" + (index + 1))
                currentIndex = Qt.binding(() => OverlayModes.mode - 1)
            }
        }
        ToolSeparator { visible: !toolBar.compact }
        Item {
            visible: !toolBar.compact
            implicitWidth: compareCombo.implicitWidth
            implicitHeight: compareCombo.implicitHeight
            Layout.preferredWidth: 110
            ComboBox {
                id: compareCombo

                popup.palette: OvtStyle.popupPalette

                objectName: "toolbarCompareCombo"
                anchors.fill: parent
                model: toolBar.compareNames
                enabled: toolBar.compareAvailable
                currentIndex: toolBar.actions ? toolBar.actions.compareMode : 0
                implicitHeight: OvtStyle.hitHeight(this)
                Accessible.name: "Compare mode"
                Accessible.description: compareHover.toolTipText
                onActivated: index => {
                    toolBar.fire(toolBar.compareIds[index])
                    currentIndex = Qt.binding(() => toolBar.actions ? toolBar.actions.compareMode : 0)
                }
            }
            // Disabled without a reference (#1468), and a disabled combo gets no hover: the reason hangs on the parent.
            HoverHandler {
                id: compareHover

                readonly property string toolTipText: toolBar.compareAvailable ? qsTr("Compare mode (C, Shift+C)")
                                                                               : toolBar.compareReason
            }
            ToolTip.visible: compareHover.hovered && Platform.hasHover
            ToolTip.text: compareHover.toolTipText
        }
        ToolSeparator { visible: !toolBar.compact }
        // Lit while the picture is in NATIVE (HDR) mode; disabled with the reason on an SDR display (§11.2.4, WI-1.463).
        Item {
            implicitWidth: hdrOutputButton.implicitWidth
            implicitHeight: hdrOutputButton.implicitHeight
            HitButton {
                id: hdrOutputButton

                objectName: "hdrOutputButton"
                text: "HDR output"
                readonly property bool lit: DisplayCaps.outputEncoding !== "" && DisplayCaps.outputEncoding !== "Srgb8"

                checkable: true
                checked: lit
                enabled: DisplayCaps.hdrCapable
                onClicked: {
                    HdrView.hdrOutput = !HdrView.hdrOutput
                    checked = Qt.binding(() => hdrOutputButton.lit)  // the click toggled it; NATIVE mode decides
                }
                Accessible.description: hdrOutputHover.toolTipText
            }
            // A disabled button gets no hover, so the tooltip hangs on its parent.
            HoverHandler {
                id: hdrOutputHover

                readonly property string toolTipText: DisplayCaps.hdrCapable ? qsTr("HDR output (Ctrl+H)")
                                                                             : DisplayCaps.reason
            }
            ToolTip.visible: hdrOutputHover.hovered
            ToolTip.text: hdrOutputHover.toolTipText
        }
        Item { Layout.fillWidth: true }
        // The controls the compact row leaves out (see the top of the file).
        HitButton {
            objectName: "toolOverflow"
            text: "⋯"
            visible: toolBar.compact
            Accessible.name: qsTr("More tools")
            onClicked: overflowMenu.popup(this, 0, height)
        }
        HitButton {
            objectName: "jobsButton"
            text: JobsModel.activeCount > 0 ? "Jobs (" + JobsModel.activeCount + ")" : "Jobs"
            Accessible.name: "Jobs"
            onClicked: toolBar.jobsClicked()
        }
    }

    // The overflow menu of the compact row (a popup, so it stays out of the RowLayout). Its entries trigger the same
    // actions as the row's controls.
    Menu {
        id: overflowMenu

        palette: OvtStyle.popupPalette

        objectName: "toolOverflowMenu"
        cascade: true  // as OvtMenu: a submenu opens beside its item, on Android too
        leftMargin: OvtStyle.safeLeft
        topMargin: OvtStyle.safeTop
        rightMargin: OvtStyle.safeRight
        bottomMargin: OvtStyle.safeBottom

        MenuItem {
            objectName: "toolOverflowOpen"
            text: "Open"
            enabled: toolBar.actions !== null && toolBar.actions.isEnabled("file.open")
            implicitHeight: OvtStyle.hitHeight(this)
            onTriggered: toolBar.actions.trigger("file.open")
        }
        MenuItem {
            objectName: "toolOverflowOpenReference"
            text: "Open Reference"
            enabled: toolBar.actions !== null && toolBar.actions.isEnabled("file.openReference")
            implicitHeight: OvtStyle.hitHeight(this)
            onTriggered: toolBar.actions.trigger("file.openReference")
        }
        // The frame box, as in the row.
        OvtSpinBox {
            objectName: "toolOverflowFrame"
            enabled: FrameNavigator.available
            editable: true
            from: 0
            to: Math.max(0, FrameNavigator.frameCount - 1)
            value: Math.max(0, FrameNavigator.position)
            implicitHeight: OvtStyle.hitHeight(this)
            Accessible.name: "Frame"
            onValueModified: FrameNavigator.goToPosition(value)
        }
        MenuItem {
            objectName: "toolOverflowOrder"
            text: "Dec/Disp"
            checkable: true
            checked: FrameNavigator.displayOrder
            enabled: FrameNavigator.available
            implicitHeight: OvtStyle.hitHeight(this)
            onTriggered: {
                FrameNavigator.toggleOrder()
                checked = Qt.binding(() => FrameNavigator.displayOrder)
            }
        }
        MenuItem {
            objectName: "toolOverflowZoomOut"
            text: "Zoom −"
            enabled: toolBar.hasFile && toolBar.actions !== null
            implicitHeight: OvtStyle.hitHeight(this)
            onTriggered: toolBar.fire("view.zoom.out")
        }
        MenuItem {
            objectName: "toolOverflowZoomIn"
            text: "Zoom +"
            enabled: toolBar.hasFile && toolBar.actions !== null
            implicitHeight: OvtStyle.hitHeight(this)
            onTriggered: toolBar.fire("view.zoom.in")
        }
        Menu {
            id: compareMenu

            palette: OvtStyle.popupPalette

            objectName: "toolOverflowCompare"
            // Touch has no tooltip, so the title says why the submenu is off (#1468).
            title: toolBar.compareAvailable ? "Compare mode" : "Compare mode (" + toolBar.compareReason + ")"
            enabled: toolBar.compareAvailable
            leftMargin: OvtStyle.safeLeft
            topMargin: OvtStyle.safeTop
            rightMargin: OvtStyle.safeRight
            bottomMargin: OvtStyle.safeBottom

            Repeater {
                model: toolBar.compareNames

                MenuItem {
                    required property int index
                    required property string modelData

                    text: modelData
                    checkable: true
                    checked: toolBar.actions ? toolBar.actions.compareMode === index : index === 0
                    implicitHeight: OvtStyle.hitHeight(this)
                    onTriggered: {
                        toolBar.fire(toolBar.compareIds[index])
                        checked = Qt.binding(() => toolBar.actions ? toolBar.actions.compareMode === index
                                                                   : index === 0)
                    }
                }
            }
        }
        // The item Menu makes for the submenu gets the hit height too.
        Component.onCompleted: {
            const item = overflowMenu.itemAt(overflowMenu.count - 1)
            if (item)
                item.implicitHeight = Qt.binding(() => OvtStyle.hitHeight(item))
        }
    }
}
