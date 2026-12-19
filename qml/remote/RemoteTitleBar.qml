import QtQuick
import QtQuick.Controls.FluentWinUI3
import QtQuick.Layouts

ToolBar {
    id: bar

    required property Window targetWindow
    required property bool menuOpen
    readonly property bool maximized: targetWindow.visibility === Window.Maximized
    readonly property alias dragRegion: title
    readonly property alias maximizeButton: maximize
    signal controlCenterRequested(Item button)

    implicitHeight: Math.max(maximized ? 40 : 32, titleRow.implicitHeight)
    topPadding: 0
    bottomPadding: 0
    leftPadding: 0
    rightPadding: 0

    function toggleMaximized() {
        if (maximized)
            targetWindow.showNormal()
        else
            targetWindow.showMaximized()
    }

    RowLayout {
        id: titleRow
        anchors.fill: parent
        spacing: 0
        opacity: bar.targetWindow.active || bar.menuOpen ? 1 : 0.65

        Label {
            id: title
            leftPadding: 16
            rightPadding: 8
            verticalAlignment: Text.AlignVCenter
            text: bar.targetWindow.title
            textFormat: Text.PlainText
            elide: Text.ElideRight
            Layout.fillWidth: true
            Layout.fillHeight: true
        }
        ToolButton {
            id: centerButton
            objectName: "controlCenterButton"
            text: qsTr("控制中心")
            onClicked: bar.controlCenterRequested(centerButton)
            topPadding: bar.maximized ? 8 : 4
            bottomPadding: topPadding
            implicitHeight: implicitContentHeight + topPadding + bottomPadding
            Layout.rightMargin: 8

            contentItem: RowLayout {
                spacing: 8
                Label {
                    text: centerButton.text
                    Accessible.ignored: true
                }
                Label {
                    text: "\ue70d"
                    font.family: "Segoe Fluent Icons"
                    font.pixelSize: 10
                    Accessible.ignored: true
                }
            }
        }
        CaptionButton {
            text: "\ue921"
            Accessible.name: qsTr("最小化")
            onClicked: bar.targetWindow.showMinimized()
            Layout.fillHeight: true
        }
        CaptionButton {
            id: maximize
            text: bar.maximized ? "\ue923" : "\ue922"
            Accessible.name: bar.maximized ? qsTr("还原") : qsTr("最大化")
            onClicked: bar.toggleMaximized()
            Layout.fillHeight: true
        }
        CaptionButton {
            text: "\ue8bb"
            closeAction: true
            Accessible.name: qsTr("关闭")
            onClicked: bar.targetWindow.close()
            Layout.fillHeight: true
        }
    }
}
