pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls

ControlMenu {
    id: root
    required property QtObject bridge
    required property Window targetWindow
    required property ScreenTabs screenTabs
    required property bool inputPaused
    readonly property var options: bridge.videoOptions
    readonly property bool settingsAvailable: bridge.controlling && options.codecs.length > 0
    signal virtualDisplayRequested()
    signal filesRequested()
    signal inputToggleRequested()
    title: qsTr("控制中心")
    width: Math.max(318, implicitWidth)
    inputBridge: bridge
    property bool showSettingsStatus: false
    onAboutToShow: showSettingsStatus = bridge.videoSettingsPending

    MenuSectionLabel {
        text: root.bridge.videoSettingsPending ? qsTr("正在应用…")
              : root.bridge.videoSettingsNotice ? qsTr("设置未应用") : qsTr("设置已应用")
        visible: root.showSettingsStatus
        height: root.showSettingsStatus ? Math.ceil(font.pixelSize * 1.5) + topPadding + bottomPadding : 0
    }
    ControlCenterHeader {
        bridge: root.bridge
        onCloseRequested: root.dismiss()
    }
    ResolutionMenu {
        bridge: root.bridge
        inputBridge: null
        title: qsTr("分辨率  ·  %1").arg(displayText)
        enabled: root.settingsAvailable && canChange
    }
    FrameRateMenu {
        bridge: root.bridge
        inputBridge: null
        title: qsTr("帧率上限  ·  %1 FPS").arg(root.options.frameRate)
        enabled: root.settingsAvailable && root.options.canSelectFrameRate
    }
    BitrateMenu {
        bridge: root.bridge
        inputBridge: null
        title: qsTr("码率上限  ·  %1 Mbps").arg(root.options.bitrateMbps)
        enabled: root.settingsAvailable
    }
    MenuSeparator {}
    QualityMenu { bridge: root.bridge; enabled: root.settingsAvailable }
    ControlMenu {
        id: displays
        objectName: "screenAndPrivacy"
        title: qsTr("屏幕与隐私")
        Instantiator {
            model: root.screenTabs.available ? root.screenTabs.screens : []
            delegate: root.screenTabs.choiceDelegate
            onObjectAdded: (index, object) => displays.insertItem(index, object)
            onObjectRemoved: (index, object) => displays.removeItem(object)
        }
        MenuSeparator {
            visible: root.screenTabs.available
            height: visible ? implicitHeight : 0
        }
        MenuItem {
            objectName: "replaceFromCenter"
            visible: root.screenTabs.available && !root.screenTabs.activeVirtual && !root.screenTabs.unavailable
            height: visible ? implicitHeight : 0
            enabled: root.screenTabs.editable
            text: qsTr("转为虚拟屏")
            onTriggered: root.bridge.replacePhysicalScreen()
        }
        MenuItem {
            objectName: "virtualDisplaySettings"
            readonly property bool selectVirtual: root.options.canConfigureVirtual === false
            text: selectVirtual && root.options.signInDesktop ? qsTr("登录期间仅可调整单一虚拟主屏")
                  : selectVirtual ? qsTr("请先选择虚拟屏标签")
                  : !root.options.virtualDisplay ? qsTr("虚拟屏与隐私…")
                  : root.options.privacy ? qsTr("虚拟屏 · 隐私模式…") : qsTr("虚拟屏 · 已启用…")
            enabled: !selectVirtual && root.settingsAvailable && !root.bridge.videoSettingsPending
            onTriggered: root.virtualDisplayRequested()
        }
        MenuItem {
            objectName: "restoreAllScreens"
            visible: root.options.virtualCount > 0 && !root.options.privacy
            height: visible ? implicitHeight : 0
            text: qsTr("恢复全部原屏幕")
            enabled: root.settingsAvailable && !root.bridge.videoSettingsPending
            onTriggered: root.bridge.changeVideoResolution(0, 0)
        }
    }
    PeripheralsMenu { bridge: root.bridge }
    ControlMenu {
        title: qsTr("工具")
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
        MenuSeparator {}
        MenuItem {
            text: qsTr("打开诊断日志")
            onTriggered: root.bridge.openStreamLogs()
        }
        SelectionMenu {
            title: qsTr("视频传输")
            options: [{label: qsTr("加密 UDP"), value: true}, {label: qsTr("明文 UDP"), value: false}]
            selectedValue: root.options.videoEncrypted
            available: root.settingsAvailable && !root.bridge.videoSettingsPending && root.options.canSelectVideoEncryption
            onChosen: option => root.bridge.changeVideoEncryption(option.value)
        }
    }
    MenuSeparator {}
    MenuItem {
        objectName: "transferFromCenter"
        text: qsTr("文件传输")
        enabled: root.bridge.controlling && !root.options.signInDesktop
        onTriggered: root.filesRequested()
    }
    MenuItem {
        objectName: "releaseFromCenter"
        text: root.inputPaused ? qsTr("继续接管") : qsTr("释放键鼠")
        enabled: root.bridge.controlling
        onTriggered: root.inputToggleRequested()
        Label {
            anchors.verticalCenter: parent.verticalCenter
            anchors.right: parent.right
            anchors.rightMargin: 12
            visible: !root.inputPaused
            text: "F12"
            opacity: 0.72
        }
    }
    MenuSeparator {}
    MenuItem {
        objectName: "disconnectSession"
        palette.text: root.palette.window.hslLightness < 0.5 ? "#ff9a99" : "#b42324"
        text: qsTr("断开连接")
        enabled: root.bridge.controlling
        onTriggered: root.bridge.disconnectSession()
    }
}
