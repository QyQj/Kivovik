pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.FluentWinUI3
import QtQuick.Layouts

ColumnLayout {
    id: page
    required property QtObject bridge
    signal deviceRequested(string deviceId)
    signal desktopRequested()
    spacing: 6

    ConnectionSection {
        id: manual
        Layout.fillWidth: true
        heading: qsTr("手动连接")
        leftPadding: width < 600 ? 18 : 24
        rightPadding: leftPadding
        topPadding: width < 600 ? 18 : 24
        bottomPadding: topPadding
        background: Rectangle {
            radius: 8
            border.color: manual.dark ? "#16ffffff" : "#1a151d33"
            gradient: Gradient {
                orientation: Gradient.Horizontal
                GradientStop { position: 0; color: manual.dark ? "#30353c" : "#fdfefe" }
                GradientStop { position: 0.72; color: manual.dark ? "#253e56" : "#e2f1ff" }
                GradientStop { position: 1; color: manual.dark ? "#343b60" : "#dce3fc" }
            }
        }
        contentItem: RowLayout {
            spacing: 16
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 14
                Label {
                    text: manual.heading
                    font.weight: Font.DemiBold
                    font.pointSize: 12
                }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    TextField {
                        id: address
                        objectName: "addressField"
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: page.bridge.initialAddress
                        placeholderText: qsTr("输入对方的 IPv4 地址")
                        Accessible.name: qsTr("对方的 IPv4 地址")
                        enabled: !page.bridge.busy
                        selectByMouse: true
                        leftPadding: 34
                        Label {
                            anchors.left: parent.left
                            anchors.leftMargin: 10
                            anchors.verticalCenter: parent.verticalCenter
                            text: "\ue774"
                            font.family: "Segoe Fluent Icons"
                            opacity: 0.7
                            Accessible.ignored: true
                        }
                        onAccepted: if (connectButton.enabled) page.bridge.connectAddress(text)
                    }
                    Button {
                        id: connectButton
                        objectName: "connectButton"
                        text: qsTr("连接")
                        Layout.minimumWidth: 84
                        highlighted: true
                        enabled: !page.bridge.busy && address.text.trim().length > 0
                        onClicked: page.bridge.connectAddress(address.text)
                    }
                }
            }
            Item {
                Layout.preferredWidth: Math.min(166, manual.width * 0.235)
                Layout.preferredHeight: 86
                Rectangle {
                    anchors.centerIn: parent
                    width: Math.min(112, parent.width)
                    height: width
                    radius: width / 2
                    color: "#2495caff"
                }
                Image {
                    source: "DeviceMonitor.svg"
                    sourceSize: Qt.size(104, 87)
                    width: parent.width * 0.64
                    height: width * 0.84
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.verticalCenterOffset: -8
                    Accessible.ignored: true
                }
                Image {
                    source: "DeviceLaptop.svg"
                    sourceSize: Qt.size(100, 84)
                    width: parent.width * 0.60
                    height: width * 0.84
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.verticalCenterOffset: 18
                    Accessible.ignored: true
                }
            }
        }
    }
    RowLayout {
        Layout.fillWidth: true
        Layout.topMargin: 16
        Layout.bottomMargin: 4
        spacing: 9
        Label {
            text: qsTr("附近设备")
            font.weight: Font.DemiBold
            font.pointSize: 11
        }
        Label { text: page.bridge.devices.length; opacity: 0.72; Layout.fillWidth: true }
        Label {
            visible: !page.bridge.discoveryText
            text: "\ue701"
            color: palette.accent
            font.family: "Segoe Fluent Icons"
            Accessible.ignored: true
        }
        Label {
            visible: !page.bridge.discoveryText
            text: qsTr("自动发现中")
            font.pointSize: 9
            opacity: 0.73
        }
    }
    ConnectionSection {
        id: empty
        Layout.fillWidth: true
        visible: page.bridge.devices.length === 0 || !!page.bridge.discoveryText
        heading: page.bridge.discoveryText || qsTr("正在查找允许被控制的设备…")
        topPadding: 32
        bottomPadding: 32
        contentItem: Label {
            objectName: "discoveryNotice"
            text: empty.heading
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            horizontalAlignment: Text.AlignHCenter
            opacity: 0.72
        }
    }
    Repeater {
        model: page.bridge.devices
        delegate: ConnectionSection {
            id: nearby
            required property var modelData
            readonly property bool paired: !!modelData.id && page.bridge.trustedDevices.some(d => d.id === nearby.modelData.id)
            readonly property bool current: paired && page.bridge.connected && page.bridge.peerId === modelData.id
            heading: modelData.name
            Layout.fillWidth: true
            topPadding: 16
            bottomPadding: 16
            contentItem: RowLayout {
                spacing: 16
                AbstractButton {
                    id: details
                    objectName: "nearbyDevice_" + nearby.modelData.service
                    Layout.fillWidth: true
                    enabled: nearby.paired
                    Accessible.name: enabled ? qsTr("查看 %1 的详情").arg(nearby.heading) : nearby.heading
                    Accessible.description: stateLabel.text
                    onClicked: page.deviceRequested(nearby.modelData.id)
                    Keys.onReturnPressed: click()
                    background: Rectangle {
                        radius: 4
                        color: "transparent"
                        border.width: details.visualFocus ? 2 : 0
                        border.color: details.palette.text
                    }
                    contentItem: RowLayout {
                        spacing: 14
                        Image {
                            source: "DeviceMonitor.svg"
                            sourceSize: Qt.size(48, 40)
                            Accessible.ignored: true
                        }
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 3
                            Label {
                                Layout.fillWidth: true
                                text: nearby.heading
                                textFormat: Text.PlainText
                                elide: Text.ElideRight
                                font.pointSize: 11
                                font.weight: Font.DemiBold
                                color: details.hovered ? palette.accent : page.palette.text
                            }
                            RowLayout {
                                spacing: 7
                                Rectangle {
                                    implicitWidth: 8
                                    implicitHeight: 8
                                    radius: 4
                                    color: nearby.current ? page.palette.accent : nearby.dark ? "#62d896" : "#0c914d"
                                }
                                Label {
                                    id: stateLabel
                                    color: page.palette.text
                                    text: nearby.current ? qsTr("已连接 · 已配对")
                                        : nearby.paired ? qsTr("在线 · 已配对") : qsTr("在线 · 未配对")
                                    font.pointSize: 9
                                    opacity: 0.73
                                }
                            }
                        }
                    }
                }
                Button {
                    objectName: "connectNearby_" + nearby.modelData.service
                    Layout.minimumWidth: 88
                    text: nearby.current ? (page.bridge.controlling ? qsTr("查看桌面") : qsTr("查看详情"))
                        : nearby.paired ? qsTr("连接") : qsTr("配对并连接")
                    Accessible.name: qsTr("%1 %2").arg(text).arg(nearby.heading)
                    enabled: nearby.current || !page.bridge.busy
                    onClicked: {
                        if (!nearby.paired) page.bridge.connectDevice(nearby.modelData.service)
                        else if (!nearby.current) page.bridge.connectPairedDevice(nearby.modelData.id)
                        else if (page.bridge.controlling) page.desktopRequested()
                        else page.deviceRequested(nearby.modelData.id)
                    }
                }
            }
        }
    }
}
