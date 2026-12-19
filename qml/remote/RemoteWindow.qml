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
    readonly property bool recovering: bridge.recoveryStage.length > 0
    readonly property bool controlCenterVisible: controlCenter.chainVisible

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
        fitOnFirstFrame = bridge.desktopSource.length === 0
        bridge.fitRemoteWindow(remoteWindow, titleBar.implicitHeight)
    }

    Timer {
        id: restoreFit
        interval: 32
        onTriggered: remoteWindow.fitRestoredWindow()
    }

    Connections {
        target: remoteWindow.fitOnFirstFrame ? remoteWindow.bridge : null
        function onDesktopChanged() {
            if (remoteWindow.fitOnFirstFrame && remoteWindow.bridge.desktopSource.length > 0)
                remoteWindow.fitRestoredWindow()
        }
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
        enabled: remoteWindow.active && !remoteWindow.recovering && !remoteWindow.controlCenterVisible && !remoteWindow.bridge.capturing
        onActivated: remoteWindow.toggleFullScreen()
    }

    Component.onCompleted: bridge.observeDisplay(remoteWindow, surface.inputTarget,
                                                 titleBar.dragRegion, titleBar.maximizeButton)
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
                if (remoteWindow.sessionShown && remoteWindow.visibility === Window.Windowed)
                    remoteWindow.visibility = mode
            })
        }
    }
    onClosing: if (sessionShown) bridge.disconnectSession()

    FileWindow { id: filesWindow; bridge: remoteWindow.bridge }

    ControlCenterMenu {
        id: controlCenter
        objectName: "controlCenterMenu"
        bridge: remoteWindow.bridge
        targetWindow: remoteWindow
        onToggleFullScreenRequested: remoteWindow.toggleFullScreen()
        onFilesRequested: remoteWindow.bridge.files.openWindow(filesWindow)
    }

    Connections {
        target: remoteWindow.bridge
        function onToggleFullScreenRequested() { remoteWindow.toggleFullScreen() }
        function onInputReleased() {
            if (remoteWindow.fullScreen)
                remoteWindow.released = true
        }
        function onRateWarning(targetMbps, limitMbps) {
            warning.text = qsTr("网络持续降速，当前目标 %1 Mbps，上限 %2 Mbps。可在画质菜单调整。")
                .arg(targetMbps.toFixed(1)).arg(limitMbps)
            warningTimer.restart()
        }
        function onStatusChanged() {
            const recovering = remoteWindow.bridge.recoveryStage.length > 0
            if (recovering) {
                controlCenter.dismiss()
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
                controlCenter.dismiss()
                remoteWindow.hide()
            }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0
        RemoteTitleBar {
            id: titleBar
            visible: !remoteWindow.fullScreen
            enabled: !remoteWindow.recovering
            menuOpen: remoteWindow.controlCenterVisible
            Layout.fillWidth: true
            targetWindow: remoteWindow
            onControlCenterRequested: button => controlCenter.popup(button, 0, button.height)
        }
        RemoteDesktopSurface {
            id: surface
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.maximumWidth: remoteWindow.visibility === Window.Maximized ? remoteWindow.screen.width : -1
            Layout.alignment: Qt.AlignHCenter
            bridge: remoteWindow.bridge
            inputAvailable: remoteWindow.sessionShown && !remoteWindow.recovering && remoteWindow.active
                            && remoteWindow.visibility !== Window.Minimized
                            && !remoteWindow.controlCenterVisible && !remoteWindow.switching
                            && !remoteWindow.bridge.files.opening && !floatingBar.visible
        }
    }

    Item {
        anchors.top: parent.top
        anchors.horizontalCenter: parent.horizontalCenter
        width: floatingBar.width
        height: 5
        enabled: remoteWindow.fullScreen && !remoteWindow.bridge.gameMouse
        HoverHandler { id: topEdge }
    }
    FullScreenBar {
        id: floatingBar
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
        onExitRequested: remoteWindow.toggleFullScreen()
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
        active: remoteWindow.recovering && remoteWindow.bridge.recoveryStage !== "grace"
        sourceComponent: RecoveryOverlay { bridge: remoteWindow.bridge }
    }
}
