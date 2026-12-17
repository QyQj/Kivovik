import QtQuick
import QtQuick.Controls

ControlMenu {
    id: root
    required property QtObject bridge
    readonly property var options: bridge.videoOptions
    readonly property var appliedCodec: options.codecs.find(option => option.value === options.codec)
    title: qsTr("编码")

    SelectionMenu {
        title: qsTr("编码格式")
        options: [
            {label: root.options.automaticCodec && root.appliedCodec
                ? qsTr("自动（%1）").arg(root.appliedCodec.label) : qsTr("自动"), value: -1},
            ...root.options.codecs
        ]
        selectedValue: root.options.automaticCodec ? -1 : root.options.codec
        available: !root.bridge.videoSettingsPending && !root.options.chroma444
        onChosen: option => root.bridge.changeVideoCodec(option.value)
    }
    SelectionMenu {
        title: qsTr("编码方式")
        options: [
            {label: qsTr("硬件优先"), value: 0},
            {label: qsTr("软件编码"), value: 2, enabled: root.options.codecs.some(option => option.software)}
        ]
        selectedValue: root.options.preference
        available: !root.bridge.videoSettingsPending && !root.options.chroma444
        onChosen: option => root.bridge.changeVideoEncoder(option.value)
    }
}
