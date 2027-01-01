import QtQuick

ControlMenu {
    id: root
    required property QtObject bridge
    readonly property var options: bridge.videoOptions
    readonly property bool available: !bridge.videoSettingsPending
    title: qsTr("画质与编码")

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
    SettingMenuItem {
        text: qsTr("允许编码跳帧")
        selected: root.options.allowEncodeSkipping
        enabled: root.available && root.options.canSelectEncodeSkipping
        onChosen: root.bridge.changeEncodeSkipping(!root.options.allowEncodeSkipping)
    }
    SettingMenuItem {
        text: qsTr("允许解码跳帧")
        selected: root.bridge.allowDecodeSkipping
        onChosen: root.bridge.allowDecodeSkipping = !root.bridge.allowDecodeSkipping
    }
    SettingMenuItem {
        text: qsTr("允许渲染跳帧")
        selected: root.bridge.allowRenderSkipping
        onChosen: root.bridge.allowRenderSkipping = !root.bridge.allowRenderSkipping
    }
    SelectionMenu {
        title: qsTr("桌面采集")
        options: root.options.canUseWgc || root.options.canUseDxgi
                 ? [{label: qsTr("Windows Graphics Capture (WGC)"), value: 0, enabled: root.options.canUseWgc},
                    {label: qsTr("DXGI 桌面复制"), value: 1, enabled: root.options.canUseDxgi}]
                 : [{label: qsTr("GDI 软件采集"), value: 0, enabled: false}]
        selectedValue: root.options.capture
        available: !root.bridge.videoSettingsPending
        onChosen: option => root.bridge.changeCaptureBackend(option.value)
    }
    EncoderMenu { bridge: root.bridge }
}
