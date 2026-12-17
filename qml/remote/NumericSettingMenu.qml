import QtQuick
import QtQuick.Controls.FluentWinUI3
import QtQuick.Layouts

ControlMenu {
    id: root
    required property int value
    required property int minimum
    required property int maximum
    required property string settingName
    required property string unit
    property bool available: true
    signal submitted(int value)

    width: 352
    enabled: available
    onAboutToShow: slider.value = value
    onOpened: slider.forceActiveFocus(Qt.PopupFocusReason)

    function submit() {
        if (!available || !opened)
            return
        submitted(Math.round(slider.value))
    }

    contentItem: ColumnLayout {
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            Layout.margins: 12
            Layout.bottomMargin: 0

            Label {
                text: root.settingName
                font.weight: Font.DemiBold
                wrapMode: Text.Wrap
                Layout.fillWidth: true
            }
            Label {
                objectName: "settingReadout"
                text: qsTr("%1%2").arg(Math.round(slider.value)).arg(root.unit)
                font.weight: Font.DemiBold
            }
        }

        Slider {
            id: slider
            objectName: "settingSlider"
            from: root.minimum
            to: root.maximum
            stepSize: 1
            snapMode: Slider.SnapAlways
            live: true
            Accessible.name: root.settingName
            Layout.fillWidth: true
            Layout.leftMargin: 4
            Layout.rightMargin: 4

            background: Item {
                implicitHeight: 32

                Rectangle {
                    x: slider.leftPadding + slider.handle.width / 2
                    width: slider.availableWidth - slider.handle.width
                    anchors.verticalCenter: parent.verticalCenter
                    height: 4
                    radius: 2
                    color: Qt.alpha(slider.palette.text, 0.55)

                    Rectangle {
                        x: slider.mirrored ? parent.width - width : 0
                        width: slider.position * parent.width
                        height: parent.height
                        radius: parent.radius
                        color: slider.palette.accent
                    }
                }
            }

            Keys.onReturnPressed: root.submit()
            Keys.onEnterPressed: root.submit()
            Keys.onEscapePressed: root.close()
            Keys.onPressed: event => {
                if (event.key === Qt.Key_Home || event.key === Qt.Key_End) {
                    value = event.key === Qt.Key_Home ? from : to
                    event.accepted = true
                }
            }
        }

        Button {
            objectName: "applyButton"
            text: qsTr("应用")
            highlighted: true
            onClicked: root.submit()
            Layout.alignment: Qt.AlignRight
            Layout.rightMargin: 12
            Layout.bottomMargin: 12
        }
    }
}
