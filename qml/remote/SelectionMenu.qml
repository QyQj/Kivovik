pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls

ControlMenu {
    id: root
    required property var options
    required property var selectedValue
    property bool available: true
    signal chosen(var option)

    Instantiator {
        model: root.options
        delegate: SettingMenuItem {
            required property var modelData
            text: modelData.label
            selected: modelData.value === root.selectedValue
            enabled: root.available && modelData.enabled !== false
            onChosen: root.chosen(modelData)
        }
        onObjectAdded: (index, object) => root.insertItem(index, object)
        onObjectRemoved: (index, object) => root.removeItem(object)
    }
}
