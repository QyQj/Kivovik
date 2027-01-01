import QtQuick
import QtQuick.Controls.FluentWinUI3
import QtQuick.Layouts

ToolBar {
    id: bar

    required property bool released
    required property TitleBarActions quickActions
    property alias pinned: pin.checked
    signal resumeRequested()

    hoverEnabled: true
    leftPadding: 8
    rightPadding: 8
    topPadding: 5
    bottomPadding: 5
    implicitWidth: Math.min(parent.width - 12, quickActions.preferredWidth + leftPadding + rightPadding
                            + pin.implicitWidth + actions.spacing + (released ? resumeButton.implicitWidth + actions.spacing : 0))
    implicitHeight: 34 + topPadding + bottomPadding
    background: FloatingPanel {
        topLeftRadius: 0
        topRightRadius: 0
    }

    RowLayout {
        id: actions
        anchors.fill: parent
        spacing: 6

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true
            LayoutItemProxy {
                anchors.fill: parent
                target: bar.quickActions
            }
        }
        TitleBarButton {
            id: pin
            objectName: "pinFullScreenBar"
            checkable: true
            compact: true
            text: checked ? qsTr("取消固定工具栏") : qsTr("固定工具栏")
            glyph: "M11 2 L18 9 L15 10 L11 14 L11 17 L3 9 L6 9 L10 5 Z M7 13 L2 18"
            Rectangle {
                anchors.bottom: parent.bottom
                anchors.horizontalCenter: parent.horizontalCenter
                width: 20
                height: 3
                radius: 1.5
                visible: pin.checked
                color: pin.palette.highlight
            }
        }
        ToolButton {
            id: resumeButton
            objectName: "resumeInput"
            text: qsTr("继续接管")
            visible: bar.released
            ToolTip.visible: hovered || visualFocus
            ToolTip.delay: 350
            ToolTip.text: qsTr("继续接管 · 按 F12 释放键鼠")
            Keys.onReturnPressed: click()
            Keys.onEnterPressed: click()
            onClicked: bar.resumeRequested()
        }
    }
}
