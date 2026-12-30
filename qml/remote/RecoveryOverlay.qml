import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Rectangle {
    id: overlay
    objectName: "recoveryOverlay"
    required property QtObject bridge
    readonly property bool expired: bridge.recoveryStage === "expired"
    color: palette.window

    ColumnLayout {
        anchors.centerIn: parent
        spacing: 12

        BusyIndicator {
            objectName: "recoveryIndicator"
            Layout.alignment: Qt.AlignHCenter
            visible: !overlay.expired
            running: visible && Window.visibility !== Window.Minimized && Window.visibility !== Window.Hidden
            Accessible.ignored: true
        }
        Label {
            objectName: "recoveryTitle"
            Layout.alignment: Qt.AlignHCenter
            font.pixelSize: 22
            font.weight: Font.DemiBold
            text: {
                switch (overlay.bridge.recoveryStage) {
                case "upgrading": return qsTr("被控端正在升级，等待重新连接…")
                case "waiting": return qsTr("连接中断，正在等待网络恢复…")
                case "restoring": return qsTr("已连接，正在恢复画面…")
                case "expired": return qsTr("重连超时")
                default: return qsTr("正在重新连接…")
                }
            }
        }
        Label {
            objectName: "recoveryDetails"
            Layout.alignment: Qt.AlignHCenter
            color: Qt.alpha(overlay.palette.windowText, 0.75)
            text: {
                if (overlay.expired)
                    return qsTr("请检查网络和对端状态后重试。")
                if (overlay.bridge.reconnectAttempts > 0)
                    return qsTr("第 %1 次尝试 · 剩余 %2 秒")
                        .arg(overlay.bridge.reconnectAttempts).arg(overlay.bridge.recoverySeconds)
                return qsTr("剩余 %1 秒").arg(overlay.bridge.recoverySeconds)
            }
        }
        RowLayout {
            Layout.alignment: Qt.AlignHCenter
            Layout.topMargin: 12
            spacing: 12
            Button {
                objectName: "retryConnection"
                visible: overlay.expired
                text: qsTr("重新连接")
                highlighted: true
                onClicked: overlay.bridge.retryConnection()
            }
            Button {
                objectName: "cancelRecovery"
                text: overlay.expired ? qsTr("退出远控") : qsTr("取消连接")
                onClicked: overlay.bridge.disconnectSession()
            }
        }
    }
}
