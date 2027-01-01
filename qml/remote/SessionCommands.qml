import QtQuick
import QtQuick.Layouts

Rectangle {
    id: group

    required property bool fullScreen
    required property bool filesAvailable
    required property bool compact
    required property bool dense
    required property bool canExpand
    readonly property int toggleWidth: toggle.implicitWidth + 1
    readonly property int iconsWidth: 3 * fullScreenButton.iconWidth + 4 + (canExpand ? toggleWidth : 0)
    readonly property int labeledWidth: fullScreenButton.labeledWidth + filesButton.labeledWidth
                                        + centerButton.labeledWidth + 4 + toggleWidth
    signal filesRequested()
    signal fullScreenRequested()
    signal controlCenterRequested(Item button)
    signal labelsRequested(bool show)

    implicitHeight: 34
    implicitWidth: compact ? iconsWidth : labeledWidth
    radius: 7
    color: Qt.alpha(palette.windowText, 0.035)
    border.color: Qt.alpha(palette.windowText, 0.1)
    Accessible.role: Accessible.Grouping
    Accessible.name: qsTr("会话操作")

    RowLayout {
        anchors.centerIn: parent
        spacing: 0

        TitleBarButton {
            id: fullScreenButton
            objectName: group.fullScreen ? "exitFullScreen" : "fullScreenButton"
            text: group.fullScreen ? qsTr("退出全屏") : qsTr("全屏")
            hint: qsTr("%1 · Ctrl+Alt+Shift+X").arg(text)
            glyph: group.fullScreen ? "M3 8 H8 V3 M12 3 V8 H17 M17 12 H12 V17 M8 17 V12 H3"
                                    : "M3 8 V3 H8 M12 3 H17 V8 M17 12 V17 H12 M8 17 H3 V12"
            compact: group.compact
            dense: group.dense
            KeyNavigation.right: filesButton
            onClicked: group.fullScreenRequested()
        }
        TitleBarButton {
            id: filesButton
            objectName: "fileTransferButton"
            text: qsTr("文件传输")
            glyph: "M6 16 H3 Q2 16 2 15 V4 Q2 3 3 3 H7 L9 5 H17 Q18 5 18 6 V7 M9 10 H18 M16 8 L18 10 L16 12 M18 15 H9 M11 13 L9 15 L11 17"
            compact: group.compact
            dense: group.dense
            KeyNavigation.right: centerButton
            enabled: group.filesAvailable
            onClicked: group.filesRequested()
        }
        TitleBarButton {
            id: centerButton
            objectName: "controlCenterButton"
            text: qsTr("控制中心")
            glyph: "M2 5 H10 M14 5 H18 M2 10 H6 M10 10 H18 M2 15 H10 M14 15 H18 M10 5 a2 2 0 1 0 4 0 a2 2 0 1 0 -4 0 M6 10 a2 2 0 1 0 4 0 a2 2 0 1 0 -4 0 M10 15 a2 2 0 1 0 4 0 a2 2 0 1 0 -4 0"
            compact: group.compact
            dense: group.dense
            KeyNavigation.right: toggle
            onClicked: group.controlCenterRequested(centerButton)
            Keys.onDownPressed: click()
        }
        Rectangle {
            visible: group.canExpand
            implicitWidth: 1
            implicitHeight: 16
            color: Qt.alpha(group.palette.windowText, 0.18)
        }
        TitleBarButton {
            id: toggle
            objectName: "actionLabelToggle"
            visible: group.canExpand
            text: group.compact ? qsTr("显示图标和文字") : qsTr("仅显示图标")
            glyph: group.compact ? "M10 5 L5 10 L10 15 M16 5 L11 10 L16 15"
                                 : "M4 5 L9 10 L4 15 M10 5 L15 10 L10 15"
            compact: true
            onClicked: group.labelsRequested(group.compact)
        }
    }
}
