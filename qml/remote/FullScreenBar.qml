import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ToolBar {
    id: bar
    required property bool released
    signal resumeRequested()
    signal exitRequested()
    signal menuRequested(Item button)
    hoverEnabled: true
    implicitWidth: actions.implicitWidth + leftPadding + rightPadding
    implicitHeight: actions.implicitHeight + topPadding + bottomPadding
    RowLayout {
        id: actions
        anchors.fill: parent
        spacing: 4
        ToolButton {
            id: menuButton
            text: qsTr("控制中心")
            onClicked: bar.menuRequested(menuButton)
        }
        ToolButton {
            objectName: "resumeInput"
            text: qsTr("继续接管")
            visible: bar.released
            onClicked: bar.resumeRequested()
        }
        ToolButton {
            objectName: "exitFullScreen"
            text: qsTr("退出全屏")
            onClicked: bar.exitRequested()
        }
    }
}
