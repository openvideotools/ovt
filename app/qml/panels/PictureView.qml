// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The picture area of the Picture panel (chapter 11 §11.3.2; WI-1.405, WI-1.456): the PictureHost item over the
// whole canvas, drawing with the ViewState of the panel's PictureController, with the §11.8 empty-state sentence
// while nothing is decoded and the renderer's error when it has one. Only part of the module where PictureHost exists
// (app/CMakeLists.txt); PicturePanel.qml loads it by URL.
//
// NATIVE mode (WI-1.463, §11.2.1): the NativeSurfaceHost below puts a child window over the PictureHost while HDR
// output is requested (HdrView.hdrOutput: View ▸ HDR output, Ctrl+H, the toolbar and HDR panel toggles) on an
// HDR-capable display, and hides it while a popup is open over the picture (§11.5.5 item 3). The host follows it.
//
// HDR monitor window (WI-1.463b, `monitor`): the PictureHost follows the main window's host (HdrMonitor.source), and
// the NATIVE host takes the monitor window's own request (HdrMonitor.hdrOutput, its Ctrl+H) and display description
// (HdrMonitor.caps), so each window switches to NATIVE on its own. A main-window view registers its host as the source.
//
// Decode feed (WI-1.468): in the main window a PictureDecodeFeed decodes the frame the controller asks for
// (frameWanted) from the active file and sets it on the host; meanwhile the §11.3.2 loading state dims the picture
// under a spinner, and a failed decode keeps the last picture under a red message. The ToneMapBadge (FR-HDR-007) shows
// while the host outputs SDR for HDR input.

import QtQuick
import QtQuick.Controls
import OvtStudio

