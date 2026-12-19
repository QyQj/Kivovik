import QtQuick
import QtQuick.Controls.FluentWinUI3
import QtQuick.Layouts

ToolBar {
    id: bar
    required property bool released
    required property TitleBarActions quickActions
    readonly property real otherControlsWidth: leftPadding + rightPadding + 2 * actions.spacing
                                               + menuButton.implicitWidth + resumeButton.implicitWidth
    signal resumeRequested()
    signal menuRequested(Item button)
    hoverEnabled: true
    leftPadding: 8
    rightPadding: 8
    topPadding: 4
    bottomPadding: 4
    background: FloatingPanel {
        topLeftRadius: 0
        topRightRadius: 0
    }
    implicitWidth: actions.implicitWidth + leftPadding + rightPadding
    implicitHeight: actions.implicitHeight + topPadding + bottomPadding
    RowLayout {
        id: actions
        anchors.fill: parent
        spacing: 4
        LayoutItemProxy { target: bar.quickActions }
        ToolButton {
            id: menuButton
            text: qsTr("控制中心")
            onClicked: bar.menuRequested(menuButton)
        }
        ToolButton {
            id: resumeButton
            objectName: "resumeInput"
            text: qsTr("继续接管")
            visible: bar.released
            onClicked: bar.resumeRequested()
        }
    }
}
