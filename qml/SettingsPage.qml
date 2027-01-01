pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ColumnLayout {
    id: page
    required property QtObject bridge
    spacing: 4

    component GroupTitle: Label {
        font.pointSize: 11
        font.weight: Font.DemiBold
        Layout.bottomMargin: 5
    }

    component ToggleRow: SettingRow {
        id: row
        required property string controlName
        required property bool value
        property bool available: true
        signal requested(bool enabled)

        Label { text: row.value ? qsTr("开") : qsTr("关"); Accessible.ignored: true }
        Switch {
            objectName: row.controlName
            enabled: row.available
            checked: row.value
            Accessible.name: row.heading
            Accessible.description: row.description
            onToggled: {
                row.requested(checked)
                checked = Qt.binding(() => row.value)
            }
        }
    }

    GroupTitle { text: qsTr("本机与访问权限") }
    ToggleRow {
        controlName: "startupSwitch"
        glyph: "\ue7e8"
        heading: qsTr("开机自启")
        description: qsTr("登录 Windows 后自动启动托盘程序。")
        available: !page.bridge.startupPending
        value: page.bridge.startupEnabled
        onRequested: enabled => page.bridge.setStartup(enabled)
    }
    ToggleRow {
        controlName: "listenSwitch"
        glyph: "\uea18"
        heading: qsTr("允许本机被控制")
        description: qsTr("关闭后也会停用无人值守。")
        available: !page.bridge.startupPending
        value: page.bridge.listening
        onRequested: enabled => page.bridge.setListening(enabled)
    }
    ToggleRow {
        controlName: "unattendedSwitch"
        glyph: "\ue823"
        heading: qsTr("无人值守")
        description: !page.bridge.listening ? qsTr("请先开启“允许本机被控制”。")
                   : page.bridge.busy && !value ? qsTr("断开当前连接后可开启。")
                   : qsTr("允许已授权的设备在登录前或退出托盘后连接。")
        available: !page.bridge.startupPending && (value || (page.bridge.listening && !page.bridge.busy))
        value: page.bridge.unattendedEnabled
        onRequested: enabled => page.bridge.setUnattended(enabled)
    }

    GroupTitle {
        text: qsTr("高级设置")
        Layout.topMargin: 8
    }
    SettingRow {
        id: placement
        glyph: "\ue9d9"
        heading: qsTr("连接状态位置")
        description: qsTr("选择远控窗口中信号、时长和键鼠活动的显示位置。")
        ComboBox {
            objectName: "statusPlacementBox"
            Layout.preferredWidth: 168
            Accessible.name: placement.heading
            Accessible.description: placement.description
            readonly property var placements: ["title", "floating", "bottom"]
            model: [qsTr("标题栏"), qsTr("悬浮条"), qsTr("底部状态栏")]
            currentIndex: placements.indexOf(page.bridge.statusPlacement)
            onActivated: index => page.bridge.statusPlacement = placements[index]
        }
    }
    SettingRow {
        id: shortcut
        glyph: "\ue765"
        heading: qsTr("系统快捷键透传")
        description: qsTr("选择何时将系统快捷键发送到远端。")
        ComboBox {
            objectName: "shortcutModeBox"
            Layout.preferredWidth: 168
            Accessible.name: shortcut.heading
            Accessible.description: shortcut.description
            model: [qsTr("接管时透传"), qsTr("仅全屏时透传"), qsTr("关闭")]
            currentIndex: page.bridge.shortcutMode
            onActivated: index => page.bridge.shortcutMode = index
        }
    }
    ToggleRow {
        controlName: "decodeSkippingSwitch"
        glyph: "\ue714"
        heading: qsTr("允许解码跳帧")
        description: qsTr("积压时，部分帧只用于解码参考，减少等待。")
        value: page.bridge.allowDecodeSkipping
        onRequested: enabled => page.bridge.allowDecodeSkipping = enabled
    }
    ToggleRow {
        controlName: "renderSkippingSwitch"
        glyph: "\ue7f4"
        heading: qsTr("允许渲染跳帧")
        description: qsTr("用新画面替换尚未显示的上一帧。")
        value: page.bridge.allowRenderSkipping
        onRequested: enabled => page.bridge.allowRenderSkipping = enabled
    }
}
