import QtQuick
import QtQuick.Controls.FluentWinUI3
import QtQuick.Layouts
import "remote" as Remote

ColumnLayout {
    id: card
    required property QtObject bridge
    required property bool selectedPeer
    readonly property bool recovering: bridge.recoveryStage.length > 0
    readonly property bool expired: bridge.recoveryStage === "expired"
    readonly property bool progress: bridge.connecting && !bridge.pairing && !bridge.authorizing
    readonly property bool paired: !!bridge.peerId && bridge.trustedDevices.some(d => d.id === card.bridge.peerId)
    signal desktopRequested()
    signal deviceRequested(string deviceId)
    visible: progress || (bridge.connected && (!selectedPeer || recovering))
    spacing: 0

    RowLayout {
        visible: card.bridge.connected
        Layout.fillWidth: true
        Layout.leftMargin: 16
        Layout.rightMargin: 16
        Layout.topMargin: 8
        Layout.bottomMargin: 8
        spacing: 8
        Rectangle {
            implicitWidth: 8
            implicitHeight: 8
            radius: 4
            color: palette.accent
        }
        Label {
            objectName: "sessionState"
            text: card.expired ? qsTr("重连超时") : card.recovering ? qsTr("正在恢复连接")
                : card.bridge.controlling ? qsTr("已连接") : qsTr("正在控制本机")
        }
        ToolButton {
            id: peer
            objectName: "sessionDevice"
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            enabled: card.paired
            Accessible.name: qsTr("查看 %1 的详情").arg(card.bridge.peerName)
            onClicked: card.deviceRequested(card.bridge.peerId)
            contentItem: Label {
                text: card.bridge.peerName
                textFormat: Text.PlainText
                color: peer.enabled ? palette.accent : palette.text
                elide: Text.ElideRight
            }
        }
        Button {
            objectName: "openDesktopButton"
            visible: card.bridge.controlling || card.recovering
            text: qsTr("打开桌面")
            onClicked: card.desktopRequested()
        }
        Button {
            objectName: "retryConnectionButton"
            visible: card.expired
            text: qsTr("重新连接")
            highlighted: true
            onClicked: card.bridge.retryConnection()
        }
        Button {
            objectName: "disconnectButton"
            text: card.recovering ? qsTr("退出远控") : qsTr("断开连接")
            onClicked: card.bridge.disconnectSession()
        }
    }
    ColumnLayout {
        visible: card.progress
        Layout.alignment: Qt.AlignHCenter
        Layout.leftMargin: 28
        Layout.rightMargin: 28
        spacing: 18
        Remote.ConnectionIllustration { Layout.alignment: Qt.AlignHCenter }
        Label {
            Layout.alignment: Qt.AlignHCenter
            Layout.maximumWidth: card.width - 56
            text: card.bridge.peerName ? qsTr("正在连接 %1").arg(card.bridge.peerName) : qsTr("正在连接")
            textFormat: Text.PlainText
            elide: Text.ElideRight
            font.pointSize: 17
            font.weight: Font.DemiBold
        }
        RowLayout {
            Layout.alignment: Qt.AlignHCenter
            BusyIndicator {
                running: card.progress && visible
                Layout.preferredWidth: 20
                Layout.preferredHeight: 20
            }
            Label {
                objectName: "connectionProgress"
                Layout.maximumWidth: card.width - 100
                text: card.bridge.statusText || qsTr("正在建立连接…")
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
            }
        }
        Button {
            objectName: "cancelConnectionButton"
            Layout.alignment: Qt.AlignHCenter
            text: qsTr("取消连接")
            onClicked: card.bridge.disconnectSession()
        }
    }
}
