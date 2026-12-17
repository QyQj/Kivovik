import QtQuick
import QtQuick.Controls

ControlMenu {
    id: root
    required property QtObject bridge
    title: qsTr("外设")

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
        title: qsTr("系统快捷键透传")
        options: [{label: qsTr("接管时透传"), value: 0},
                  {label: qsTr("仅全屏时透传"), value: 1},
                  {label: qsTr("关闭"), value: 2}]
        selectedValue: root.bridge.shortcutMode
        onChosen: option => root.bridge.shortcutMode = option.value
    }
}
