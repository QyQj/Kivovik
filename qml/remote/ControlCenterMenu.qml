pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls

ControlMenu {
    id: root
    required property QtObject bridge
    required property Window targetWindow
    readonly property var options: bridge.videoOptions
    readonly property bool settingsAvailable: bridge.controlling && options.codecs.length > 0
    title: qsTr("控制中心")
    modal: true
    signal toggleFullScreenRequested()
    signal filesRequested()
    property QtObject outsideTap: null
    property bool showSettingsStatus: false
    onAboutToShow: {
        showSettingsStatus = bridge.videoSettingsPending
        bridge.release()
        if (!outsideTap)
            outsideTap = outsideTapComponent.createObject(Overlay.overlay)
    }
    onClosed: clearOutsideTap()
    Component.onDestruction: clearOutsideTap()

    function clearOutsideTap() {
        if (outsideTap) {
            outsideTap.destroy()
            outsideTap = null
        }
    }

    Component {
        id: outsideTapComponent
        TapHandler {
            acceptedButtons: Qt.AllButtons
            onTapped: if (!root.containsOverlayPoint(point.position)) root.dismiss()
        }
    }

    MenuSectionLabel {
        text: root.bridge.videoSettingsPending ? qsTr("正在应用…")
              : root.bridge.videoSettingsNotice ? qsTr("设置未应用") : qsTr("设置已应用")
        visible: root.showSettingsStatus
        height: root.showSettingsStatus ? Math.ceil(font.pixelSize * 1.5) + topPadding + bottomPadding : 0
    }
    QualityMenu { bridge: root.bridge; enabled: root.settingsAvailable }
    SelectionMenu {
        title: qsTr("显示")
        enabled: root.settingsAvailable
        options: root.options.resolutions
        selectedValue: root.options.display
        available: !root.bridge.videoSettingsPending
        onChosen: option => root.bridge.changeVideoResolution(option.width, option.height)
    }
    SelectionMenu {
        title: qsTr("桌面采集")
        enabled: root.settingsAvailable
        options: [{label: qsTr("Windows Graphics Capture (WGC)"), value: 0},
                  {label: qsTr("DXGI 桌面复制"), value: 1, enabled: root.options.canUseDxgi}]
        selectedValue: root.options.capture
        available: !root.bridge.videoSettingsPending
        onChosen: option => root.bridge.changeCaptureBackend(option.value)
    }
    EncoderMenu { bridge: root.bridge; enabled: root.settingsAvailable }
    PeripheralsMenu { bridge: root.bridge }
    ControlMenu {
        title: qsTr("声音")
        MenuItem {
            text: root.bridge.audioStatus
            enabled: false
        }
        MenuItem {
            objectName: "playSystemAudio"
            text: qsTr("播放对方的系统声音")
            enabled: root.bridge.controlling && root.bridge.audioAllowed
            checkable: true
            checked: root.bridge.audioRequested
            onTriggered: root.bridge.requestAudio(checked)
        }
        SelectionMenu {
            title: qsTr("首选音质")
            enabled: root.bridge.controlling && root.bridge.audioAllowed && root.bridge.adaptiveAudio
            selectedValue: root.bridge.audioPreference
            options: [{label: qsTr("流畅 · 64 kbps"), value: 0},
                      {label: qsTr("标准 · 128 kbps"), value: 1},
                      {label: qsTr("高品质 · 256 kbps"), value: 2}]
            onChosen: option => root.bridge.selectAudioQuality(option.value)
        }
    }
    ControlMenu {
        title: qsTr("窗口")
        MenuItem {
            enabled: root.targetWindow.visibility !== Window.FullScreen
            text: root.targetWindow.visibility === Window.Maximized ? qsTr("还原") : qsTr("最大化")
            onTriggered: {
                if (root.targetWindow.visibility === Window.Maximized)
                    root.targetWindow.showNormal()
                else
                    root.targetWindow.showMaximized()
            }
        }
        MenuItem {
            text: qsTr("最小化")
            onTriggered: root.targetWindow.showMinimized()
        }
    }
    ControlMenu {
        title: qsTr("工具")
        MenuItem {
            text: qsTr("打开诊断日志")
            onTriggered: root.bridge.openStreamLogs()
        }
        SelectionMenu {
            title: qsTr("视频传输")
            options: [{label: qsTr("加密 UDP"), value: true}, {label: qsTr("明文 UDP"), value: false}]
            selectedValue: root.options.videoEncrypted
            available: !root.bridge.videoSettingsPending && root.options.canSelectVideoEncryption
            onChosen: option => root.bridge.changeVideoEncryption(option.value)
        }
    }
    MenuItem {
        objectName: "openFilePanel"
        text: qsTr("文件传输")
        onTriggered: root.filesRequested()
    }
    MenuItem {
        objectName: "toggleFullScreen"
        text: root.targetWindow.visibility === Window.FullScreen
            ? qsTr("退出全屏    Ctrl+Alt+Shift+X") : qsTr("全屏    Ctrl+Alt+Shift+X")
        onTriggered: root.toggleFullScreenRequested()
    }
    MenuSeparator {}
    MenuItem {
        text: qsTr("断开连接")
        enabled: root.bridge.controlling
        onTriggered: root.bridge.disconnectSession()
    }
}
