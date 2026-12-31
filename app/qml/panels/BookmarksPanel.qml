// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Bookmarks & Comments panel (chapter 11 §11.3.17, WI-2.487): the Bookmarks list (colour dot, name, decode index)
// and the Comments list (anchor kind, excerpt, author, date) with Add bookmark (B), Add comment (Shift+B, inline
// editor), Export JSON / CSV and Import. A click navigates through Selection; rename is inline (double-click);
// right-click deletes or changes the colour. All data lives in the Bookmarks model and the project.

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtCore
import OvtStudio

Item {
    id: panel

    objectName: "bookmarksPanel"
    // Set by the dock workspace when it creates the panel item (it passes {"panelId": id}).
    property string panelId: "bookmarks"
    implicitHeight: 260
    Accessible.name: "Bookmarks and comments"

    readonly property var colors: ["#e5484d", "#f5a623", "#46a758", "#3e9bff", "#a07cf0", "#e54d9e"]

    function openCommentEditor() {
        commentEditor.visible = true
        commentText.forceActiveFocus()
    }

    Connections {
        target: Bookmarks
        function onCommentRequested() {
            panel.openCommentEditor()
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: OvtStyle.spacing

        RowLayout {
            Layout.fillWidth: true
            Button {
                implicitHeight: OvtStyle.hitHeight(this)
                implicitWidth: OvtStyle.hitWidth(this)
                objectName: "addBookmarkButton"
                text: qsTr("Add bookmark")
                onClicked: Bookmarks.addBookmark()
            }
            Button {
                implicitHeight: OvtStyle.hitHeight(this)
                implicitWidth: OvtStyle.hitWidth(this)
                objectName: "addCommentButton"
                text: qsTr("Add comment")
                onClicked: panel.openCommentEditor()
            }
            Item { Layout.fillWidth: true }
            Button { implicitHeight: OvtStyle.hitHeight(this); implicitWidth: OvtStyle.hitWidth(this); text: qsTr("Export JSON"); onClicked: pathPopup.openFor("json") }
            Button { implicitHeight: OvtStyle.hitHeight(this); implicitWidth: OvtStyle.hitWidth(this); text: qsTr("Export CSV"); onClicked: pathPopup.openFor("csv") }
            Button { implicitHeight: OvtStyle.hitHeight(this); implicitWidth: OvtStyle.hitWidth(this); text: qsTr("Import"); onClicked: pathPopup.openFor("import") }
        }

        RowLayout {
            id: commentEditor

            objectName: "commentEditor"
            visible: false
            Layout.fillWidth: true
            TextField {
                id: commentText

                implicitHeight: OvtStyle.hitHeight(this)
                objectName: "commentText"
                Layout.fillWidth: true
                placeholderText: qsTr("Comment on the current selection")
                Accessible.name: "Comment text"
                onAccepted: save.clicked()
                Keys.onEscapePressed: commentEditor.visible = false
            }
            Button {
                id: save

                implicitHeight: OvtStyle.hitHeight(this)
                implicitWidth: OvtStyle.hitWidth(this)
                text: qsTr("Save")
                onClicked: {
                    if (Bookmarks.addComment(commentText.text) !== "") {
                        commentText.clear()
                        commentEditor.visible = false
                    }
                }
            }
        }

        Label { text: qsTr("Bookmarks"); font.bold: true; color: OvtStyle.text }
        ListView {
            id: bookmarkList

            objectName: "bookmarkList"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: Bookmarks.bookmarks
            Accessible.name: "Bookmarks"
            keyNavigationEnabled: true
            activeFocusOnTab: true

            delegate: ItemDelegate {
                id: row

                implicitHeight: OvtStyle.hitHeight(this)
                implicitWidth: OvtStyle.hitWidth(this)
                required property int index
                required property string id
                required property string name
                required property string color
                required property int decodeIndex

                width: bookmarkList.width
                height: 28
                objectName: "bookmarkRow"
                onClicked: {
                    bookmarkList.currentIndex = index
                    bookmarkList.forceActiveFocus()
                    Bookmarks.goToBookmark(id)
                }
                onDoubleClicked: nameEdit.visible = true
                ContextMenuArea {
                    onRequested: (x, y) => menu.popup()
                }

                contentItem: RowLayout {
                    spacing: OvtStyle.spacing
                    Rectangle { width: 10; height: 10; radius: 5; color: row.color }
                    Label {
                        text: row.name
                        color: OvtStyle.text
                        elide: Text.ElideRight
                        Layout.fillWidth: true
                        visible: !nameEdit.visible
                    }
                    TextField {
                        id: nameEdit

                        implicitHeight: OvtStyle.hitHeight(this)
                        visible: false
                        text: row.name
                        Layout.fillWidth: true
                        onAccepted: {
                            Bookmarks.renameBookmark(row.id, text)
                            visible = false
                        }
                        Keys.onEscapePressed: visible = false
                    }
                    Label { text: "#" + row.decodeIndex; color: OvtStyle.textMuted }
                }

                Menu {
                    id: menu

                    palette: OvtStyle.popupPalette

                    MenuItem { text: qsTr("Delete"); onTriggered: Bookmarks.removeBookmark(row.id) }
                    MenuItem { text: qsTr("Move up"); enabled: row.index > 0; onTriggered: Bookmarks.moveBookmark(row.index, row.index - 1) }
                    MenuItem {
                        text: qsTr("Move down")
                        enabled: row.index < bookmarkList.count - 1
                        onTriggered: Bookmarks.moveBookmark(row.index, row.index + 1)
                    }
                    Menu {
                        palette: OvtStyle.popupPalette
                        title: qsTr("Change colour")
                        Repeater {
                            model: panel.colors
                            MenuItem {
                                required property string modelData

                                text: modelData
                                onTriggered: Bookmarks.setBookmarkColor(row.id, modelData)
                            }
                        }
                    }
                }
            }
            Label {
                anchors.centerIn: parent
                visible: bookmarkList.count === 0
                text: qsTr("Press B to bookmark the current frame.")
                color: OvtStyle.textMuted
            }
        }

        Label { text: qsTr("Comments"); font.bold: true; color: OvtStyle.text }
        ListView {
            id: commentList

            objectName: "commentList"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: Bookmarks.comments
            Accessible.name: "Comments"
            keyNavigationEnabled: true
            activeFocusOnTab: true

            delegate: ItemDelegate {
                id: crow

                required property int index

                implicitHeight: OvtStyle.hitHeight(this)
                implicitWidth: OvtStyle.hitWidth(this)
                required property string id
                required property string name
                required property string anchorKind
                required property string author
                required property string created

                width: commentList.width
                height: 28
                objectName: "commentRow"
                onClicked: {
                    commentList.currentIndex = index
                    commentList.forceActiveFocus()
                    Bookmarks.goToComment(id)
                }
                ContextMenuArea {
                    onRequested: (x, y) => cmenu.popup()
                }

                contentItem: RowLayout {
                    spacing: OvtStyle.spacing
                    Label { text: crow.anchorKind; color: OvtStyle.textMuted; Layout.preferredWidth: 48 }
                    Label { text: crow.name; color: OvtStyle.text; elide: Text.ElideRight; Layout.fillWidth: true }
                    Label { text: crow.author; color: OvtStyle.textMuted }
                    Label { text: crow.created.substring(0, 10); color: OvtStyle.textMuted }
                }

                Menu {
                    id: cmenu

                    palette: OvtStyle.popupPalette

                    MenuItem { text: qsTr("Delete"); onTriggered: Bookmarks.removeComment(crow.id) }
                }
            }
            Label {
                anchors.centerIn: parent
                visible: commentList.count === 0
                text: qsTr("Press Shift+B to comment on the current selection.")
                color: OvtStyle.textMuted
            }
        }
    }

    // Export and Import ask for a path in a field, as the Diagnostics panel's Save does: no QtQuick.Dialogs needed.
    Popup {
        id: pathPopup

        palette: OvtStyle.popupPalette

        // "json", "csv" or "import".
        property string mode: "json"

        function openFor(kind) {
            mode = kind
            result.text = ""
            if (path.text === "") {
                const dir = StandardPaths.writableLocation(StandardPaths.DocumentsLocation).toString()
                path.text = decodeURIComponent(dir.replace(/^file:\/\//, "")) + "/ovt-bookmarks.json"
            }
            open()
        }

        objectName: "pathPopup"
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(480, parent.width - 2 * OvtStyle.spacing)
        modal: true
        padding: OvtStyle.spacing

        ColumnLayout {
            anchors.fill: parent
            spacing: OvtStyle.spacing

            Label {
                text: pathPopup.mode === "import" ? qsTr("Import bookmarks and comments from") : qsTr("Export to")
                color: OvtStyle.text
            }
            TextField {
                id: path

                implicitHeight: OvtStyle.hitHeight(this)
                objectName: "pathField"
                Layout.fillWidth: true
                Accessible.name: "File path"
                onAccepted: go.clicked()
            }
            Label {
                id: result

                objectName: "pathResult"
                visible: text !== ""
                color: OvtStyle.textMuted
                Layout.fillWidth: true
                wrapMode: Text.Wrap
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                Button { implicitHeight: OvtStyle.hitHeight(this); implicitWidth: OvtStyle.hitWidth(this); text: qsTr("Close"); onClicked: pathPopup.close() }
                Button {
                    id: go

                    implicitHeight: OvtStyle.hitHeight(this)
                    implicitWidth: OvtStyle.hitWidth(this)
                    text: pathPopup.mode === "import" ? qsTr("Import") : qsTr("Export")
                    onClicked: {
                        if (pathPopup.mode === "import") {
                            const n = Bookmarks.importJson(path.text)
                            result.text = n < 0 ? qsTr("Could not read the file.") : qsTr("%1 entries imported.").arg(n)
                        } else {
                            const ok = pathPopup.mode === "json" ? Bookmarks.exportJson(path.text) : Bookmarks.exportCsv(path.text)
                            result.text = ok ? qsTr("Saved.") : qsTr("Could not write the file.")
                        }
                    }
                }
            }
        }
    }

    // Copy as JSON (Ctrl+Shift+C, WI-2.488c): the row of the list that has the focus (the current row: clicked or
    // reached with the keys, else the first) as the project file stores it (ovtproj.schema.json); the bookmark list
    // unless the comment list has the focus or there are no bookmarks.
    function copyJson() {
        const comments = commentList.activeFocus || bookmarkList.count === 0
        const list = comments ? commentList : bookmarkList
        return CopyAsJson.copyRecord(panelId, Bookmarks.itemJson(!comments, Math.max(0, list.currentIndex)))
    }
}
