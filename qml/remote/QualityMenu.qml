pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls

ControlMenu {
    id: root
    required property QtObject bridge
    readonly property var options: bridge.videoOptions
    readonly property bool available: !bridge.videoSettingsPending
    title: qsTr("画质")

    MenuSectionLabel { text: qsTr("码率上限") }
    SettingMenuItem {
        text: qsTr("8M")
        selected: root.options.bitrateMbps === 8
        enabled: root.available
        onChosen: root.bridge.changeVideoBitrate(8, false)
    }
    SettingMenuItem {
        text: qsTr("14M")
        selected: root.options.bitrateMbps === 14
        enabled: root.available
        onChosen: root.bridge.changeVideoBitrate(14, false)
    }
    SettingMenuItem {
        text: qsTr("30M")
        selected: root.options.bitrateMbps === 30
        enabled: root.available
        onChosen: root.bridge.changeVideoBitrate(30, false)
    }
    NumericSettingMenu {
        title: [8, 14, 30].indexOf(root.options.bitrateMbps) < 0
            ? qsTr("自定义 · %1 Mbps").arg(root.options.bitrateMbps) : qsTr("自定义码率")
        value: root.options.customMbps ?? root.options.bitrateMbps
        minimum: 1
        maximum: 100
        settingName: qsTr("自定义码率")
        unit: qsTr(" Mbps")
        available: root.available
        onSubmitted: value => root.bridge.changeVideoBitrate(value, true)
    }
    MenuSeparator {}
    MenuSectionLabel { text: qsTr("帧率上限 · 当前 %1 FPS").arg(root.options.frameRate) }
    SettingMenuItem {
        text: qsTr("30 FPS")
        selected: root.options.frameRate === 30
        enabled: root.available && root.options.canSelectFrameRate
                 && 30 >= root.options.minFrameRate && 30 <= root.options.maxFrameRate
        onChosen: root.bridge.changeVideoFrameRate(30)
    }
    SettingMenuItem {
        text: qsTr("60 FPS")
        selected: root.options.frameRate === 60
        enabled: root.available && root.options.canSelectFrameRate
                 && 60 >= root.options.minFrameRate && 60 <= root.options.maxFrameRate
        onChosen: root.bridge.changeVideoFrameRate(60)
    }
    SettingMenuItem {
        text: qsTr("90 FPS")
        selected: root.options.frameRate === 90
        enabled: root.available && root.options.canSelectFrameRate
                 && 90 >= root.options.minFrameRate && 90 <= root.options.maxFrameRate
        onChosen: root.bridge.changeVideoFrameRate(90)
    }
    SettingMenuItem {
        text: qsTr("120 FPS")
        selected: root.options.frameRate === 120
        enabled: root.available && root.options.canSelectFrameRate
                 && 120 >= root.options.minFrameRate && 120 <= root.options.maxFrameRate
        onChosen: root.bridge.changeVideoFrameRate(120)
    }
    SettingMenuItem {
        text: qsTr("144 FPS")
        selected: root.options.frameRate === 144
        enabled: root.available && root.options.canSelectFrameRate
                 && 144 >= root.options.minFrameRate && 144 <= root.options.maxFrameRate
        onChosen: root.bridge.changeVideoFrameRate(144)
    }
    MenuSeparator {}
    SelectionMenu {
        title: qsTr("色度采样")
        options: [{label: qsTr("4:2:0"), value: false}, {label: qsTr("4:4:4（H.264 硬件）"), value: true}]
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
