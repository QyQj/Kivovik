import QtQuick
import QtQuick.Controls

MenuItem {
    id: item
    property bool selected: false
    signal chosen()
    checkable: true
    autoExclusive: false
    checked: selected
    onTriggered: {
        checked = Qt.binding(() => item.selected)
        chosen()
    }
    down: clickArea.pressed && clickArea.containsMouse

    MouseArea {
        id: clickArea
        anchors.fill: parent
        onClicked: item.chosen()
    }

    Keys.onReturnPressed: event => {
        event.accepted = true
        item.chosen()
    }
    Keys.onEnterPressed: event => {
        event.accepted = true
        item.chosen()
    }
    Keys.onSpacePressed: event => {
        event.accepted = true
        item.chosen()
    }
}
