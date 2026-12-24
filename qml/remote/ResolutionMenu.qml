import QtQuick

SelectionMenu {
    id: root
    required property QtObject bridge
    title: qsTr("分辨率")
    inputBridge: bridge
    options: bridge.videoOptions.virtualDisplay
             ? [{label: qsTr("恢复原屏幕"), value: "restore", width: 0, height: 0}]
             : bridge.videoOptions.resolutions
    selectedValue: bridge.videoOptions.display
    available: !bridge.videoSettingsPending
    onChosen: option => root.bridge.changeVideoResolution(option.width, option.height)
}
