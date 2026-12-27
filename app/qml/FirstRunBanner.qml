// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// First-run banners (chapter 11 §11.8, WI-1.464): the privacy notice on the first start of a profile, and on Android
// the note about file access and the cache location. Each is dismissible and stays dismissed: the choice is stored in
// settings.json under "privacy" (`first_run_banner_dismissed`, `android_banner_dismissed`), so a banner is shown
// until the user dismisses it once. Platform.isFirstRun (a fresh profile) is only used by tests.

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import OvtStudio

// On a small screen (a phone in landscape, #1616) the banners must not take the panels' height: the shell gives them a
// `maximumHeight`, and what does not fit scrolls inside this item. The first banner shown (the privacy notice when
// it shows) always fits whole, so it stays readable and its Dismiss button reachable.
Item {
    id: banners

    objectName: "firstRunBanners"
    // For tests: the banners show regardless of Platform.isFirstRun.
    property bool forceShow: false
    readonly property bool active: forceShow || !dismissed("first_run_banner_dismissed")
    // Whether the Android banner applies; tests set it to lay out the phone shell on the desktop.
    property bool androidPlatform: Platform.isAndroid
    // The most height the banners take; the rest scrolls. Never less than the first banner shown.
    property real maximumHeight: Infinity

    // Which banners show. The root hides itself when none does, so the parent layout drops it at once and the
    // dock workspace reflows to the full height (a visible but empty layout kept its old height until a relayout).
    readonly property bool privacyShown: active && !dismissed("first_run_banner_dismissed")
    readonly property bool androidShown: androidPlatform && !dismissed("android_banner_dismissed")
    visible: privacyShown || androidShown

    readonly property real firstBannerHeight: privacyShown ? privacyBanner.implicitHeight
                                                           : androidShown ? androidBanner.implicitHeight : 0
    // True while some banner is (partly) scrolled out of view.
    readonly property bool scrolls: column.implicitHeight > height + 0.5
    readonly property alias flickable: flick

    implicitWidth: column.implicitWidth
    implicitHeight: Math.min(column.implicitHeight, Math.max(maximumHeight, firstBannerHeight))

    // Reads the stored choice; the revision read makes bindings re-evaluate when a value is written.
    function dismissed(key) {
        return Settings.revision >= 0 && Settings.value("privacy", key, false) === true
    }

    component Banner: Pane {
        id: banner

        property alias text: label.text
        property alias dismissName: dismiss.objectName
        // The settings.json key under "privacy" that remembers the dismissal.
        required property string settingKey

        Layout.fillWidth: true
        padding: OvtStyle.spacing
        background: Rectangle {
            color: OvtStyle.panel
            border.color: OvtStyle.border
        }
        Accessible.role: Accessible.AlertMessage
        Accessible.name: label.text

        RowLayout {
            anchors.fill: parent
            spacing: OvtStyle.spacing * 2

            Label {
                id: label

                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: OvtStyle.text
            }
            Button {
                id: dismiss

                text: qsTr("Dismiss")
                // 25 dp tall on the Pixel Fold before (WI-A.453b): a touch target like every other button.
                implicitHeight: OvtStyle.hitHeight(this)
                implicitWidth: OvtStyle.hitWidth(this)
                onClicked: Settings.setValue("privacy", banner.settingKey, true)
            }
        }
    }

    Flickable {
        id: flick

        anchors.fill: parent
        clip: banners.scrolls
        interactive: banners.scrolls
        boundsBehavior: Flickable.StopAtBounds
        flickableDirection: Flickable.VerticalFlick
        contentWidth: width
        contentHeight: column.implicitHeight
        ScrollBar.vertical: ScrollBar {
            id: scrollBar

            objectName: "firstRunBannersScrollBar"
            policy: banners.scrolls ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
        }

        ColumnLayout {
            id: column

            // The scroll bar gets its own strip, so it covers no Dismiss button.
            width: flick.width - (banners.scrolls ? scrollBar.width : 0)
            spacing: 0

            Banner {
                id: privacyBanner

                objectName: "privacyBanner"
                dismissName: "privacyBannerDismiss"
                settingKey: "first_run_banner_dismissed"
                visible: banners.privacyShown
                text: qsTr("%1 sends no data anywhere: no telemetry, no crash reporter.").arg(Qt.application.displayName)
            }

            Banner {
                id: androidBanner

                objectName: "androidBanner"
                dismissName: "androidBannerDismiss"
                settingKey: "android_banner_dismissed"
                visible: banners.androidShown
                text: qsTr("Files are opened through the Android file picker (Storage Access Framework), and the analysis cache lives in the app's private storage; clear it from Preferences or Android's app settings.")
            }
        }
    }
}
