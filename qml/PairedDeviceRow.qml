import QtQuick
import QtQuick.Controls.FluentWinUI3
import QtQuick.Layouts

RowLayout {
    id: row

    required property string deviceName
    required property bool allowed
    signal revokeRequested()
    signal forgetRequested()

    spacing: 8

    ColumnLayout {
        spacing: 4
        Layout.fillWidth: true

        Label {
            text: row.deviceName
            textFormat: Text.PlainText
            font.weight: Font.DemiBold
            elide: Text.ElideRight
            Layout.fillWidth: true
        }
        Label {
            text: qsTr("已允许远控和文件传输")
            visible: row.allowed
            wrapMode: Text.Wrap
            Layout.fillWidth: true
        }
    }

    Button {
        objectName: "revokeButton"
        visible: row.allowed
        text: qsTr("撤销控制权")
        Accessible.name: qsTr("撤销 %1 的控制权").arg(row.deviceName)
        onClicked: row.revokeRequested()
    }
    ToolButton {
        id: moreButton
        objectName: "moreButton"
        text: "\ue712"
        font.family: "Segoe Fluent Icons"
        Accessible.name: qsTr("%1 的更多操作").arg(row.deviceName)
        ToolTip.text: qsTr("更多操作")
        ToolTip.visible: (hovered || visualFocus) && !actions.visible && !confirmation.visible
        onClicked: actions.popup(moreButton, width - actions.width, height)

        Menu {
            id: actions
            objectName: "deviceMenu"
            popupType: Popup.Item
            MenuItem {
                text: qsTr("取消配对…")
                onTriggered: confirmation.open()
            }
        }

        Dialog {
            id: confirmation
            objectName: "unpairDialog"
            parent: Overlay.overlay
            anchors.centerIn: parent
            width: parent ? Math.max(0, Math.min(400, parent.width - 32)) : 400
            modal: true
            focus: true
            title: qsTr("取消配对？")
            closePolicy: Popup.CloseOnEscape
            onOpened: keepButton.forceActiveFocus()
            onAccepted: row.forgetRequested()

            contentItem: Label {
                text: qsTr("将移除与“%1”的配对记录。如果该设备已连接，当前会话也会断开。").arg(row.deviceName)
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
            }
            footer: DialogButtonBox {
                Button {
                    objectName: "confirmUnpair"
                    text: qsTr("取消配对")
                    DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
                }
                Button {
                    id: keepButton
                    objectName: "keepPairing"
                    text: qsTr("保留配对")
                    highlighted: true
                    DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
                }
            }
        }
    }
}
