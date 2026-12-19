pragma ComponentBehavior: Bound
import QtQuick

ControlMenu {
    id: root
    required property QtObject bridge
    readonly property var options: bridge.videoOptions
    readonly property bool available: !bridge.videoSettingsPending
    inputBridge: bridge
    title: qsTr("帧率")

    MenuSectionLabel { text: qsTr("帧率上限 · 当前 %1 FPS").arg(root.options.frameRate) }
    Instantiator {
        model: [30, 60, 90, 120, 144]
        delegate: SettingMenuItem {
            required property int modelData
            text: qsTr("%1 FPS").arg(modelData)
            selected: root.options.frameRate === modelData
            enabled: root.available && root.options.canSelectFrameRate
                     && modelData >= root.options.minFrameRate && modelData <= root.options.maxFrameRate
            onChosen: root.bridge.changeVideoFrameRate(modelData)
        }
        onObjectAdded: (index, object) => root.insertItem(index + 1, object)
        onObjectRemoved: (index, object) => root.removeItem(object)
    }
}
