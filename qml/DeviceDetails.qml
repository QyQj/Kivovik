import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ColumnLayout {
    id: page
    required property QtObject bridge
    required property var device
    required property bool online
    required property bool remoteVisible
    spacing: 10

    component Field: ColumnLayout {
        required property string caption
        required property string value
        property alias valueFont: valueText.font
        Layout.fillWidth: true
        spacing: 3
        Label {
            text: parent.caption
            font.pointSize: 9
            opacity: 0.73
        }
        Label {
            id: valueText
            Layout.fillWidth: true
            text: parent.value
            textFormat: Text.PlainText
            wrapMode: Text.WrapAnywhere
        }
    }

    ConnectionSection {
        id: details
        heading: qsTr("设备详情")
        Layout.fillWidth: true
        contentItem: RowLayout {
            spacing: details.width < 600 ? 16 : 22
            DesktopPreview {
                id: preview
                objectName: "desktopPreview"
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                Layout.horizontalStretchFactor: details.width < 600 ? 15 : 18
                bridge: page.bridge
                deviceId: page.device?.id ?? ""
                online: page.online
                remoteVisible: page.remoteVisible
            }
            ColumnLayout {
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                Layout.minimumWidth: 176
                Layout.horizontalStretchFactor: 10
                spacing: details.width < 600 ? 10 : 14
                Field {
                    objectName: "deviceIdentity"
                    caption: qsTr("设备标识")
                    value: preview.deviceId
                    valueFont.family: "Consolas"
                    valueFont.pointSize: 9
                }
                Field {
                    caption: qsTr("配对状态")
                    value: qsTr("已配对")
                }
                Field {
                    caption: qsTr("发现状态")
                    value: page.online ? qsTr("局域网内可见") : qsTr("当前未发现")
                }
                Field {
                    readonly property var screen: page.bridge.videoOptions.screens?.find(s => s.current)
                    visible: preview.current && page.bridge.controlling && !!screen && !page.bridge.videoOptions.signInDesktop
                    caption: qsTr("当前屏幕")
                    value: !screen ? "" : !screen.number ? qsTr("虚拟屏 %1").arg(screen.slot + 1)
                         : screen.primary ? qsTr("主屏 %1").arg(screen.number) : qsTr("屏幕 %1").arg(screen.number)
                }
            }
        }
    }
    Label {
        Layout.topMargin: 10
        text: qsTr("配对与权限")
        font.weight: Font.DemiBold
        font.pointSize: 11
    }
    PairedDeviceRow {
        Layout.fillWidth: true
        deviceName: page.device?.name ?? ""
        deviceId: preview.deviceId
        allowed: !!page.device?.allowed
        listening: page.bridge.listening
        onRevokeRequested: page.bridge.revoke(deviceId)
        onForgetRequested: page.bridge.forget(deviceId)
    }
}
