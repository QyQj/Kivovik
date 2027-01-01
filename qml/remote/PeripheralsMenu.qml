import QtQuick
import QtQuick.Controls

ControlMenu {
    id: root
    required property QtObject bridge
    readonly property bool canPlayAudio: bridge.controlling && bridge.audioAllowed && !bridge.videoOptions.signInDesktop
    title: qsTr("键鼠与声音")

    SelectionMenu {
        title: qsTr("鼠标模式")
        options: [{label: qsTr("自动切换"), value: 0},
                  {label: qsTr("桌面指针"), value: 1},
                  {label: qsTr("游戏鼠标"), value: 2}]
        selectedValue: root.bridge.preferredMouseMode
        available: root.bridge.controlling
        onChosen: option => root.bridge.preferredMouseMode = option.value
    }
    SelectionMenu {
        title: qsTr("鼠标显示方式")
        options: [{label: qsTr("传输被控端鼠标"), value: 0}, {label: qsTr("控制端绘制鼠标"), value: 1}]
        selectedValue: root.bridge.cursorRendering
        available: !root.bridge.videoSettingsPending && root.bridge.videoOptions.canRenderLocalCursor
        onChosen: option => root.bridge.changeCursorRendering(option.value === 1)
    }
    NumericSettingMenu {
        title: qsTr("游戏鼠标速度 · %1%").arg(root.bridge.gameMouseSpeedPercent)
        value: root.bridge.gameMouseSpeedPercent
        minimum: 10
        maximum: 300
        settingName: qsTr("游戏鼠标速度")
        unit: qsTr("%")
        onSubmitted: value => root.bridge.gameMouseSpeedPercent = value
    }
    SettingMenuItem {
        text: qsTr("恢复鼠标速度 100%")
        checkable: false
        enabled: root.bridge.gameMouseSpeedPercent !== 100
        onChosen: root.bridge.gameMouseSpeedPercent = 100
    }
    SelectionMenu {
        title: root.bridge.cursorTurnAvailable ? qsTr("游戏右键转向") : qsTr("游戏右键转向（需更新被控端）")
        options: [{label: root.bridge.rawTurnAvailable ? qsTr("原始相对位移") : qsTr("原始相对位移（需更新被控端）"),
                   value: 3, enabled: root.bridge.rawTurnAvailable},
                  {label: qsTr("控制端速度曲线"), value: 2}]
        selectedValue: root.bridge.cursorTurnAvailable ? root.bridge.gameTurnMode : -1
        available: root.bridge.controlling && root.bridge.cursorTurnAvailable
        onChosen: option => root.bridge.gameTurnMode = option.value
    }
    SelectionMenu {
        title: qsTr("系统快捷键透传")
        options: [{label: qsTr("接管时透传"), value: 0},
                  {label: qsTr("仅全屏时透传"), value: 1},
                  {label: qsTr("关闭"), value: 2}]
        selectedValue: root.bridge.shortcutMode
        onChosen: option => root.bridge.shortcutMode = option.value
    }
    MenuSeparator {}
    MenuItem {
        text: root.bridge.audioStatus
        enabled: false
    }
    MenuItem {
        objectName: "playSystemAudio"
        text: qsTr("播放对方的系统声音")
        enabled: root.canPlayAudio
        checkable: true
        checked: root.bridge.audioRequested
        onTriggered: root.bridge.requestAudio(checked)
    }
    SelectionMenu {
        title: qsTr("首选音质")
        enabled: root.canPlayAudio && root.bridge.adaptiveAudio
        selectedValue: root.bridge.audioPreference
        options: [{label: qsTr("流畅 · 64 kbps"), value: 0},
                  {label: qsTr("标准 · 128 kbps"), value: 1},
                  {label: qsTr("高品质 · 256 kbps"), value: 2}]
        onChosen: option => root.bridge.selectAudioQuality(option.value)
    }
}
