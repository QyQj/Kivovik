import QtQuick
import QtQuick.Controls.FluentWinUI3
import QtQuick.Layouts

ToolBar {
    id: bar

    required property Window targetWindow
    required property TitleBarActions quickActions
    required property bool menuOpen
    required property real statusWidth
    readonly property bool narrow: width <= 900
    readonly property real captionWidth: narrow ? 32 : 46
    readonly property real statusX: statusSlot.x
    readonly property bool maximized: targetWindow.visibility === Window.Maximized
    readonly property Item dragRegion: quickActions.dragRegion
    readonly property alias maximizeButton: maximize

    implicitHeight: 48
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
        anchors.fill: parent
        spacing: 0
        opacity: bar.targetWindow.active || bar.menuOpen ? 1 : 0.65

        Image {
            Layout.leftMargin: bar.narrow ? 6 : 12
            source: Qt.resolvedUrl(".").toString().startsWith("qrc:") ? "qrc:/assets/Kivovik.svg" : "../../assets/Kivovik.svg"
            sourceSize: Qt.size(18, 18)
            Accessible.ignored: true
        }
        Label {
            id: peer
            Layout.leftMargin: bar.narrow ? 5 : 8
            Layout.rightMargin: bar.narrow ? 5 : 10
            Layout.maximumWidth: bar.narrow ? 52 : Math.min(144, bar.width * 0.08)
            text: bar.quickActions.bridge.peerName
            textFormat: Text.PlainText
            font.weight: Font.DemiBold
            elide: Text.ElideRight
            ToolTip.visible: truncated && hover.hovered
            ToolTip.delay: 350
            ToolTip.text: text
            HoverHandler { id: hover }
        }
        Item {
            id: statusSlot
            Layout.preferredWidth: bar.statusWidth
        }
        Rectangle {
            visible: bar.statusWidth > 0 && bar.quickActions.screenTabs.available
            Layout.leftMargin: bar.narrow ? 4 : 10
            Layout.rightMargin: bar.narrow ? 4 : 10
            implicitWidth: 1
            implicitHeight: 20
            color: Qt.alpha(bar.palette.windowText, 0.16)
        }
        LayoutItemProxy {
            target: bar.quickActions
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            Layout.fillHeight: true
            Layout.rightMargin: bar.narrow ? 4 : 8
        }
        CaptionButton {
            Layout.preferredWidth: bar.captionWidth
            text: "\ue921"
            Accessible.name: qsTr("最小化")
            onClicked: bar.targetWindow.showMinimized()
            Layout.fillHeight: true
        }
        CaptionButton {
            id: maximize
            Layout.preferredWidth: bar.captionWidth
            text: bar.maximized ? "\ue923" : "\ue922"
            Accessible.name: bar.maximized ? qsTr("还原") : qsTr("最大化")
            onClicked: bar.toggleMaximized()
            Layout.fillHeight: true
        }
        CaptionButton {
            Layout.preferredWidth: bar.captionWidth
            text: "\ue8bb"
            closeAction: true
            Accessible.name: qsTr("关闭")
            onClicked: bar.targetWindow.close()
            Layout.fillHeight: true
        }
    }
}
