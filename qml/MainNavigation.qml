pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.FluentWinUI3
import QtQuick.Layouts

ColumnLayout {
    id: nav
    required property QtObject bridge
    required property string section
    required property string selectedId
    required property bool compact
    property bool expanded: true
    signal toggleRequested(Item trigger)
    signal navigate(string section, string deviceId)
    readonly property bool dark: palette.window.hslLightness < 0.5
    readonly property string localState: bridge.unattendedEnabled ? qsTr("本机 · 无人值守")
                                        : bridge.listening ? qsTr("本机 · 允许被控制") : qsTr("本机 · 未开启被控")
    spacing: 4
    Accessible.role: Accessible.Grouping
    Accessible.name: qsTr("主导航")

    function focusToggle() {
        toggle.forceActiveFocus(Qt.TabFocusReason)
    }

    component Entry: AbstractButton {
        id: entry
        required property string glyph
        property bool selected: false
        property bool group: false
        property bool device: false
        property bool online: false
        property bool connected: false
        Layout.fillWidth: true
        implicitHeight: 40
        leftPadding: device ? 26 : 0
        rightPadding: nav.compact ? 0 : 14
        Accessible.name: text
        Accessible.selected: selected
        Accessible.description: !device ? "" : connected ? qsTr("已连接") : online ? qsTr("在线") : qsTr("未发现")
        ToolTip.visible: (hovered || visualFocus) && (nav.compact || device)
        ToolTip.text: device ? qsTr("%1 · %2").arg(text).arg(Accessible.description) : text
        Keys.onReturnPressed: click()

        background: Rectangle {
            radius: 5
            color: entry.pressed || entry.selected ? (nav.dark ? "#17ffffff" : "#1112294c")
                 : entry.hovered ? (nav.dark ? "#0dffffff" : "#09121b30") : "transparent"
            border.width: entry.visualFocus ? 2 : 0
            border.color: entry.palette.text
            Rectangle {
                visible: entry.selected
                anchors.verticalCenter: parent.verticalCenter
                width: 3
                height: 18
                radius: 1.5
                color: entry.palette.accent
            }
        }
        contentItem: RowLayout {
            spacing: 4
            Label {
                Layout.preferredWidth: entry.device ? 28 : 40
                horizontalAlignment: Text.AlignHCenter
                text: entry.glyph
                font.family: "Segoe Fluent Icons"
                font.pixelSize: entry.device ? 15 : 17
                Accessible.ignored: true
            }
            Label {
                Layout.fillWidth: true
                visible: !nav.compact
                text: entry.text
                textFormat: Text.PlainText
                elide: Text.ElideRight
                Accessible.ignored: true
            }
            Label {
                visible: entry.group && !nav.compact
                text: nav.bridge.trustedDevices.length
                opacity: 0.72
                Layout.rightMargin: 8
            }
            Label {
                visible: entry.group && !nav.compact
                text: nav.expanded ? "\ue70e" : "\ue70d"
                font.family: "Segoe Fluent Icons"
                font.pixelSize: 11
                Accessible.ignored: true
            }
            Rectangle {
                visible: entry.device
                implicitWidth: 8
                implicitHeight: 8
                radius: 4
                color: entry.connected ? entry.palette.accent : entry.online ? (nav.dark ? "#62d896" : "#0c914d") : "#818794"
            }
        }
    }

    ToolButton {
        id: toggle
        objectName: "navigationToggle"
        Layout.preferredWidth: 40
        Layout.preferredHeight: 40
        Layout.bottomMargin: 6
        text: "\ue700"
        font.family: "Segoe Fluent Icons"
        font.pixelSize: 18
        Accessible.name: nav.compact ? qsTr("展开导航") : qsTr("收起导航")
        ToolTip.text: Accessible.name
        ToolTip.visible: hovered || visualFocus
        onClicked: nav.toggleRequested(toggle)
    }
    Entry {
        objectName: "discoveryButton"
        glyph: "\ue81d"
        text: qsTr("发现")
        selected: nav.section === "discovery"
        onClicked: nav.navigate("discovery", "")
    }
    Entry {
        id: pairedGroup
        objectName: "pairedGroupButton"
        glyph: "\ue975"
        text: qsTr("已配对设备")
        group: true
        selected: nav.section === "device" && (!nav.expanded || nav.compact)
        Accessible.expandable: true
        Accessible.expanded: nav.expanded && !nav.compact
        onClicked: {
            if (nav.compact) {
                nav.expanded = true
                nav.toggleRequested(pairedGroup)
            } else {
                nav.expanded = !nav.expanded
            }
        }
    }

    ScrollView {
        id: devices
        Layout.fillWidth: true
        Layout.fillHeight: true
        visible: !nav.compact && nav.expanded
        clip: true
        contentWidth: availableWidth
        ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
        ColumnLayout {
            width: devices.availableWidth
            spacing: 2
            Label {
                Layout.alignment: Qt.AlignHCenter
                Layout.topMargin: 12
                text: qsTr("还没有配对设备")
                visible: !nav.bridge.trustedDevices.length
                opacity: 0.72
            }
            Repeater {
                model: nav.bridge.trustedDevices
                delegate: Entry {
                    id: peer
                    required property var modelData
                    objectName: "pairedDevice_" + modelData.id
                    glyph: "\ue7f4"
                    text: modelData.name
                    device: true
                    connected: nav.bridge.connected && !!modelData.id && nav.bridge.peerId === modelData.id
                    online: !!modelData.id && nav.bridge.devices.some(d => d.id === peer.modelData.id)
                    selected: nav.section === "device" && nav.selectedId === modelData.id
                    onClicked: nav.navigate("device", modelData.id)
                    onActiveFocusChanged: {
                        if (!activeFocus) return
                        const list = devices.contentItem as Flickable
                        if (y < list.contentY) list.contentY = y
                        else if (y + height > list.contentY + list.height) list.contentY = y + height - list.height
                    }
                }
            }
        }
    }

    Item { Layout.fillHeight: true; visible: !devices.visible }
    Rectangle {
        Layout.fillWidth: true
        implicitHeight: 1
        color: nav.dark ? "#16ffffff" : "#1a151d33"
    }
    AbstractButton {
        id: local
        objectName: "localSettingsButton"
        visible: !nav.compact
        Layout.fillWidth: true
        padding: 8
        Accessible.name: qsTr("查看本机设置，%1，%2").arg(nav.bridge.computerName).arg(nav.localState)
        onClicked: nav.navigate("settings", "")
        Keys.onReturnPressed: click()
        background: Rectangle {
            color: local.hovered ? (nav.dark ? "#0dffffff" : "#09121b30") : "transparent"
            border.width: local.visualFocus ? 2 : 0
            border.color: local.palette.text
            radius: 5
        }
        contentItem: RowLayout {
            spacing: 10
            Image {
                source: "DeviceLaptop.svg"
                sourceSize: Qt.size(42, 35)
                Accessible.ignored: true
            }
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 3
                Label {
                    Layout.fillWidth: true
                    text: nav.bridge.computerName
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    font.weight: Font.DemiBold
                }
                Label {
                    text: nav.localState
                    opacity: 0.73
                    font.pointSize: 9
                }
            }
        }
    }
    Entry {
        objectName: "settingsButton"
        glyph: "\ue713"
        text: qsTr("设置")
        selected: nav.section === "settings"
        onClicked: nav.navigate("settings", "")
    }
}
