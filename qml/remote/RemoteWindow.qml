pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ApplicationWindow {
    id: remoteWindow
    required property QtObject bridge
    title: qsTr("Kivovik · %1").arg(bridge.peerName)
    flags: Qt.Window | Qt.CustomizeWindowHint | Qt.WindowMinMaxButtonsHint | Qt.WindowCloseButtonHint
    transientParent: null
    width: 1120
    height: 720
    minimumWidth: 580
    minimumHeight: 360
    property bool sessionShown: false
    property bool detailsOpen: false
    readonly property bool recovering: bridge.recoveryStage.length > 0
    readonly property bool controlCenterVisible: controlCenter.chainVisible || sessionActions.menuOpen || virtualDialog.active

    readonly property bool fullScreen: visibility === Window.FullScreen
    property bool released: false
    property bool switching: false
    property bool resuming: false
    property int lastVisibility: Window.Hidden
    property int minimizedFrom: Window.Hidden
    property bool fitOnFirstFrame: false

    function fitRestoredWindow() {
        if (!sessionShown || visibility !== Window.Windowed || switching)
            return
        fitOnFirstFrame = !surface.hasFrame
        bridge.fitRemoteWindow(remoteWindow, titleBar.implicitHeight + (displayTabs.available ? displayTabs.implicitHeight : 0))
    }

    Timer {
        id: restoreFit
        interval: 32
        onTriggered: remoteWindow.fitRestoredWindow()
    }

    function openFiles() {
        if (bridge.videoOptions.signInDesktop) return
        bridge.release()
        bridge.files.openWindow(filesWindow)
    }

    function toggleFullScreen() {
        switching = true
        bridge.release()
        bridge.toggleFullScreen(remoteWindow)
        released = false
        Qt.callLater(() => { remoteWindow.switching = false })
    }
    Shortcut {
        sequence: "Ctrl+Alt+Shift+X"
        enabled: remoteWindow.active && !remoteWindow.recovering && !remoteWindow.controlCenterVisible
                 && !surface.dropTarget.confirming && !remoteWindow.bridge.capturing
        onActivated: remoteWindow.toggleFullScreen()
    }

    Component.onCompleted: {
        bridge.observeDisplay(remoteWindow, surface.inputTarget, titleBar.dragRegion, titleBar.maximizeButton)
        bridge.files.observeDesktopDrop(remoteWindow, surface.dropTarget)
    }
    onVisibilityChanged: function(current) {
        const previous = lastVisibility
        lastVisibility = current
        fitOnFirstFrame = false
        restoreFit.stop()
        if (previous === Window.Maximized && current === Window.Windowed && !switching)
            restoreFit.start()
        bridge.setRemoteMinimized(current === Window.Minimized)
        if (current === Window.Minimized) {
            minimizedFrom = previous
            return
        }
        if (previous !== Window.Minimized || current !== Window.Windowed)
            return
        const mode = minimizedFrom
        if (mode === Window.Maximized || mode === Window.FullScreen) {
            Qt.callLater(() => {
                if (remoteWindow && remoteWindow.sessionShown && remoteWindow.visibility === Window.Windowed)
                    remoteWindow.visibility = mode
            })
        }
    }
    onClosing: if (sessionShown) bridge.disconnectSession()

    FileWindow { id: filesWindow; bridge: remoteWindow.bridge }

    TitleBarActions {
        id: sessionActions
        enabled: !remoteWindow.recovering
        bridge: remoteWindow.bridge
        fullScreen: remoteWindow.fullScreen
        compact: fullScreen || titleBar.compactActions
        availableWidth: fullScreen
            ? remoteWindow.width - 2 * (connectionBar.x + connectionBar.width) - floatingBar.otherControlsWidth
            : titleBar.remainingWidth - titleBar.reservedTitleWidth - 32
        onFilesRequested: remoteWindow.openFiles()
        onFullScreenRequested: remoteWindow.toggleFullScreen()
    }

    ScreenTabs {
        id: displayTabs
        objectName: "screenTabs"
        bridge: remoteWindow.bridge
        onConfigureRequested: extend => virtualDialog.show(extend)
    }

    ControlCenterMenu {
        id: controlCenter
        objectName: "controlCenterMenu"
        bridge: remoteWindow.bridge
        targetWindow: remoteWindow
        onVirtualDisplayRequested: virtualDialog.show(false)
    }

    Loader {
        id: virtualDialog
        objectName: "virtualDisplayLoader"
        property bool extend: false
        function show(create: bool) {
            extend = create
            active = true
        }
        active: false
        sourceComponent: VirtualDisplayDialog {
            extend: virtualDialog.extend
            parent: remoteWindow.contentItem
            bridge: remoteWindow.bridge
            onClosed: virtualDialog.active = false
        }
        onLoaded: item.open()
    }

    readonly property bool loginDesktop: !!bridge.videoOptions.signInDesktop
    onLoginDesktopChanged: {
        if (loginDesktop && filesWindow.visible) filesWindow.close()
        if (loginDesktop && displayTabs.screens.length && virtualDialog.status === Loader.Ready) virtualDialog.item.close()
    }

    Connections {
        target: remoteWindow.bridge
        function onToggleFullScreenRequested() { remoteWindow.toggleFullScreen() }
        function onInputReleased() {
            if (remoteWindow.fullScreen)
                remoteWindow.released = true
        }
        function onRateWarning(targetMbps, limitMbps) {
            warning.text = qsTr("网络持续降速，当前目标 %1 Mbps，上限 %2 Mbps。可点击「码率」调整上限。")
                .arg(targetMbps.toFixed(1)).arg(limitMbps)
            warningTimer.restart()
        }
        function onStatusChanged() {
            const recovering = remoteWindow.bridge.recoveryStage.length > 0
            if (recovering || !remoteWindow.bridge.controlling) {
                remoteWindow.detailsOpen = false
                virtualDialog.active = false
                controlCenter.dismiss()
                sessionActions.dismiss()
            }
            if (recovering) {
                warningTimer.stop()
                hideDelay.stop()
                remoteWindow.released = false
            }
            const showSession = remoteWindow.bridge.controlling || recovering
            if (showSession === remoteWindow.sessionShown)
                return
            remoteWindow.sessionShown = showSession
            if (remoteWindow.sessionShown) {
                remoteWindow.showMaximized()
                remoteWindow.requestActivate()
            } else {
                remoteWindow.released = false
                hideDelay.stop()
                warningTimer.stop()
                remoteWindow.hide()
            }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0
        RemoteTitleBar {
            id: titleBar
            quickActions: sessionActions
            visible: !remoteWindow.fullScreen
            menuOpen: remoteWindow.controlCenterVisible
            statusWidth: connectionBar.x + connectionBar.width
            Layout.fillWidth: true
            targetWindow: remoteWindow
            onControlCenterRequested: button => controlCenter.popup(button, 0, button.height)
        }
        LayoutItemProxy {
            target: displayTabs
            visible: !remoteWindow.fullScreen && displayTabs.available
            Layout.fillWidth: true
            Layout.fillHeight: false
            Layout.maximumHeight: displayTabs.implicitHeight
            Layout.leftMargin: 8
            Layout.rightMargin: 8
        }
        RemoteDesktopSurface {
            id: surface
            onHasFrameChanged: {
                if (hasFrame && remoteWindow.fitOnFirstFrame)
                    remoteWindow.fitRestoredWindow()
            }
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.maximumWidth: remoteWindow.visibility === Window.Maximized ? remoteWindow.screen.width : -1
            Layout.alignment: Qt.AlignHCenter
            bridge: remoteWindow.bridge
            inputAvailable: dropAvailable && remoteWindow.active
            dropAvailable: remoteWindow.sessionShown && !remoteWindow.recovering
                            && remoteWindow.visibility !== Window.Minimized
                            && !remoteWindow.controlCenterVisible && !remoteWindow.switching
                            && !remoteWindow.bridge.files.opening && !floatingBar.visible && !remoteWindow.bridge.screenChangePending
        }
    }

    ConnectionStatusBar {
        id: connectionBar
        objectName: "connectionStatusBar"
        x: 8
        y: floating ? 8 : Math.round((titleBar.height - height) / 2)
        visible: remoteWindow.sessionShown && !remoteWindow.recovering
        enabled: !remoteWindow.bridge.gameMouse || !remoteWindow.bridge.inputEngaged
        audioPlaying: remoteWindow.bridge.audioPlaying
        mouseActive: remoteWindow.bridge.mouseActive
        keyboardActive: remoteWindow.bridge.keyboardActive
        elapsedSeconds: remoteWindow.bridge.connectionSeconds
        rttMs: remoteWindow.bridge.controlRttMs
        variationMs: remoteWindow.bridge.rttVariationMs
        lossPercent: remoteWindow.bridge.videoLossPercent
        bandwidthDeficitPercent: remoteWindow.bridge.bandwidthDeficitPercent
        codecFrameRate: remoteWindow.bridge.codecFrameRate
        peakEncodeMs: remoteWindow.bridge.peakEncodeMs
        peakDecodeMs: remoteWindow.bridge.peakDecodeMs
        compact: !floating && remoteWindow.width < 760
        floating: remoteWindow.fullScreen
        expanded: remoteWindow.detailsOpen
        onToggleRequested: remoteWindow.detailsOpen = !remoteWindow.detailsOpen
    }

    Loader {
        x: connectionBar.x
        y: (remoteWindow.fullScreen ? connectionBar.y + connectionBar.height : titleBar.height) + 6
        width: Math.min(376, remoteWindow.width - 16)
        height: Math.min(implicitHeight, remoteWindow.height - y - 8)
        active: remoteWindow.detailsOpen
        enabled: connectionBar.enabled
        sourceComponent: ConnectionDetails {
            objectName: "connectionDetails"
            stats: remoteWindow.bridge.desktopStats
            diagnostic: remoteWindow.bridge.streamDiagnostic
            capturing: remoteWindow.bridge.capturing
            gameMouse: remoteWindow.bridge.gameMouse
            mouseBackend: remoteWindow.bridge.mouseBackend
            quality: connectionBar.quality
            signalColor: connectionBar.signalColor
            alerts: connectionBar.alerts
            onCloseRequested: remoteWindow.detailsOpen = false
        }
    }

    Shortcut {
        sequence: "Esc"
        enabled: remoteWindow.active && remoteWindow.detailsOpen && !remoteWindow.controlCenterVisible
                 && !surface.dropTarget.confirming && !remoteWindow.bridge.inputEngaged
        onActivated: remoteWindow.detailsOpen = false
    }

    Item {
        anchors.top: parent.top
        anchors.horizontalCenter: parent.horizontalCenter
        width: floatingBar.width
        height: 8
        visible: remoteWindow.fullScreen && !remoteWindow.recovering && !remoteWindow.bridge.gameMouse
        HoverHandler { id: topEdge }
        FloatingPanel {
            id: hint
            objectName: "fullScreenHint"
            anchors.horizontalCenter: parent.horizontalCenter
            width: 46
            height: parent.height
            visible: !floatingBar.visible
            topLeftRadius: 0
            topRightRadius: 0
            radius: 6
            Accessible.ignored: true
            Rectangle {
                anchors.centerIn: parent
                width: 20
                height: 2
                radius: 1
                color: Qt.alpha(hint.foreground, 0.75)
            }
        }
    }
    FullScreenBar {
        id: floatingBar
        screenTabs: displayTabs
        objectName: "fullScreenBar"
        anchors.top: parent.top
        anchors.horizontalCenter: parent.horizontalCenter
        width: implicitWidth
        released: remoteWindow.released
        visible: remoteWindow.fullScreen && !remoteWindow.recovering && !remoteWindow.resuming && (released || remoteWindow.controlCenterVisible
                  || topEdge.hovered || hovered || hideDelay.running)
        onHoveredChanged: if (!hovered && visible && !remoteWindow.resuming) hideDelay.restart()
        onMenuRequested: button => controlCenter.popup(button, 0, button.height)
        onResumeRequested: {
            remoteWindow.resuming = true
            hideDelay.stop()
            remoteWindow.released = false
            Qt.callLater(() => {
                remoteWindow.resuming = false
                if (surface.inputTarget.pointerInVideo)
                    remoteWindow.bridge.enterSurface()
            })
        }
        quickActions: sessionActions
    }
    Timer { id: hideDelay; interval: 500 }
    ToolTip {
        id: warning
        objectName: "rateWarning"
        x: (remoteWindow.width - width) / 2
        y: 56
        width: Math.min(440, remoteWindow.width - 24)
        visible: warningTimer.running && remoteWindow.sessionShown
    }
    Timer { id: warningTimer; interval: 8000 }

    Loader {
        anchors.fill: parent
        anchors.topMargin: titleBar.visible ? titleBar.height : 0
        active: remoteWindow.recovering && remoteWindow.bridge.recoveryStage !== "grace"
        sourceComponent: RecoveryOverlay { bridge: remoteWindow.bridge }
    }
}
