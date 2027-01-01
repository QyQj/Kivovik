pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.FluentWinUI3
import QtQuick.Layouts

ColumnLayout {
    id: row
    required property string deviceName
    required property bool allowed
    required property string deviceId
    required property bool listening
    signal revokeRequested()
    signal forgetRequested()
    spacing: 4

    onDeviceIdChanged: confirmationLoader.active = false
    onAllowedChanged: if (!allowed && confirmationLoader.revoking) confirmationLoader.active = false
    onVisibleChanged: if (!visible) confirmationLoader.active = false

    SettingRow {
        glyph: "\uea18"
        heading: qsTr("本机控制权")
        topPadding: 12
        bottomPadding: 12
        description: !row.allowed ? qsTr("此设备没有控制本机的权限。")
                   : row.listening ? qsTr("已允许此设备远控本机并传输文件。")
                   : qsTr("此设备已获授权。本机暂未开启“允许本机被控制”。")
        Button {
            objectName: "revokeButton"
            visible: row.allowed
            text: qsTr("撤销控制权…")
            Accessible.name: qsTr("撤销 %1 的控制权").arg(row.deviceName)
            onClicked: confirmationLoader.ask(true)
        }
    }
    SettingRow {
        glyph: "\ue74d"
        topPadding: 12
        bottomPadding: 12
        heading: qsTr("取消配对")
        description: qsTr("再次连接时，需要重新核对配对码。")
        Button {
            objectName: "forgetButton"
            text: qsTr("取消配对…")
            Accessible.name: qsTr("取消与 %1 的配对").arg(row.deviceName)
            onClicked: confirmationLoader.ask(false)
        }
    }
    Loader {
        id: confirmationLoader
        property string deviceId
        property bool revoking
        function ask(revoke: bool) {
            deviceId = row.deviceId
            revoking = revoke
            active = true
        }
        active: false
        visible: false
        onLoaded: item.open()
        sourceComponent: Dialog {
            id: confirmation
            readonly property bool revoking: confirmationLoader.revoking
            objectName: revoking ? "revokeDialog" : "unpairDialog"
            parent: Overlay.overlay
            anchors.centerIn: parent
            width: parent ? Math.min(400, parent.width - 32) : 400
            modal: true
            focus: true
            title: revoking ? qsTr("撤销控制权？") : qsTr("取消配对？")
            closePolicy: Popup.CloseOnEscape
            onOpened: keepButton.forceActiveFocus()
            onAccepted: {
                if (confirmationLoader.deviceId !== row.deviceId) return
                if (!revoking) row.forgetRequested()
                else if (row.allowed) row.revokeRequested()
            }
            onClosed: confirmationLoader.active = false

            contentItem: Label {
                text: confirmation.revoking
                      ? qsTr("“%1”将停止控制本机。配对记录会保留，下次控制本机时需要重新授权。").arg(row.deviceName)
                      : qsTr("将移除与“%1”的配对记录。如果该设备已连接，当前会话也会断开。").arg(row.deviceName)
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
            }
            footer: DialogButtonBox {
                Button {
                    objectName: confirmation.revoking ? "confirmRevoke" : "confirmUnpair"
                    text: confirmation.revoking ? qsTr("撤销控制权") : qsTr("取消配对")
                    DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
                }
                Button {
                    id: keepButton
                    objectName: confirmation.revoking ? "keepPermission" : "keepPairing"
                    text: confirmation.revoking ? qsTr("保留权限") : qsTr("保留配对")
                    highlighted: true
                    DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
                }
            }
        }
    }
}
