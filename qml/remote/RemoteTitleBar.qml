import QtQuick
import QtQuick.Controls.FluentWinUI3
import QtQuick.Layouts

ToolBar {
    id: bar

    required property Window targetWindow
    required property TitleBarActions quickActions
    required property bool menuOpen
    required property real statusWidth
    readonly property bool compactActions: remainingWidth < quickActions.labeledWidth + centerButton.labeledWidth + 64
    readonly property bool narrow: width < 740
    readonly property real reservedTitleWidth: narrow ? 24 : 32
    readonly property real captionWidth: narrow ? 34 : 46
    readonly property real remainingWidth: width - statusWidth - 3 * captionWidth - centerButton.Layout.rightMargin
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
            Layout.leftMargin: bar.statusWidth
            leftPadding: 10
            rightPadding: 8
            verticalAlignment: Text.AlignVCenter
            text: bar.targetWindow.title
            textFormat: Text.PlainText
            elide: Text.ElideRight
            Layout.fillWidth: true
            Layout.fillHeight: true
        }
        LayoutItemProxy { target: bar.quickActions }
        ToolButton {
            id: centerButton
            objectName: "controlCenterButton"
            enabled: bar.quickActions.enabled
            readonly property real labeledWidth: centerText.implicitWidth + 30
            readonly property bool compact: bar.remainingWidth < bar.quickActions.implicitWidth + labeledWidth + bar.reservedTitleWidth
            text: qsTr("控制中心")
            Accessible.name: text
            ToolTip.visible: compact && (hovered || visualFocus)
            ToolTip.text: text
            onClicked: bar.controlCenterRequested(centerButton)
            leftPadding: compact ? 8 : 6
            rightPadding: leftPadding
            topPadding: bar.maximized ? 8 : 4
            bottomPadding: topPadding
            implicitHeight: implicitContentHeight + topPadding + bottomPadding
            Layout.rightMargin: bar.narrow ? 4 : 8

            contentItem: RowLayout {
                spacing: 8
                Label {
                    id: centerText
                    visible: !centerButton.compact
                    text: centerButton.text
                    Accessible.ignored: true
                }
                Label {
                    text: centerButton.compact ? "\ue713" : "\ue70d"
                    font.family: "Segoe Fluent Icons"
                    font.pixelSize: centerButton.compact ? 16 : 10
                    Accessible.ignored: true
                }
            }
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
