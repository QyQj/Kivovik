pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ScrollView {
    id: page
    required property QtObject bridge
    required property QtObject tray
    contentWidth: availableWidth
    clip: true
    ScrollBar.horizontal.policy: ScrollBar.AlwaysOff


    ColumnLayout {
        width: Math.min(1120, page.availableWidth - 48)
        x: (page.availableWidth - width) / 2
        spacing: 20

        GridLayout {
            Layout.fillWidth: true
            Layout.topMargin: 28
            Layout.bottomMargin: 8
            columns: page.availableWidth - 48 >= 820 ? 2 : 1
            columnSpacing: 16
            rowSpacing: 12
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 6
                RowLayout {
                    spacing: 10
                    Label {
                        Layout.alignment: Qt.AlignBaseline
                        text: qsTr("Kivovik · 回映")
                        font.pointSize: page.font.pointSize * 2
                        font.weight: Font.DemiBold
                    }
                    Label {
                        objectName: "applicationVersion"
                        Layout.alignment: Qt.AlignBaseline
                        text: qsTr("v%1").arg(Qt.application.version)
                        opacity: 0.72
                    }
                }
                Label {
                    Layout.fillWidth: true
                    text: qsTr("本机  %1").arg(page.bridge.computerName)
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                }
            }
            GridLayout {
                id: switches
                Layout.alignment: Qt.AlignRight
                columnSpacing: 12
                rowSpacing: 6
                columns: startupSwitch.implicitWidth + listenSwitch.implicitWidth + unattendedSwitch.implicitWidth
                         + 2 * columnSpacing <= page.availableWidth - 48 ? 3 : 2
                Switch {
                    id: startupSwitch
                    Layout.columnSpan: switches.columns === 3 ? 1 : 2
                    objectName: "startupSwitch"
                    text: qsTr("开机自启")
                    enabled: !page.bridge.startupPending
                    checked: page.bridge.startupEnabled
                    Accessible.description: ToolTip.text
                    ToolTip.text: qsTr("登录 Windows 后自动启动托盘程序，不改变远控权限。")
                    ToolTip.visible: hovered || visualFocus
                    onToggled: {
                        page.bridge.setStartup(checked)
                        checked = Qt.binding(() => page.bridge.startupEnabled)
                    }
                }
                Switch {
                    id: listenSwitch
                    enabled: !page.bridge.startupPending
                    objectName: "listenSwitch"
                    text: qsTr("允许本机被控制")
                    checked: page.bridge.listening
                    Accessible.description: ToolTip.text
                    ToolTip.text: qsTr("关闭后同时停用无人值守。再次开启时仅允许托盘运行期间连接。")
                    ToolTip.visible: hovered || visualFocus
                    onToggled: {
                        page.bridge.setListening(checked)
                        checked = Qt.binding(() => page.bridge.listening)
                    }
                }
                Switch {
                    id: unattendedSwitch
                    objectName: "unattendedSwitch"
                    text: qsTr("无人值守")
                    enabled: !page.bridge.startupPending && (checked || (page.bridge.listening && !page.bridge.busy))
                    checked: page.bridge.unattendedEnabled
                    Accessible.description: ToolTip.text
                    ToolTip.text: qsTr("允许已授权设备在登录 Windows 前或退出托盘后连接。需先允许本机被控制。")
                    ToolTip.visible: hovered || visualFocus
                    onToggled: {
                        page.bridge.setUnattended(checked)
                        checked = Qt.binding(() => page.bridge.unattendedEnabled)
                    }
                }
            }
        }

        Button {
            Layout.alignment: Qt.AlignRight
            visible: !page.tray.available
            text: qsTr("退出 Kivovik")
            onClicked: page.tray.quit()
        }

        ConnectionSessionCard {
            objectName: "currentSession"
            Layout.fillWidth: true
            visible: page.bridge.busy
            bridge: page.bridge
        }

        Label {
            Layout.fillWidth: true
            objectName: "connectionNotice"
            visible: text.length > 0
            text: page.bridge.statusText
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
        }

        GridLayout {
            Layout.fillWidth: true
            Layout.bottomMargin: 24
            columns: page.availableWidth - 48 >= 820 ? 2 : 1
            columnSpacing: 20
            rowSpacing: 20

            ConnectionSection {
                heading: qsTr("附近设备")
                Layout.fillWidth: true
                Layout.preferredWidth: 560
                Layout.alignment: Qt.AlignTop
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    TextField {
                        id: address
                        Layout.fillWidth: true
                        text: page.bridge.initialAddress
                        placeholderText: qsTr("输入对方的 IPv4 地址")
                        Accessible.name: qsTr("对方的 IPv4 地址")
                        enabled: !page.bridge.busy
                        selectByMouse: true
                        onAccepted: if (connectButton.enabled) page.bridge.connectAddress(text)
                    }
                    Button {
                        id: connectButton
                        text: qsTr("连接")
                        highlighted: true
                        enabled: !page.bridge.busy && address.text.trim().length > 0
                        onClicked: page.bridge.connectAddress(address.text)
                    }
                }
                Label {
                    Layout.fillWidth: true
                    visible: page.bridge.devices.length === 0 || page.bridge.discoveryText.length > 0
                    text: page.bridge.discoveryText || qsTr("正在查找允许被控制的设备…")
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                }
                Repeater {
                    model: page.bridge.devices
                    delegate: ItemDelegate {
                        required property var modelData
                        Layout.fillWidth: true
                        text: modelData.name
                        enabled: !page.bridge.busy
                        onClicked: page.bridge.connectDevice(modelData.service)
                    }
                }
            }

            ConnectionSection {
                heading: qsTr("已配对设备")
                Layout.fillWidth: true
                Layout.preferredWidth: 380
                Layout.alignment: Qt.AlignTop
                Label {
                    visible: page.bridge.trustedDevices.length === 0
                    text: qsTr("还没有配对设备")
                }
                Repeater {
                    model: page.bridge.trustedDevices
                    delegate: PairedDeviceRow {
                        id: trustedDevice
                        required property var modelData
                        deviceName: modelData.name
                        allowed: modelData.allowed
                        Layout.fillWidth: true
                        onRevokeRequested: page.bridge.revoke(trustedDevice.modelData.id)
                        onForgetRequested: page.bridge.forget(trustedDevice.modelData.id)
                    }
                }
            }
        }
    }
}
