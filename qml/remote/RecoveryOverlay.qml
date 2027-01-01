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

        ConnectionIllustration {
            Layout.alignment: Qt.AlignHCenter
            Layout.bottomMargin: 8
            glyph: overlay.expired ? "\ue7ba" : "\ue72c"
            warning: overlay.expired
        }
        Label {
            objectName: "recoveryTitle"
            Layout.alignment: Qt.AlignHCenter
            font.pixelSize: 24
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
        RowLayout {
            Layout.alignment: Qt.AlignHCenter
            spacing: 10
            BusyIndicator {
                objectName: "recoveryIndicator"
                Layout.preferredWidth: 20
                Layout.preferredHeight: 20
                visible: !overlay.expired
                running: visible && Window.visibility !== Window.Minimized && Window.visibility !== Window.Hidden
                Accessible.ignored: true
            }
            Label {
                objectName: "recoveryDetails"
                Layout.maximumWidth: overlay.width - 84
                wrapMode: Text.Wrap
                textFormat: Text.PlainText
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
        }
        RowLayout {
            Layout.alignment: Qt.AlignHCenter
            Layout.topMargin: 12
            spacing: 8
            Button {
                Layout.minimumWidth: 112
                objectName: "retryConnection"
                visible: overlay.expired
                text: qsTr("重新连接")
                highlighted: true
                onClicked: overlay.bridge.retryConnection()
            }
            Button {
                Layout.minimumWidth: 112
                objectName: "cancelRecovery"
                text: overlay.expired ? qsTr("退出远控") : qsTr("取消连接")
                onClicked: overlay.bridge.disconnectSession()
            }
        }
    }
}
