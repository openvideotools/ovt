// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The dock workspace of the main window (chapter 11 §11.2.2; WI-1.451): Left | (Center over Bottom) | Right, each
// area a SplitView of DockGroups, plus floating windows on the desktop, the drop indicator and the dock shortcuts.
// Panel items live here, one per open panel, and are re-parented into whichever group shows them, so moving a tab
// keeps the panel (and its state). Later work items register their panels in `panelComponents` (id → Component).

import QtQuick
import QtQuick.Controls
import OvtStudio

Item {
    id: workspace

    objectName: "dockWorkspace"

    property var panelComponents: ({})
    // The shell's Actions (activated(id) signal); null in tests that build the workspace alone.
    property var actions: null
    // The panel that Ctrl+Tab cycles from (the last one focused or clicked).
    property string focusedPanel: "picture"
    readonly property alias dropIndicator: dropIndicator
    // The outer SplitView, for tests (horizontal, vertical in the stacked classes).
    readonly property alias splitRoot: row
    // The layout class of §11.5.2 (WI-A.451): "three" is the desktop skeleton unchanged; CompactLayout sets the others.
    // "two": picture 60 % + right tabbed area, compact timeline (120 dp), the left area only while `drawerOpen`.
    // "vertical": picture on top (50 %), timeline strip (96 dp), tabbed area below. "single": one area at a time,
    // `singleIndex` 0 Picture, 1 Timeline (bottom), 2 Info (right), 3 More (left).
    property string layoutClass: "three"
    property bool drawerOpen: false
    property int singleIndex: 0
    readonly property bool compact: layoutClass !== "three"
    readonly property bool single: layoutClass === "single"
    readonly property bool stacked: layoutClass === "vertical" || layoutClass === "single"
    // Dock drag-and-drop is off below 1200 dp (§11.5.2); tabs reorder by long-press there (WI-A.453).
    readonly property bool dragEnabled: !compact
    // §11.5.2 two-pane and vertical: "Right tabbed area" plus the Timeline strip. Every panel of the Right and Bottom
    // areas except the Timeline becomes one tab of the Right area (Syntax, Selection Info, …, Hex: one scrollable tab
    // bar), and the Bottom area shows the Timeline alone, without a tab bar. The model keeps its groups.
    readonly property bool tabbedArea: layoutClass === "two" || layoutClass === "vertical"
    // The current tab of the tabbed area (a panel id; the first tab when empty or closed).
    property string tabbedPanel: ""
    function areaPanels(name) {
        const result = []
        for (const g of (DockModel.areas[name] || []))
            for (const id of g.panelIds)
                result.push(id)
        return result
    }
    // Strings, so that the merged groups change only when their panels do.
    readonly property string tabbedJson: tabbedArea
        ? JSON.stringify(areaPanels("right").concat(areaPanels("bottom").filter(id => id !== "timeline"))) : ""
    readonly property string stripJson: tabbedArea
        ? JSON.stringify(areaPanels("bottom").filter(id => id === "timeline")) : ""
    readonly property real handleSize: Platform.isAndroid ? 12 : 6 // §11.2.2: 6 dip, 12 dip touch area

    // The timeline strip of the two-pane and vertical classes gives way to the Picture on a short window (#1616): on a
    // phone in landscape the fixed 120 dp strip left the Picture a negative height. The strip shrinks until the
    // frame itself has `frameMinHeight` (the Picture group's tab bar, header and status strip come on top), but never
    // below one 48 dp touch row, because the Timeline stays visible in every class (FR-AND-008).
    // §11.5.2 short windows (#1692, rc129): 120 / 96 dp are nominal; the strip gives way until the Picture frame has 96 dp.
    readonly property real frameMinHeight: 96
    readonly property real pictureMinHeight: frameMinHeight + centerGroup.chromeHeight
    // Set by AppShell on a short window (a phone in landscape): a Picture alone in its group shows no tab header there,
    // its title and menu cost 48 dp the frame needs (the Help menu and the drawer still reach everything).
    property bool shortWindow: false
    readonly property real stripMinHeight: 48
    // The vertical class's tabbed area keeps 60 dp, except on a short window, where it gives way first: the Picture's
    // frame and the strip's one row come before it (a 320 dp tall phone in landscape left the frame 16 dp, CI #1728).
    // Its splitter handle still gives it more; a taller window gives it its 60 dp back.
    readonly property real tabbedMinHeight: shortWindow
        ? Math.max(0, Math.min(60, height - 2 * handleSize - pictureMinHeight - stripMinHeight)) : 60
    readonly property real stripNominalHeight: layoutClass === "two" ? 120 : 96
    readonly property real stripHeight: {
        if (!tabbedArea)
            return 0
        // Two-pane: the strip shares the left column, the whole height, with the Picture (the workspace height, not
        // the column's, which the SplitView sets only on its next layout). Vertical: the Picture, the strip and the
        // tabbed area (tabbedMinHeight) stack in the whole height.
        const room = layoutClass === "two" ? height - handleSize - pictureMinHeight
                                           : height - tabbedMinHeight - 2 * handleSize - pictureMinHeight
        return Math.max(stripMinHeight, Math.min(stripNominalHeight, room))
    }

    property var panelItems: ({})
    property var groupItems: []
    // A panel that another host holds instead of a group (the Android player layout's Picture, §11.5.8, WI-A.460).
    // The groups leave it alone; when it is released they place it again.
    property string reservedPanel: ""
    onReservedPanelChanged: {
        for (const group of groupItems)
            group.place()
    }

    function registerGroup(group) {
        groupItems.push(group)
    }
    function unregisterGroup(group) {
        const i = groupItems.indexOf(group)
        if (i >= 0)
            groupItems.splice(i, 1)
    }

    // The item of an open panel, created on first use.
    function panelItem(id) {
        let item = panelItems[id]
        if (!item) {
            const component = panelComponents[id] ?? placeholder
            item = component.createObject(parking, {"panelId": id})
            // The active file's StreamIndex (WI-2.490): Timeline and Ref graph name it `index`, the others
            // `streamIndex`.
            if (item.streamIndex !== undefined)
                item.streamIndex = Qt.binding(() => StreamSessions.activeIndex)
            else if (item.index !== undefined)
                item.index = Qt.binding(() => StreamSessions.activeIndex)
            panelItems[id] = item
        }
        return item
    }

    // The panel item that holds the keyboard focus (the window's active focus item or an ancestor of it), else the one
    // Ctrl+Tab cycles from; null when neither exists.
    function focusedPanelItem() {
        let item = Window.window ? Window.window.activeFocusItem : null
        while (item) {
            for (const id of Object.keys(panelItems)) {
                if (panelItems[id] === item)
                    return item
            }
            item = item.parent
        }
        return panelItems[focusedPanel] ?? null
    }

    // Edit ▸ Copy as JSON / Ctrl+Shift+C (§11.3 rule (f), WI-2.488c): the focused panel copies its focused record as
    // JSON through its copyJson(). A panel without one (the placeholder of a panel not built yet) copies nothing.
    // Returns whether something reached the clipboard.
    function copyFocusedAsJson() {
        const item = focusedPanelItem()
        CopyAsJson.clearError()
        if (item !== null && typeof item.copyJson === "function" && item.copyJson() === true)
            return true
        // No silent drop: a panel with nothing to copy, a placeholder, or a record that is not valid JSON says so.
        if (actions !== null)
            actions.showNote(CopyAsJson.lastError !== "" ? CopyAsJson.lastError : qsTr("This panel has no JSON record to copy."))
        return false
    }

    function focusPanel(id) {
        if (!DockModel.setCurrentPanel(id))
            return
        if (rightArea.merged && rightArea.mergedPanels.indexOf(id) >= 0)
            tabbedPanel = id
        focusedPanel = id
        panelItem(id).forceActiveFocus()
    }

    // Closed panels are destroyed (their state goes with them, §11.2.2 keeps it in panel_state once projects exist).
    function prune() {
        const open = DockModel.openPanels
        for (const id of Object.keys(panelItems)) {
            if (open.indexOf(id) < 0) {
                panelItems[id].destroy()
                delete panelItems[id]
            }
        }
        if (open.indexOf(focusedPanel) < 0)
            focusedPanel = "picture"
    }

    // Sets the fill flags again once the row has its new orientation. SplitView picks its fill item when a fill flag
    // changes, using the orientation of that moment, and the flags follow the class before the row does: back from
    // "vertical" the right area (fillHeight there) stayed the fill item, full width, and the Picture had none (Pixel
    // Fold, portrait and back to landscape). Toggling makes it choose again. (The declarative values below are the
    // start-up ones; from the first call on these assignments keep them.)
    function refreshFill() {
        if (row.orientation !== (stacked ? Qt.Vertical : Qt.Horizontal))
            return
        for (const [item, horizontal, vertical] of [[leftArea, false, single], [column, !stacked, single],
                                                    [rightArea, false, stacked]]) {
            item.SplitView.fillWidth = !horizontal
            item.SplitView.fillWidth = horizontal
            item.SplitView.fillHeight = !vertical
            item.SplitView.fillHeight = vertical
        }
    }

    function applySizes() {
        refreshFill()
        if (compact) {
            applyCompactSizes()
            return
        }
        leftArea.SplitView.preferredWidth = -1
        leftArea.SplitView.preferredWidth = width * DockModel.leftSize
        rightArea.SplitView.preferredWidth = width * DockModel.rightSize
        bottomArea.SplitView.preferredHeight = column.height * DockModel.bottomSize
    }

    // The compact classes size the areas from the window, not from the persisted desktop fractions, which stay as
    // they are for the next time the window is wide.
    function applyCompactSizes() {
        if (layoutClass === "two")
            rightArea.SplitView.preferredWidth = width * 0.4
        bottomArea.SplitView.preferredHeight = stripHeight
        // Vertical: half the height for the Picture, at least its minimum, as far as the tabbed area keeps its
        // tabbedMinHeight.
        const picture = Math.min(Math.max(height * 0.5, pictureMinHeight),
                                 height - tabbedMinHeight - 2 * handleSize - stripHeight)
        column.SplitView.preferredHeight = stacked ? picture + handleSize + stripHeight : -1
    }
    onStripHeightChanged: if (compact) applySizes()
    onTabbedMinHeightChanged: if (compact) applySizes()
    // Only on a short window, where the frame needs the room: elsewhere a file opening must not reset a dragged splitter.
    onPictureMinHeightChanged: if (compact && shortWindow) applySizes()
    // Again once the row's orientation has followed the class: the bindings change in no set order.
    onLayoutClassChanged: {
        applySizes()
        Qt.callLater(applySizes)
    }
    onHeightChanged: if (compact) applySizes()

    Connections {
        target: DockModel
        function onLayoutChanged() {
            workspace.prune()
            workspace.applySizes()
        }
    }
    onWidthChanged: applySizes()

    // Holds panel items that no group shows at the moment.
    Item {
        id: parking

        visible: false
    }

    Component {
        id: placeholder

        Rectangle {
            id: panel

            required property string panelId
            // The empty states of panels not built yet are §11.8's sentences (EmptyState.placeholderTextFor).
            readonly property string emptyText: emptyState.placeholderTextFor(panelId, DockModel.panelTitle(panelId))

            color: OvtStyle.panel
            Accessible.name: DockModel.panelTitle(panelId)

            // The Picture area shows the Welcome page while no file is open (§11.8).
            WelcomePage {
                anchors.fill: parent
                visible: panel.panelId === "picture" && Project.fileCount === 0
                actions: workspace.actions
            }
            EmptyState {
                id: emptyState

                anchors.fill: parent
                visible: !(panel.panelId === "picture" && Project.fileCount === 0)
                text: panel.emptyText
            }
        }
    }

    component Handle: Rectangle {
        implicitWidth: workspace.handleSize
        implicitHeight: workspace.handleSize
        color: SplitHandle.pressed ? OvtStyle.accent : SplitHandle.hovered ? OvtStyle.border : OvtStyle.window
        TapHandler {
            onDoubleTapped: DockModel.resetSizes()
        }
    }

    // Writes the area sizes back once a splitter drag ends.
    function storeAreaSizes() {
        if (!compact && width > 0 && column.height > 0) {
            DockModel.leftSize = leftArea.visible ? leftArea.width / width : DockModel.leftSize
            DockModel.rightSize = rightArea.visible ? rightArea.width / width : DockModel.rightSize
            DockModel.bottomSize = bottomArea.visible ? bottomArea.height / column.height : DockModel.bottomSize
        }
    }

    SplitView {
        id: row

        anchors.fill: parent
        orientation: workspace.stacked ? Qt.Vertical : Qt.Horizontal
        handle: Handle {}
        onResizingChanged: if (!resizing) workspace.storeAreaSizes()

        DockArea {
            id: leftArea

            objectName: "dockArea_left"
            areaName: "left"
            workspace: workspace
            // The Left area becomes a drawer below 1200 dp (opened from the hamburger; "More" in the single pane).
            visible: DockModel.leftVisible && !DockModel.pictureOnly && groupCount > 0
                     && (!workspace.compact || (workspace.single ? workspace.singleIndex === 3 : workspace.drawerOpen))
            SplitView.minimumWidth: workspace.stacked ? 0 : 120
            SplitView.minimumHeight: workspace.stacked ? 60 : 0
            SplitView.fillHeight: workspace.single
        }

        SplitView {
            id: column

            orientation: Qt.Vertical
            visible: !workspace.single || workspace.singleIndex <= 1
            SplitView.fillWidth: !workspace.stacked
            // Three-pane: a splitter drag stops before the Picture column is narrower than 30 % of the window, the
            // share the model keeps on restore (#1694).
            SplitView.minimumWidth: workspace.compact ? 0 : workspace.width * 0.3
            SplitView.fillHeight: workspace.single
            onHeightChanged: workspace.applySizes()
            handle: Handle {}
            onResizingChanged: if (!resizing) workspace.storeAreaSizes()

            DockGroup {
                id: centerGroup

                readonly property var info: DockModel.areas.center[0]
                objectName: "dockGroup_center"
                workspace: workspace
                areaName: "center"
                groupIndex: info.group
                panelIds: info.panelIds
                currentIndex: info.currentIndex
                visible: !workspace.single || workspace.singleIndex === 0
                showTabBar: !(workspace.shortWindow && workspace.tabbedArea && panelIds.length === 1)
                SplitView.fillHeight: true
                // Three-pane: the bottom splitter stops at 30 % of the column for the Picture too (#1694).
                SplitView.minimumHeight: workspace.compact ? 0 : column.height * 0.3
            }

            DockArea {
                id: bottomArea

                objectName: "dockArea_bottom"
                areaName: "bottom"
                workspace: workspace
                visible: DockModel.bottomVisible && !DockModel.pictureOnly && shownCount > 0
                         && (!workspace.single || workspace.singleIndex === 1)
                mergedPanels: workspace.stripJson !== "" ? JSON.parse(workspace.stripJson) : null
                mergedTabBar: false
                SplitView.fillHeight: workspace.single
                SplitView.minimumHeight: workspace.compact && !workspace.single ? 0 : 80
                // The timeline is a fixed strip in the compact classes (120 dp two-pane, 96 dp vertical), shorter
                // when the Picture needs the height (workspace.stripHeight).
                SplitView.maximumHeight: workspace.compact && !workspace.single ? workspace.stripHeight : Infinity
            }
        }

        DockArea {
            id: rightArea

            objectName: "dockArea_right"
            areaName: "right"
            workspace: workspace
            visible: DockModel.rightVisible && !DockModel.pictureOnly && shownCount > 0
                     && (!workspace.single || workspace.singleIndex === 2)
            mergedPanels: workspace.tabbedJson !== "" ? JSON.parse(workspace.tabbedJson) : null
            mergedCurrent: workspace.tabbedPanel
            onMergedSelected: (panelId) => workspace.tabbedPanel = panelId
            SplitView.minimumWidth: workspace.stacked ? 0 : 120
            SplitView.minimumHeight: workspace.stacked ? workspace.tabbedMinHeight : 0
            SplitView.fillHeight: workspace.stacked
        }
    }

    // Floating windows (desktop only, §11.2.1): the file is not even part of the Android build.
    readonly property string floatingJson: DockModel.floatingSupported ? JSON.stringify(DockModel.areas.floating) : "[]"
    Repeater {
        model: JSON.parse(workspace.floatingJson)
        delegate: Loader {
            required property var modelData

            source: Qt.resolvedUrl("DockFloatingWindow.qml")
            onLoaded: item.setup(modelData, workspace)
        }
    }

    DockDropIndicator {
        id: dropIndicator

        anchors.fill: parent
        workspace: workspace
    }

    // Keyboard (§11.2.2): the keys come from the Keymap through the shortcut layer (WI-1.466); Actions handles the
    // model toggles (Picture only, areas) and this item the ones that need the panel items.
    // "Copy as command" (WI-2.522): the panels' menu items call CommandBuilder; the status bar says what happened.
    Connections {
        target: CommandBuilder
        enabled: workspace.actions !== null

        function onCopied(panel, command) {
            workspace.actions.showNote(qsTr("Copied: %1").arg(command))
        }
        function onErrorChanged() {
            if (CommandBuilder.lastError !== "")
                workspace.actions.showNote(CommandBuilder.lastError)
        }
    }

    Connections {
        target: workspace.actions
        enabled: workspace.actions !== null

        function onActivated(id) {
            if (id === "edit.copyJson") {
                workspace.copyFocusedAsJson()
            } else if (id === "view.nextTab" || id === "view.previousTab") {
                workspace.focusPanel(DockModel.cycleTab(workspace.focusedPanel, id === "view.nextTab" ? 1 : -1))
            } else if (id.indexOf("view.focusPanel") === 0) {
                const n = Number(id.substring("view.focusPanel".length)) - 1
                const order = DockModel.tabOrder()
                if (n >= 0 && n < order.length)
                    workspace.focusPanel(order[n])
            }
        }
    }
}
