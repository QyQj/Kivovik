import QtQuick
import QtQuick.Controls.FluentWinUI3
import QtQuick.Layouts

Dialog {
    id: approval
    required property QtObject bridge
    objectName: "approvalDialog"
    parent: Overlay.overlay
    anchors.centerIn: parent
    width: parent ? Math.min(440, parent.width - 32) : 440
    modal: true
    focus: true
    visible: bridge.pairing || bridge.authorizing
    title: approval.bridge.pairing ? qsTr("核对配对码") : qsTr("允许对方控制本机？")
    closePolicy: Popup.CloseOnEscape
    onOpened: decline.forceActiveFocus(Qt.TabFocusReason)
    onRejected: {
        if (approval.bridge.pairing) approval.bridge.confirmPairing(false)
        else if (approval.bridge.authorizing) approval.bridge.authorize(false)
    }

    contentItem: ColumnLayout {
        spacing: 12
        Label {
            Layout.fillWidth: true
            text: approval.bridge.peerName
            textFormat: Text.PlainText
            font.weight: Font.DemiBold
            wrapMode: Text.Wrap
        }
        Label {
            Layout.fillWidth: true
            text: approval.bridge.approvalText
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
        }
        Label {
            objectName: "pairingCode"
            visible: approval.bridge.pairing
            Layout.alignment: Qt.AlignHCenter
            text: approval.bridge.pairingCode
            textFormat: Text.PlainText
            Accessible.name: qsTr("配对码 %1").arg(text)
            font.pointSize: 22
            font.weight: Font.DemiBold
            font.letterSpacing: 4
            color: palette.accent
        }
    }
    footer: DialogButtonBox {
        Button {
            id: decline
            objectName: "declineApproval"
            text: approval.bridge.pairing ? qsTr("取消") : qsTr("拒绝")
            DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
        }
        Button {
            objectName: "acceptApproval"
            text: approval.bridge.pairing ? qsTr("两边配对码一致") : qsTr("允许远控和文件传输")
            highlighted: true
            enabled: !approval.bridge.pairing || !!approval.bridge.pairingCode
            DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
            onClicked: {
                if (approval.bridge.pairing) approval.bridge.confirmPairing(true)
                else if (approval.bridge.authorizing) approval.bridge.authorize(true)
            }
        }
    }
}
