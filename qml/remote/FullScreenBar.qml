import QtQuick
import QtQuick.Controls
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
