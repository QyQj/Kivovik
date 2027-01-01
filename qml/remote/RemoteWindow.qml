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
    readonly property bool controlCenterVisible: controlCenter.chainVisible || sessionActions.menuOpen
                                                 || displayTabs.menuOpen || virtualDialog.active
    readonly property bool toolbarBlocking: floatingBar.visible
                                            && (!floatingBar.pinned || floatingBar.hovered || released || floatingBar.keyboardFocus)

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
        bridge.fitRemoteWindow(remoteWindow, titleBar.implicitHeight + indicators.bottomHeight)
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

    function resumeInput() {
        resuming = true
        hideDelay.stop()
        released = false
        Qt.callLater(() => {
            remoteWindow.resuming = false
            if (surface.inputTarget.pointerInVideo)
                remoteWindow.bridge.enterSurface()
        })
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
        screenTabs: displayTabs
        onControlCenterRequested: button => controlCenter.popup(button, 0, button.height)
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
        screenTabs: displayTabs
        inputPaused: remoteWindow.released
        onFilesRequested: remoteWindow.openFiles()
        onInputToggleRequested: {
            if (remoteWindow.released) remoteWindow.resumeInput()
            else {
                remoteWindow.released = true
                remoteWindow.bridge.release()
            }
        }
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
                displayTabs.dismiss()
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
                floatingBar.pinned = false
                remoteWindow.hide()
            }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.bottomMargin: indicators.bottomHeight
        spacing: 0
        RemoteTitleBar {
            id: titleBar
            quickActions: sessionActions
            visible: !remoteWindow.fullScreen
            menuOpen: remoteWindow.controlCenterVisible
            statusWidth: indicators.visible ? indicators.titleWidth : 0
            Layout.fillWidth: true
            targetWindow: remoteWindow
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
            dropAvailable: remoteWindow.sessionShown && !remoteWindow.recovering && !remoteWindow.released
                            && remoteWindow.visibility !== Window.Minimized
                            && !remoteWindow.controlCenterVisible && !remoteWindow.switching
                            && !remoteWindow.bridge.files.opening && !remoteWindow.toolbarBlocking && !remoteWindow.bridge.screenChangePending
        }
    }

    SessionIndicators {
        id: indicators
        bridge: remoteWindow.bridge
        visible: remoteWindow.sessionShown && !remoteWindow.recovering
        enabled: !remoteWindow.bridge.gameMouse || !remoteWindow.bridge.inputEngaged
        fullScreen: remoteWindow.fullScreen
        titleX: titleBar.statusX
        titleHeight: remoteWindow.fullScreen ? 0 : titleBar.height
        toolbarBottom: floatingBar.visible ? floatingBar.y + floatingBar.height : 0
        videoRect: Qt.rect(surface.x + surface.inputTarget.x, surface.y + surface.inputTarget.y,
                           surface.inputTarget.width, surface.inputTarget.height)
        expanded: remoteWindow.detailsOpen
        onToggleRequested: remoteWindow.detailsOpen = !remoteWindow.detailsOpen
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
        objectName: "fullScreenBar"
        readonly property bool keyboardFocus: activeFocus && !!(remoteWindow.activeFocusItem as Control)?.visualFocus
        anchors.top: parent.top
        anchors.horizontalCenter: parent.horizontalCenter
        width: implicitWidth
        released: remoteWindow.released
        visible: remoteWindow.fullScreen && !remoteWindow.recovering && !remoteWindow.resuming
                 && (released || remoteWindow.controlCenterVisible || pinned || keyboardFocus
                     || topEdge.hovered || hovered || hideDelay.running)
        onHoveredChanged: if (!hovered && visible && !remoteWindow.resuming) hideDelay.restart()
        onResumeRequested: remoteWindow.resumeInput()
        quickActions: sessionActions
    }
    Button {
        objectName: "resumeWindowInput"
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: indicators.bottomHeight + 34
        visible: remoteWindow.released && !remoteWindow.fullScreen && !remoteWindow.recovering
        text: qsTr("已释放键鼠 · 继续接管")
        onClicked: remoteWindow.resumeInput()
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