Item {
    id: view

    // Set by PicturePanel when loaded; null leaves the host on its defaults (fit, YUV).
    property PictureController controller: null
    // The panel's CompareController (WI-2.486); null leaves the host on Single.
    property CompareController compare: null
    readonly property alias host: host
    // True in the HDR monitor window (set by PicturePanel when loaded).
    property bool monitor: false
    // Extra room above and right of the tone-map badge: the Android player's bars (PicturePanel.badgeTopMargin).
    property real badgeTopMargin: 0
    property real badgeRightMargin: 0
    readonly property var displayCaps: view.monitor ? HdrMonitor.caps : DisplayCaps
    // Dual view slot B (see the header): set by DualViewPanel before the first frame.
    property bool secondary: false
    property var overlayModes: view.monitor ? null : OverlayModes
    property var overlayStore: AnalysisHost.store
    property int overlayFrame: Selection.frameDecodeIndex
    property string fileId: ""
    readonly property string background: String((Settings.revision, Settings.value("picture", "background", "black")))
    readonly property bool ownsOverride: !view.monitor && !view.secondary
    // An override belongs to the file it was set for: another active file clears it (WI-1.472a).
    property string activeFile: Project.activeFile
    onActiveFileChanged: {
        if (view.ownsOverride)
            HdrView.clearColorOverride()
    }

    // #1784: an opaque backing in the picture's background colour under the host. The Qt window has an alpha channel
    // (Android: the HDR sibling below it shows through alpha 0), so wherever the item draws nothing (before its first
    // frame, a missed composite, a render error) the area would show what lies below, on an SDR Android display the
    // sibling's WI-0.052 test pattern. The NATIVE hole (above the host, blending off) still writes alpha 0 over it.
    Rectangle {
        objectName: "pictureBacking"
        anchors.fill: host
        color: host.backgroundColor
    }

    PictureHost {
        id: host

        objectName: "pictureHost"
        anchors.fill: parent
        // zoom 0 is the host's own fit rule, which the controller mirrors (PictureController::refit()).
        zoom: view.controller && !view.controller.fit ? view.controller.zoom : 0
        panX: view.controller ? view.controller.panX : 0
        panY: view.controller ? view.controller.panY : 0
        planeMode: view.controller ? view.controller.planeMode : 0
        showCropped: view.controller ? view.controller.showCropped : true
        // Spec rc126 (#1505): FR-GUI-025 (WI-1.472b): Preferences > Picture > Picture background, independent of the theme. 18 % grey is
        // linear 0.18 of SDR white (sRGB 118); the renderer converts it for HDR outputs.
        backgroundColor: view.background === "grey18" ? "#767676" : "#000000"
        backgroundCheckerboard: view.background === "checkerboard"
        // The pinned probe and the selection rectangle (the one being dragged, else the committed one) are drawn by
        // the renderer's overlay passes (chapter 10 §10.5.6 pass 12, WI-2.436, issue #650).
        probe: view.controller && view.controller.hasPicture ? view.controller.probe : Qt.point(-1, -1)
        selectionRect: !view.controller ? Qt.rect(0, 0, 0, 0)
                       : (view.controller.dragRect.width > 0 ? view.controller.dragRect : view.controller.selectionRect)
        // The HDR fields of the ViewState come from the HDR panel's Display tab (WI-1.462).
        toneMap: HdrView.toneMap
        gamutMap: HdrView.gamutMap
        clipNits: HdrView.clipNits
        targetPeakOverride: HdrView.targetPeakOverride
        falseColor: HdrView.falseColor
        gamutClipOverlay: HdrView.gamutClipOverlay
        dither: HdrView.dither
        // The colour override (FR-HDR-005, WI-1.472a) applies to the main window's picture only: the HDR monitor
        // window shows that overridden picture through `follow`, and dual view's slot B keeps its file's colours.
        matrixOverride: view.ownsOverride ? HdrView.matrixOverride : -1
        rangeOverride: view.ownsOverride ? HdrView.rangeOverride : -1
        primariesOverride: view.ownsOverride ? HdrView.primariesOverride : -1
        transferOverride: view.ownsOverride ? HdrView.transferOverride : -1
        nativeHost: nativeHost
        // The active overlay mode and the frame's FrameAnalysis (WI-2.481b).
        overlaySource: overlayFeed

        compareKind: view.compare ? view.compare.kind : 0
        splitAxis: view.compare ? view.compare.splitAxis : 0
        splitPosition: view.compare ? view.compare.splitPosition : 0.5
        overlayAlpha: view.compare ? view.compare.overlayAlpha : 0.5
        diffGain: view.compare ? view.compare.diffGain : 1
        diffFalseColour: view.compare ? view.compare.diffFalseColour : false
        flickerPeriodMs: view.compare ? view.compare.flickerPeriodMs : 500

        onPictureChanged: view.pushPicture()
        // The Display Capabilities panel and the status bar show the encoding in use ("Srgb8" while EMBEDDED).
        onOutputEncodingChanged: {
            if (!view.secondary)
                view.displayCaps.outputEncoding = host.outputEncoding
        }
    }

    // WI-A.454 (§11.5.5 item 2): on Android the NATIVE picture is the HDR sibling below the Qt window, so while the
    // renderer presents to it the picture area becomes a transparent hole: drawn with blending off, this writes alpha 0
    // over the item and everything under it (Qt's window is a non-opaque TextureView). Only while nativeActive: a
    // failed or withdrawn NATIVE target shows the EMBEDDED picture, never a black hole (the sibling may be undrawn).
    // Declared right after the host, so every item declared later (badges, read-outs) stays above it, and popups too.
    ShaderEffect {
        objectName: "nativeHole"
        anchors.fill: host
        // #1986: off as soon as the host withdraws NATIVE (a popup, HDR output off), in the same frame as the request,
        // not one or more frames later when the renderer's stats arrive: the sibling is going away meanwhile.
        visible: Platform.isAndroid && host.nativeActive && nativeHost.native
        blending: false
        fragmentShader: "qrc:/qt/qml/OvtStudio/shaders/alpha_hole.frag.qsb"
    }

    // Follows OverlayModes, the analysis store and the frame on screen; asks for the analysis when a mode needs it.
    PictureOverlayFeed {
        id: overlayFeed

        modes: view.overlayModes
        store: view.overlayStore
        frameDecodeIndex: view.overlayFrame
    }

    // The monitor's host shows the main window's picture (WI-1.463b).
    Binding {
        target: host
        property: "follow"
        value: HdrMonitor.source
        when: view.monitor
    }

    // The main window's decoded pictures (WI-1.468); the monitor follows them and has no feed of its own.
    PictureDecodeFeed {
        id: feed

        objectName: view.secondary ? "pictureDecodeFeedB" : "pictureDecodeFeed"  // Dual view's slot B has its own
        controller: view.monitor ? null : view.controller
        sessions: view.monitor || !view.controller ? null : StreamSessions
        fileId: view.fileId
        jobs: JobsModel
        host: host
        // Playback counts the pictures that reach the main window's panel (WI-1.470).
        onShown: (displayIndex) => {
            if (!view.monitor && !view.secondary && view.fileId === "")
                Playback.framePresented(displayIndex)
        }
    }
    readonly property alias feed: feed

    // Slot B decoded from B's own file (WI-2.486c). The main window only: the monitor and Dual view's slot B have
    // no compare slot of their own.
    CompareFeedB {
        id: compareFeedB

        objectName: "compareFeedB"
        compare: view.monitor || view.secondary ? null : view.compare
        sessions: StreamSessions
        jobs: JobsModel
        playback: Playback
        host: host
    }
    readonly property alias compareFeedB: compareFeedB

    // §11.3.2 (playing): B is behind A. Slot B holds B's newest finished frame and says so.
    Label {
        id: compareNotInStepB

        objectName: "compareNotInStepB"
        anchors {
            horizontalCenter: parent.horizontalCenter
            // Above the "B: decoding…" line when both show, so that neither covers the other.
            bottom: compareDecodingB.visible ? compareDecodingB.top : parent.bottom
            bottomMargin: OvtStyle.spacing
        }
        visible: view.compare && view.compare.kind !== 0 && !view.monitor && !view.secondary && compareFeedB.lagging
        text: qsTr("B not in step (frame %1)").arg(compareFeedB.heldFrame)
        color: "#FB8C00"
        z: 5
    }

    // §11.3.2: B's frame of the pair is being decoded (the slot shows no B until it is exact), or B failed.
    Label {
        id: compareDecodingB

        objectName: "compareDecodingB"
        anchors { horizontalCenter: parent.horizontalCenter; bottom: parent.bottom; bottomMargin: OvtStyle.spacing }
        visible: view.compare && view.compare.kind !== 0 && !view.monitor && !view.secondary &&
                 (compareFeedB.decodingFrame >= 0 || compareFeedB.error !== "")
        text: compareFeedB.error !== "" ? qsTr("B: %1").arg(compareFeedB.error)
                                        : qsTr("B: decoding frame %1…").arg(compareFeedB.decodingFrame)
        color: "#FB8C00"
        z: 5
    }

    NativeSurfaceHost {
        id: nativeHost

        item: host
        overlay: view.Overlay.overlay
        requested: view.secondary ? false : (view.monitor ? HdrMonitor.hdrOutput : HdrView.hdrOutput)
        hdrCapable: view.displayCaps.hdrCapable
        headroom: view.displayCaps.headroom
        encoding: HdrView.macEncoding
    }

    // The controller asks, the host does: snapshot A into slot B, swap, clear.
    Connections {
        target: view.compare
        ignoreUnknownSignals: true

        function onSnapshotRequested() { view.compare.snapshotTaken(host.snapshotAsB()) }
        function onSwapRequested() {
            host.swapAB()
            HdrView.clearColorOverride()  // the new A is another picture (WI-1.472a)
        }
        function onBChanged() {
            if (view.compare.bSource === "none")
                host.clearB()
        }
    }

    function pushPicture() {
        if (view.controller)
            view.controller.setPicture(host.pictureWidth, host.pictureHeight, host.crop)
    }

    onControllerChanged: pushPicture()

    // Main-window hosts are what the HDR monitor window follows. Later than onCompleted: PicturePanel sets `monitor`
    // in the Loader's onLoaded.
    // The same host is what File ▸ Export ▸ Frame as PNG exports (WI-2.488).
    function syncMonitorSource() {
        if (view.secondary)
            return
        if (view.monitor) {
            HdrMonitor.unregisterSource(host)
            if (ExportActions.pictureHost === host)
                ExportActions.pictureHost = null
        } else {
            HdrMonitor.registerSource(host)
            ExportActions.pictureHost = host
        }
    }
    onMonitorChanged: syncMonitorSource()
    Component.onCompleted: Qt.callLater(view.syncMonitorSource)
    Component.onDestruction: {
        HdrMonitor.unregisterSource(host)
        if (ExportActions.pictureHost === host)
            ExportActions.pictureHost = null
    }

    EmptyState {
        id: emptyState

        objectName: "pictureEmptyState"
        anchors.fill: parent
        // §10.2.7: the error state only when no surface could be created, so nothing is drawn (#1501).
        visible: !host.hasPicture || host.errorState !== ""
        text: view.pictureMessage(host.errorState, feed.error, feed.unavailable)
    }

    // The empty Picture panel's one message, first non-empty wins: the host's error state (no surface, §10.2.7), then
    // the decode error, then why the file can give no picture (#1771, instead of "Decoding first frame…" for good),
    // then the loading text.
    function pictureMessage(hostError, decodeError, unavailable) {
        if (hostError !== "")
            return hostError
        if (decodeError !== "")
            return decodeError
        if (unavailable !== "")
            return unavailable
        return emptyState.textFor("picture")
    }

    // §11.3.2 "Errors" (#1501): a renderer error beside a picture that still renders (an overlay pass, a failed NATIVE
    // switch) is the red one-line badge below, never text over the picture. Every renderer error, the error state's
    // too, makes one Diagnostics entry per message. The monitor window shows the main window's picture, whose view
    // reports it already.
    property string reportedRenderError: ""
    // Text on OvtStyle.error: white on the light theme's #b3261e (6.5:1), black on the dark theme's #ff8a80 (9.2:1;
    // white would be 2.3:1), for the §11.6 4.5:1 check.
    readonly property color onErrorText: OvtStyle.dark ? "#000000" : "#ffffff"
    function reportRenderError() {
        const shown = host.renderError !== "" ? host.renderError : host.errorState
        if (shown === "" || shown === view.reportedRenderError || view.monitor)
            return
        view.reportedRenderError = shown
        DiagnosticsModel.addGui(host.renderErrorSeverity, host.renderErrorCode, host.renderErrorMessage)
    }
    // Android (WI-A.454 part b1): a NATIVE start that went back to EMBEDDED for a Warning (RND-0050, a refused HDR
    // dataspace; RND-0051, no 10-bit window config) makes one Diagnostics row and no badge (§11.7, #1533). The monitor window adds nothing, as above.
    property string reportedFallbackWarning: ""
    function reportFallbackWarning() {
        const code = host.nativeFallbackWarningCode
        const id = code + ":" + host.nativeFallbackWarningId
        if (code === "" || id === view.reportedFallbackWarning || view.monitor)
            return
        view.reportedFallbackWarning = id
        DiagnosticsModel.addGui(1, code, host.nativeFallbackWarningMessage)
    }
    // Spec rc126 (#1530): an overlay pass group or the measurements this renderer cannot run. No badge: one Warning
    // RND-0080 entry per newly unavailable group (once per surface), and the dependent modes and Legend entries read
    // "n/a (renderer)". The monitor window adds nothing, as above.
    property int reportedPasses: 0
    property bool reportedMeasurements: false
    function reportRendererCaps() {
        if (view.monitor)
            return
        const passes = host.rendererUnavailablePasses
        for (let i = 0; i < 6; ++i) {
            const passBit = 1 << i
            if ((passes & passBit) !== 0 && (view.reportedPasses & passBit) === 0) {
                const text = host.overlayPassMessage(passBit)
                DiagnosticsModel.addGui(1, "RND-0080", text.substring("RND-0080 ".length))
            }
        }
        view.reportedPasses = view.reportedPasses | passes
        if (!host.measurementsAvailable && !view.reportedMeasurements) {
            view.reportedMeasurements = true
            DiagnosticsModel.addGui(1, "RND-0080", host.measurementsMessage.substring("RND-0080 ".length))
        }
        if (view.ownsOverride)
            OverlayModes.setRendererCaps(passes, host.measurementsAvailable)
    }
    Connections {
        target: host

        function onStatsChanged() {
            view.reportRenderError()
            view.reportRendererCaps()
            view.reportFallbackWarning()
        }

        // A NATIVE start went back to EMBEDDED: on Android the renderer may have turned HDR off for the process
        // (RND-0050, §10.4.3), so View ▸ HDR output and the Display panel follow display_probe() again. Android only:
        // no other platform's renderer changes the caps.
        function onNativeFellBack() {
            if (Platform.isAndroid)
                view.displayCaps.reprobe()
        }
    }

    // §11.3.2 loading: the previous picture dimmed under a spinner, after a short delay so that stepping through
    // frames that decode quickly does not flicker.
    property bool loadingShown: false
    Timer {
        interval: 150
        running: feed.loading
        onTriggered: view.loadingShown = true
    }
    Connections {
        target: feed

        function onLoadingChanged() {
            if (!feed.loading)
                view.loadingShown = false
        }
    }
    Rectangle {
        objectName: "pictureLoading"
        anchors.fill: parent
        visible: view.loadingShown
        color: Qt.rgba(0, 0, 0, 0.4)

        BusyIndicator {
            anchors.centerIn: parent
            running: parent.visible
        }
    }

    // §11.3.2 error: the last decoded picture stays; the message says why the frame did not decode.
    Rectangle {
        id: decodeError

        objectName: "pictureDecodeError"
        anchors.left: parent.left
        anchors.bottom: parent.bottom
        anchors.margins: OvtStyle.spacing
        visible: feed.error !== "" && host.hasPicture
        width: Math.min(errorLabel.implicitWidth + OvtStyle.spacing * 2, parent.width - OvtStyle.spacing * 2)
        height: errorLabel.implicitHeight + OvtStyle.spacing
        radius: OvtStyle.radius
        color: OvtStyle.error

        Label {
            id: errorLabel

            anchors.fill: parent
            anchors.leftMargin: OvtStyle.spacing
            anchors.rightMargin: OvtStyle.spacing
            verticalAlignment: Text.AlignVCenter
            text: feed.error
            color: view.onErrorText
            elide: Text.ElideRight
        }
    }

    Rectangle {
        objectName: "pictureRenderError"
        anchors.left: parent.left
        // Stacked above the decode-error badge and above the compare mode's centred "B: decoding…" and "B not in step"
        // lines, whichever is shown, so that neither covers the other.
        anchors.bottom: decodeError.visible ? decodeError.top
                        : (compareNotInStepB.visible ? compareNotInStepB.top
                           : (compareDecodingB.visible ? compareDecodingB.top : parent.bottom))
        anchors.margins: OvtStyle.spacing
        visible: host.renderError !== "" && host.hasPicture
        width: Math.min(renderErrorRow.implicitWidth + OvtStyle.spacing * 2, parent.width - OvtStyle.spacing * 2)
        height: renderErrorRow.implicitHeight + OvtStyle.spacing
        radius: OvtStyle.radius
        color: OvtStyle.error

        Row {
            id: renderErrorRow

            anchors.left: parent.left
            anchors.leftMargin: OvtStyle.spacing
            anchors.verticalCenter: parent.verticalCenter
            spacing: OvtStyle.spacing

            Label {
                objectName: "pictureRenderErrorText"
                anchors.verticalCenter: parent.verticalCenter
                width: Math.min(implicitWidth,
                                view.width - OvtStyle.spacing * 5 - detailsLink.implicitWidth - renderErrorRow.spacing)
                text: host.renderError
                color: view.onErrorText
                elide: Text.ElideRight
                maximumLineCount: 1
            }
            Label {
                id: detailsLink

                objectName: "pictureRenderErrorDetails"
                anchors.verticalCenter: parent.verticalCenter
                text: "<a href=\"diagnostics\">" + qsTr("Details") + "</a>"
                textFormat: Text.StyledText
                linkColor: view.onErrorText
                color: view.onErrorText
                onLinkActivated: DockModel.openPanel("diagnostics")
                Accessible.role: Accessible.Link
                Accessible.name: qsTr("Details")
            }
        }
    }

    // FR-HDR-005: an overridden picture says so, in both windows (WI-1.472a).
    ColorOverrideBadge {
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.margins: OvtStyle.spacing
        overridden: host.colorOverridden
        fields: HdrView.colorOverrideText
        dolbyVision: host.fileColor.hasDolbyVision === true
    }

    // FR-HDR-007: SDR output of HDR input says so, with the function and the mapping.
    ToneMapBadge {
        anchors.top: parent.top
        anchors.right: parent.right
        anchors.margins: OvtStyle.spacing
        anchors.topMargin: OvtStyle.spacing + view.badgeTopMargin
        anchors.rightMargin: OvtStyle.spacing + view.badgeRightMargin
        transfer: host.pictureTransfer
        encoding: host.outputEncoding
        toneMap: HdrView.toneMap
        targetPeakOverride: HdrView.targetPeakOverride
        clipNits: HdrView.clipNits
    }
}
