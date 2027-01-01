import QtQuick

SelectionMenu {
    id: root
    required property QtObject bridge
    readonly property bool canChange: bridge.videoOptions.resolutions.length > 0
                                      && (bridge.videoOptions.canChangeResolution !== false
                                          || (!!bridge.videoOptions.virtualDisplay && bridge.videoOptions.canConfigureVirtual !== false))
    readonly property bool loginPrimary: !!bridge.videoOptions.signInDesktop && !!bridge.videoOptions.screens?.length
    readonly property var mode: bridge.videoOptions.resolutions.find(option => option.value === bridge.videoOptions.display)
    readonly property string displayText: {
        if (loginPrimary) return qsTr("主屏")
        if (mode && mode.width === 0 && mode.height === 0) return qsTr("跟随被控机")
        return mode?.label || bridge.videoOptions.display || qsTr("—")
    }
    title: qsTr("分辨率")
    inputBridge: bridge
    options: bridge.videoOptions.virtualDisplay
             ? [{label: bridge.videoOptions.virtualCount > 1 ? qsTr("恢复全部原屏幕") : qsTr("恢复原屏幕"),
                 value: "restore", width: 0, height: 0}]
             : bridge.videoOptions.resolutions
    selectedValue: bridge.videoOptions.display
    available: !bridge.videoSettingsPending
    onChosen: option => root.bridge.changeVideoResolution(option.width, option.height)
}
