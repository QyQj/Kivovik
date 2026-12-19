import QtQuick

ControlMenu {
    id: root
    required property QtObject bridge
    readonly property var options: bridge.videoOptions
    readonly property bool available: !bridge.videoSettingsPending
    title: qsTr("画质")

    SelectionMenu {
        title: qsTr("色度采样")
        options: [{label: qsTr("4:2:0"), value: false}, {label: qsTr("4:4:4"), value: true}]
        selectedValue: root.options.chroma444
        available: root.available && root.options.canSelectChroma444
        onChosen: option => root.bridge.changeVideoChroma(option.value)
    }
    SettingMenuItem {
        text: qsTr("静止区域优先")
        selected: root.options.roiEnabled
        enabled: root.available && root.options.canUseAmfRoi
        onChosen: root.bridge.changeVideoRoi(!root.options.roiEnabled)
    }
}
