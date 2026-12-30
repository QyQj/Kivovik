import QtQuick
import QtQuick.Controls
import "remote" as Remote

ApplicationWindow {
    id: root
    required property QtObject appBridge
    required property QtObject systemTray
    width: 1000
    height: 650
    minimumWidth: 560
    minimumHeight: 490
    visible: true
    title: qsTr("Kivovik · 回映")
    readonly property bool connected: appBridge.connected
    readonly property bool approval: appBridge.pairing || appBridge.authorizing
    property bool wasMaximized: false

    function restoreMain() {
        if (wasMaximized)
            showMaximized()
        else
            showNormal()
        raise()
        requestActivate()
    }
    onVisibilityChanged: {
        if (root.visibility === Window.Windowed || root.visibility === Window.Maximized)
            wasMaximized = root.visibility === Window.Maximized
    }
    onConnectedChanged: {
        systemTray.updateStatus(connected, !appBridge.controlling && !appBridge.recoveryStage)
        if (connected && visible)
            showMinimized()
    }
    onApprovalChanged: if (approval) restoreMain()
    onClosing: close => {
        if (systemTray.exiting)
            return
        close.accepted = false
        if (systemTray.available)
            hide()
        else
            showMinimized()
    }
    Connections {
        target: root.systemTray
        function onRestoreRequested() { root.restoreMain() }
        function onDisconnectRequested() { root.appBridge.disconnectSession() }
        function onMaintenanceRequested() { root.appBridge.prepareUpgrade() }
        function onAvailableChanged() {
            if (!root.systemTray.available && !root.visible)
                root.showMinimized()
        }
    }

    Remote.RemoteWindow { objectName: "remoteWindow"; bridge: root.appBridge }
    ConnectionPage {
        anchors.fill: parent
        bridge: root.appBridge
        tray: root.systemTray
    }
}
