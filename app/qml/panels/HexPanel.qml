// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Hex panel (chapter 11 §11.3.5, WI-1.458): 16 bytes per row with offset, hex and ASCII columns, the unit / box
// bands, EPB bytes dimmed and struck through, the selected field's bits highlighted (partial bytes striped), the bit
// ribbon (Ctrl+B), Go to (0x…, decimal, unit:N, frame:N), the byte search with `??` wildcards (F3 / Shift+F3 for the
// next / previous match) and the scope combo. All of it is computed in HexModel; this file only draws.
// `Ctrl+B` is a panel key: `B` stays the window's Add bookmark and is never taken here.

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

// A FocusScope, so that panel.activeFocus is true while the table or the search field inside has the focus (Ctrl+F).
FocusScope {
    id: panel

    // The StreamIndexModel of the open file (null: no bands, no EPB marks).
    property var streamIndex: null
    // The shell's Actions (Ctrl+F focuses the search field); optional.
    property var shellActions: null
    // Set by the dock workspace when it creates the panel item (it passes {"panelId": id}).
    property string panelId: "hex"
    readonly property alias hex: hex
    readonly property alias table: table
    // What the test IPC reads (§14.10.3 script 1): the highlighted field and the file bytes of the rows in view.
    readonly property var highlightedBitSpan: hex.highlightedBitSpan
    readonly property real firstVisibleOffset: table.rows > 0 ? hex.offsetOfRow(Math.max(0, table.topRow)) : -1
    readonly property real lastVisibleOffset: table.rows > 0
                                              ? Math.min(hex.fileSize - 1,
                                                         hex.offsetOfRow(Math.max(0, table.bottomRow)) + 15)
                                              : -1

    objectName: "hexPanel"
    implicitHeight: 300
    Accessible.name: "Hex"

    readonly property real rowHeight: 18
    readonly property var columnWidths: [78, 22, 22, 22, 22, 22, 22, 22, 22, 28, 22, 22, 22, 22, 22, 22, 22, 150]
    readonly property color gold: "#FFD700"
    // §11.3.5: #1E88E5 at 12 % / 8 %, the prefix darker; boxes use the same scheme with darker headers.
    readonly property var bandColor: [
        "transparent", Qt.rgba(0.118, 0.533, 0.898, 0.12), Qt.rgba(0.118, 0.533, 0.898, 0.08),
        Qt.rgba(0.118, 0.533, 0.898, 0.28), Qt.rgba(0.2, 0.7, 0.4, 0.12), Qt.rgba(0.2, 0.7, 0.4, 0.08),
        Qt.rgba(0.2, 0.7, 0.4, 0.28)
    ]

    HexModel {
        id: hex

        streamIndex: panel.streamIndex
        selection: Selection
        jobs: JobsModel
        sessions: StreamSessions

        // Every reset (a new file, a new scope) starts at the first row. Qt 6.8's TableView keeps its top-left cell
        // across a model reset and then walks row by row from there to the new position, which takes minutes past a
        // few million rows (WI-1.576); scrolling to the top while the old rows still exist avoids the walk. A reveal
        // after the reset positions the view again.
        // `resetting` keeps followWindow / applyPending out while the model resets: setting contentY here moves the view
        // and must not start a second window move inside this one. A wanted row does not outlive a reset either; the
        // code that caused the reset sets it again after it.
        onModelAboutToBeReset: {
            panel.resetting = true
            panel.pendingRow = -1
            table.contentY = 0
        }
        onModelReset: {
            panel.resetting = false
            panel.justReset = true
        }

        onRevealRequested: function (row) {
            // Keep the row in view, centred when it was off screen. `row` is a table row of the current window. A row
            // cut by the top or bottom edge counts as off screen (TableView's topRow / bottomRow also count a partly
            // visible row, which left the revealed byte half hidden, #2070). It is checked again by the timer until the
            // revealed row itself is fully visible, so a position set while the table was still rebuilding cannot
            // leave it at the edge.
            if (!panel.rowFullyVisible(row)) {
                panel.pendingReveal = row
                panel.positionAt(Math.max(0, row - panel.revealLead()), false)
            }
        }
        onSourceChanged: {
            panel.pendingRow = -1
            panel.scrollError = ""
        }
    }

    // The first view row on screen, over the whole file: the table holds only a window of the rows (#1547), so its own
    // pixel range, scroll bar and topRow never see more than HexModel::kWindowRows rows.
    // (From contentY, which moves at once; topRow follows after the delegates are laid out.)
    readonly property real tableTopRow: Math.max(0, Math.floor(table.contentY / rowHeight))
    readonly property real topViewRow: hex.windowFirstRow + tableTopRow
    readonly property real visibleRows: Math.max(1, table.height / rowHeight)

    // A table row to bring to the top. A window move is a model reset and the TableView rebuilds after it, forgetting a
    // position set meanwhile and reporting its old topRow / bottomRow until it has rebuilt (WI-1.576). So the position is
    // set at once, and then checked on a timer: a tick is long after the rebuild, applies it again when the row is not
    // there yet, and gives up after pendingLimitMs. Nothing here is driven by the table's own layout signals, so it cannot
    // feed back into itself.
    property int pendingRow: -1
    property int pendingReveal: -1  // the revealed table row a non-exact pendingRow is for; -1 for an exact position
    property bool pendingExact: false
    property real pendingSince: 0  // Date.now() when the wanted row was set; it is given up after pendingLimitMs
    readonly property int pendingLimitMs: 5000
    property bool resetting: false
    // True from a model reset until the next timer tick: the table has not rebuilt yet, and positioning it now makes it
    // walk every row between its old top row and the new one (33 s for 262 144 rows in a debug build).
    property bool justReset: false
    // Set when a wanted row could not be reached; shown beside the search status instead of staying on the wrong row.
    property string scrollError: ""

    // The rows that fit whole into the table. Under one row nothing can be fully visible, and a row at the top is as
    // good as it gets.
    function wholeRows() {
        return Math.floor(table.height / rowHeight)
    }

    // The rows kept above a revealed row: two, fewer when the table is too short for them (a short panel would
    // otherwise put the revealed row below its bottom edge and never see it fully visible).
    function revealLead() {
        return Math.min(2, Math.max(0, wholeRows() - 1))
    }

    // True when the whole of this table row is on screen (the top row when no row fits whole). From contentY, which
    // moves at once (see tableTopRow).
    function rowFullyVisible(row) {
        if (wholeRows() < 1)
            return row === Math.floor(table.contentY / rowHeight)
        const firstFull = Math.ceil(table.contentY / rowHeight)
        const lastFull = Math.floor((table.contentY + table.height) / rowHeight) - 1
        return row >= firstFull && row <= lastFull
    }

    function positionAt(row, exact) {
        if (exact)
            pendingReveal = -1
        pendingRow = row
        pendingExact = exact
        pendingSince = Date.now()
        scrollError = ""
        if (!resetting && !justReset && table.rows > 0)
            table.positionViewAtRow(row, Qt.AlignTop)
    }

    function applyPending() {
        if (resetting || pendingRow < 0 || table.rows <= 0)
            return
        justReset = false
        const atEnd = table.bottomRow === table.rows - 1 && pendingRow >= table.topRow
        const there = pendingExact ? (table.topRow === pendingRow || atEnd)
                                   : (pendingReveal >= 0 ? rowFullyVisible(pendingReveal)
                                                         : (pendingRow >= table.topRow && pendingRow <= table.bottomRow))
        if (there) {
            pendingRow = -1
            pendingReveal = -1
        } else if (Date.now() - pendingSince > pendingLimitMs) {
            scrollError = qsTr("Could not scroll to offset %1 (#1547)").arg(hex.offsetText(hex.offsetOfRow(pendingRow)))
            pendingRow = -1
            pendingReveal = -1
        } else
            table.positionViewAtRow(pendingRow, Qt.AlignTop)
    }

    Timer {
        interval: 50
        repeat: true
        running: panel.pendingRow >= 0
        onTriggered: panel.applyPending()
    }

    // Scrolls so that this view row is at the top; moves the table's window when it is not in it.
    function scrollToViewRow(viewRow) {
        const row = hex.showViewRow(Math.max(0, Math.min(viewRow, hex.totalRows - 1)))
        if (row >= 0)
            positionAt(row, true)
    }

    // Wheel, keys and flicks stay inside the window; near its edge the window follows, with the same row on top.
    function followWindow() {
        if (!resetting && pendingRow < 0 && hex.hasSource && table.rows > 0
                && hex.nearWindowEdge(tableTopRow, tableTopRow + Math.ceil(visibleRows)))
            scrollToViewRow(topViewRow)
    }

    Connections {
        target: panel.shellActions
        ignoreUnknownSignals: true
        function onActivated(id) {
            if (id === "edit.find" && panel.activeFocus)
                findField.forceActiveFocus()
        }
    }

    function status() {
        if (!hex.hasSource)
            return ""
        if (hex.searching)
            return qsTr("Searching…")
        if (hex.matchCount > 0) {
            // Before F3 / the arrows step to one, no match is current: say how many there are, not "0 of N".
            if (hex.currentMatch < 0)
                return qsTr("%n match(es)", "", hex.matchCount) + (hex.truncated ? "+" : "")
            return qsTr("%1 of %2").arg(hex.currentMatch + 1).arg(hex.matchCount) + (hex.truncated ? "+" : "")
        }
        return findField.text.length > 0 && findField.searched ? qsTr("No match") : ""
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: OvtStyle.spacing

        RowLayout {
            Layout.fillWidth: true
            Layout.margins: OvtStyle.spacing
            spacing: OvtStyle.spacing
            visible: hex.hasSource

            TextField {
                id: gotoField

                implicitHeight: OvtStyle.hitHeight(this)
                objectName: "hexGoto"
                placeholderText: qsTr("goto: 0x1A3F40")
                Layout.preferredWidth: 150
                color: gotoError.length > 0 ? OvtStyle.error : OvtStyle.text
                property string gotoError: ""
                onTextChanged: gotoError = ""
                onAccepted: {
                    gotoError = hex.goTo(text)
                    if (gotoError.length === 0)
                        table.forceActiveFocus()
                }
                Accessible.name: "Go to offset, unit or frame"
                ToolTip.visible: gotoError.length > 0
                ToolTip.text: gotoError
            }
            TextField {
                id: findField

                implicitHeight: OvtStyle.hitHeight(this)
                objectName: "hexFind"
                placeholderText: qsTr("find bytes: 00 00 01")
                Layout.preferredWidth: 190
                property bool searched: false
                property string findError: ""
                color: findError.length > 0 ? OvtStyle.error : OvtStyle.text
                onTextChanged: {
                    searched = false
                    findError = ""
                }
                onAccepted: {
                    findError = hex.search(text)
                    searched = findError.length === 0
                }
                Accessible.name: "Find bytes"
                ToolTip.visible: findError.length > 0
                ToolTip.text: findError
            }
            Button {
                implicitHeight: OvtStyle.hitHeight(this)
                implicitWidth: OvtStyle.hitWidth(this)
                objectName: "hexPrev"
                text: "◀"
                enabled: hex.matchCount > 0
                onClicked: hex.findPrevious()
                Accessible.name: "Previous match"
            }
            Button {
                implicitHeight: OvtStyle.hitHeight(this)
                implicitWidth: OvtStyle.hitWidth(this)
                objectName: "hexNext"
                text: "▶"
                enabled: hex.matchCount > 0
                onClicked: hex.findNext()
                Accessible.name: "Next match"
            }
            Label {
                objectName: "hexSearchStatus"
                text: panel.status()
                color: OvtStyle.textMuted
            }
            Label {
                objectName: "hexScrollError"
                visible: panel.scrollError !== ""
                text: panel.scrollError
                color: OvtStyle.error
                elide: Text.ElideRight
                Layout.maximumWidth: 420
            }
            Item {
                Layout.fillWidth: true
            }
            Label {
                text: qsTr("scope")
                color: OvtStyle.textMuted
            }
            ComboBox {
                popup.palette: OvtStyle.popupPalette
                implicitHeight: OvtStyle.hitHeight(this)
                objectName: "hexScope"
                model: [qsTr("File"), qsTr("Unit"), qsTr("Box")]
                currentIndex: hex.scope
                onActivated: function (index) {
                    hex.scope = index
                }
                Accessible.name: "Scope"
            }
        }

        EmptyState {
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: !hex.hasSource
            text: textFor("hex")
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 0
            visible: hex.hasSource

            TableView {
                id: table

                objectName: "hexTable"
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                reuseItems: true
                focus: true
                activeFocusOnTab: true
                boundsBehavior: Flickable.StopAtBounds
                model: hex
                columnWidthProvider: column => panel.columnWidths[column]
                rowHeightProvider: () => panel.rowHeight
                // The user takes the view over (wheel, drag, flick): a position the panel was still applying is dropped.
                onMovementStarted: panel.pendingRow = -1
                onContentYChanged: panel.followWindow()
                onTopRowChanged: panel.followWindow()
                onBottomRowChanged: panel.followWindow()

                property real anchorOffset: -1

                // F3 / Shift+F3 are panel-local here (§11.4.3 precedence) and window-global (Motion vectors) elsewhere: the
                // table claims them so that the window shortcut does not fire while it has focus.
                Keys.onShortcutOverride: function (event) {
                    if (event.key === Qt.Key_F3)
                        event.accepted = true
                }

                // Panel keys. `B` (Add bookmark) is a window shortcut and is left alone: nothing here accepts it.
                Keys.onPressed: function (event) {
                    if (Keymap.matches("action.hex.binary", event.key, event.modifiers)) {
                        hex.showRibbon = !hex.showRibbon
                        event.accepted = true
                    } else if (event.key === Qt.Key_F3) {
                        event.accepted = (event.modifiers & Qt.ShiftModifier) ? hex.findPrevious() : hex.findNext()
                    }
                }

                delegate: Rectangle {
                    id: cell

                    required property int row
                    required property int column
                    required property string display
                    required property int band
                    required property bool epb
                    required property int highlight
                    required property bool loaded
                    required property bool selected

                    readonly property bool isByte: column >= 1 && column <= 16
                    readonly property bool partial: highlight > 0 && highlight < 255

                    implicitWidth: panel.columnWidths[column]
                    implicitHeight: panel.rowHeight
                    color: !loaded ? Qt.rgba(0.5, 0.5, 0.5, 0.12) : (isByte ? panel.bandColor[band] : "transparent")

                    Rectangle {
                        // The selected field's bits: solid for whole bytes, a lighter fill with a rule for partial ones.
                        visible: cell.isByte && cell.highlight > 0
                        anchors.fill: parent
                        color: Qt.rgba(1, 0.84, 0, cell.partial ? 0.22 : 0.45)

                        Rectangle {
                            visible: cell.partial
                            anchors.bottom: parent.bottom
                            width: parent.width
                            height: 2
                            color: panel.gold
                        }
                    }
                    Rectangle {
                        visible: cell.isByte && cell.selected
                        anchors.fill: parent
                        color: "transparent"
                        border.color: OvtStyle.accent
                        border.width: 1
                    }
                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        x: column === 17 ? 8 : (cell.isByte ? (parent.width - width) / 2 : 4)
                        text: cell.loaded ? cell.display : "··"
                        color: column === 0 || column === 17 ? OvtStyle.textMuted : OvtStyle.text
                        opacity: cell.epb ? 0.45 : 1
                        font.family: "monospace"
                        font.pixelSize: OvtStyle.fontSize
                        font.strikeout: cell.epb
                    }
                    MouseArea {
                        anchors.fill: parent
                        enabled: cell.isByte
                        acceptedButtons: Qt.LeftButton
                        onPressed: function (mouse) {
                            table.forceActiveFocus()
                            const offset = hex.offsetOfRow(cell.row) + cell.column - 1
                            if (mouse.modifiers & Qt.ShiftModifier && table.anchorOffset >= 0) {
                                hex.selectByteRange(table.anchorOffset, offset)
                            } else {
                                table.anchorOffset = offset
                                hex.selectByteRange(offset, offset)
                            }
                        }
                        onPositionChanged: function (mouse) {
                            if (!pressed)
                                return
                            const p = mapToItem(table.contentItem, mouse.x, mouse.y)
                            const hit = table.cellAtPosition(p.x, p.y, true)
                            if (hit.y >= 0 && hit.x >= 1 && hit.x <= 16 && table.anchorOffset >= 0)
                                hex.selectByteRange(table.anchorOffset, hex.offsetOfRow(hit.y) + hit.x - 1)
                        }
                    }
                }
            }

            ScrollBar {
                id: vbar

                objectName: "hexScrollBar"
                Layout.fillHeight: true
                orientation: Qt.Vertical
                policy: ScrollBar.AlwaysOn
                // Maps the whole file, not the table's window: position 0..1-size is the view row of the top line.
                size: Math.min(1, panel.visibleRows / Math.max(1, hex.totalRows))
                onPositionChanged: {
                    if (pressed)
                        panel.scrollToViewRow(Math.round(position * hex.totalRows))
                }

                Binding {
                    target: vbar
                    property: "position"
                    value: panel.topViewRow / Math.max(1, hex.totalRows)
                    when: !vbar.pressed
                }
            }
        }

        BitRibbon {
            Layout.fillWidth: true
            visible: hex.hasSource && hex.showRibbon
            bytes: hex.ribbon
            fieldName: hex.ribbonField
        }
    }

    // Copy as JSON (Ctrl+Shift+C, WI-2.488c): the unit that holds the selection, plus the selected byte range with its
    // bytes as hex.
    function copyJson() {
        if (!hex.hasSource)
            return false
        const projection = {"selection": Selection.asMap(), "file_size": hex.fileSize}
        if (Selection.byteLength > 0) {
            projection.range = {"offset": Selection.byteOffset, "length": Selection.byteLength,
                                "hex": hex.copyHex(Selection.byteOffset, Selection.byteLength)}
        }
        return CopyAsJson.copyRecord(panelId, streamIndex ? streamIndex.unitJson(Selection.unitIndex) : "", projection)
    }
}
