pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.FluentWinUI3
import QtQuick.Layouts

ColumnLayout {
    id: header
    required property QtObject bridge
    signal closeRequested()
    spacing: 4

    RowLayout {
        Layout.fillWidth: true
        Layout.leftMargin: 12
        Layout.rightMargin: 4
        Label {
            Layout.fillWidth: true
            text: qsTr("控制中心")
            font.weight: Font.DemiBold
            font.pixelSize: 16
            Accessible.role: Accessible.Heading
        }
        TitleBarButton {
            compact: true
            glyph: "M4 4 L16 16 M16 4 L4 16"
            text: qsTr("关闭控制中心")
            onClicked: header.closeRequested()
        }
    }
    Label {
        Layout.leftMargin: 12
        text: qsTr("连接状态位置")
        opacity: 0.76
        font.pixelSize: 12
    }

    component Placement: TitleBarButton {
        id: choice
        required property string value
        objectName: "placement_" + value
        Layout.fillWidth: true
        compact: false
        checked: header.bridge.statusPlacement === value
        Accessible.role: Accessible.RadioButton
        Accessible.checked: checked
        onClicked: header.bridge.statusPlacement = value
        Rectangle {
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.bottom: parent.bottom
            width: 22
            height: 3
            radius: 1.5
            visible: choice.checked
            color: choice.palette.accent
        }
    }

    RowLayout {
        Layout.fillWidth: true
        Layout.leftMargin: 6
        Layout.rightMargin: 6
        Layout.bottomMargin: 6
        spacing: 2
        Placement {
            value: "title"
            text: qsTr("标题栏")
            glyph: "M2 4 Q2 3 3 3 H17 Q18 3 18 4 V16 Q18 17 17 17 H3 Q2 17 2 16 Z M2 7 H18"
            KeyNavigation.right: floating
        }
        Placement {
            id: floating
            value: "floating"
            text: qsTr("悬浮条")
            glyph: "M2 4 Q2 3 3 3 H17 Q18 3 18 4 V16 Q18 17 17 17 H3 Q2 17 2 16 Z M6 8 H14 V12 H6 Z"
            KeyNavigation.right: bottomChoice
        }
        Placement {
            id: bottomChoice
            value: "bottom"
            text: qsTr("底部")
            glyph: "M2 4 Q2 3 3 3 H17 Q18 3 18 4 V16 Q18 17 17 17 H3 Q2 17 2 16 Z M2 13 H18"
        }
    }
}
