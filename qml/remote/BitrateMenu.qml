pragma ComponentBehavior: Bound
import QtQuick

ControlMenu {
    id: root
    required property QtObject bridge
    readonly property var options: bridge.videoOptions
    readonly property bool available: !bridge.videoSettingsPending
    inputBridge: bridge
    title: qsTr("码率")
    readonly property list<int> bitrates: [8, 14, 30]

    MenuSectionLabel { text: qsTr("码率上限") }
    Instantiator {
        model: root.bitrates
        delegate: SettingMenuItem {
            required property int modelData
            text: qsTr("%1M").arg(modelData)
            selected: root.options.bitrateMbps === modelData
            enabled: root.available
            onChosen: root.bridge.changeVideoBitrate(modelData, false)
        }
        onObjectAdded: (index, object) => root.insertItem(index + 1, object)
        onObjectRemoved: (index, object) => root.removeItem(object)
    }
    NumericSettingMenu {
        title: root.bitrates.indexOf(root.options.bitrateMbps) < 0
            ? qsTr("自定义 · %1 Mbps").arg(root.options.bitrateMbps) : qsTr("自定义码率")
        value: root.options.customMbps ?? root.options.bitrateMbps
        minimum: 1
        maximum: 100
        settingName: qsTr("自定义码率")
        unit: qsTr(" Mbps")
        available: root.available
        onSubmitted: value => root.bridge.changeVideoBitrate(value, true)
    }
}
