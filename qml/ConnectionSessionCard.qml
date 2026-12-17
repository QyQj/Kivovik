import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ConnectionSection {
    id: card
    required property QtObject bridge
    heading: qsTr("当前会话")

    RowLayout {
        Layout.fillWidth: true
        spacing: 16
        Label {
            text: card.bridge.busy ? "\ue774" : "\ue946"
            font.family: "Segoe Fluent Icons"
            font.pointSize: 18
            Accessible.ignored: true
        }
        ColumnLayout {
            Layout.fillWidth: true
            Label {
                Layout.fillWidth: true
                visible: text.length > 0
                text: card.bridge.peerName
                textFormat: Text.PlainText
                elide: Text.ElideRight
                font.weight: Font.DemiBold
            }
            Label {
                Layout.fillWidth: true
                text: card.bridge.statusText
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
            }
        }
        Button {
            visible: card.bridge.busy && !card.bridge.controlling
            text: qsTr("断开")
            onClicked: card.bridge.disconnectSession()
        }
    }
    ColumnLayout {
        visible: card.bridge.pairing
        Layout.fillWidth: true
        spacing: 12
        Label {
            text: card.bridge.pairingCode
            Accessible.name: qsTr("配对码 %1").arg(text)
            font.pointSize: card.font.pointSize * 2
            font.letterSpacing: 2
        }
        RowLayout {
            Layout.alignment: Qt.AlignRight
            Button {
                text: qsTr("取消")
                onClicked: card.bridge.confirmPairing(false)
            }
            Button {
                text: qsTr("两边配对码一致")
                highlighted: true
                onClicked: card.bridge.confirmPairing(true)
            }
        }
    }
    RowLayout {
        visible: card.bridge.authorizing
        Layout.alignment: Qt.AlignRight
        Button {
            text: qsTr("拒绝")
            onClicked: card.bridge.authorize(false)
        }
        Button {
            text: qsTr("允许远控和文件传输")
            highlighted: true
            onClicked: card.bridge.authorize(true)
        }
    }
}
