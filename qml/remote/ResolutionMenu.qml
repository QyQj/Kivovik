import QtQuick

SelectionMenu {
    id: root
    required property QtObject bridge
    title: qsTr("分辨率")
    inputBridge: bridge
    options: bridge.videoOptions.resolutions
    selectedValue: bridge.videoOptions.display
    available: !bridge.videoSettingsPending
    onChosen: option => root.bridge.changeVideoResolution(option.width, option.height)
}
