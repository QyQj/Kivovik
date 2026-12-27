import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Dialogs as Dialogs

ApplicationWindow {
    id: window
    required property QtObject bridge
    readonly property QtObject files: bridge.files
    property bool firstFramePending: false
    readonly property bool busy: firstFramePending || files.busy
    readonly property bool canUpload: controlling && !busy && !!files.remotePath
    readonly property bool canDownload: canUpload && !!files.localPath
    property var incoming: []
    title: qsTr("文件传输 · %1").arg(bridge.peerName)
    width: 960
    height: 600
    minimumWidth: 720
    minimumHeight: 460
    transientParent: null
    Component.onCompleted: files.observeDrop(window, remotePane)
    onVisibleChanged: {
        firstFramePending = visible
        if (!visible)
            confirm.close()
    }
    onFrameSwapped: {
        if (firstFramePending) {
            firstFramePending = false
            refresh()
        }
    }

    function refresh() {
        if (!controlling)
            return
        files.listLocal(files.localPath)
        files.listRemote(files.remotePath)
    }

    function confirmUpload(paths): bool {
        const valid = Array.from(paths).filter(path => path.length > 0)
        if (!canUpload || !visible || incoming.length || !valid.length)
            return false
        incoming = valid
        requestActivate()
        confirm.open()
        return true
    }

    Connections {
        target: window.files
        function onUploaded() {
            if (window.controlling && window.visible)
                window.files.listRemote(window.files.remotePath)
        }
        function onExternalFiles(paths) { window.confirmUpload(paths) }
    }
    readonly property bool controlling: bridge.controlling
    onControllingChanged: {
        if (controlling)
            return
        hide()
        confirm.close()
        picker.close()
        folder.close()
        incoming = []
        files.reset()
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 16
        spacing: 12
        RowLayout {
            Layout.fillWidth: true
            Button {
                text: qsTr("上传 →")
                enabled: window.canUpload && local.selection.length > 0
                highlighted: enabled
                onClicked: window.files.transfer(true, local.selection, limit.value, false)
            }
            Button {
                text: qsTr("← 下载")
                enabled: window.canDownload && remotePane.selection.length > 0
                onClicked: window.files.transfer(false, remotePane.selection, limit.value, false)
            }
            Button {
                text: qsTr("选择文件上传…")
                enabled: window.canUpload
                onClicked: picker.open()
            }
            Item { Layout.fillWidth: true }
            Label { text: qsTr("限速 (Mbps)") }
            SpinBox {
                id: limit
                objectName: "limit"
                from: 0
                to: 1000
                value: 0
                textFromValue: (value, locale) => value === 0 ? qsTr("不限速") : value.toLocaleString(locale, "f", 0)
                valueFromText: (text, locale) => text === qsTr("不限速") ? 0 : Number.fromLocaleString(locale, text)
                onActiveFocusChanged: {
                    if (activeFocus && value === 0)
                        (contentItem as TextInput)?.selectAll()
                }
                onValueModified: window.files.limitMbps = value
                editable: true
                enabled: !window.busy
                Accessible.name: qsTr("传输限速")
                Accessible.description: qsTr("输入 1 到 1000 Mbps 设置限速，输入 0 恢复不限速")
                ToolTip.visible: hovered
                ToolTip.text: Accessible.description
            }
            Button {
                text: qsTr("刷新")
                enabled: !window.busy
                onClicked: window.refresh()
            }
        }
        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 12
            FilePane {
                id: local
                objectName: "localPane"
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.preferredWidth: 1
                heading: qsTr("本机")
                path: window.files.localPath
                entries: window.files.local
                locations: window.files.localLocations
                remote: false
                canReceive: window.canDownload
                busy: window.busy
                onChooseDirectory: folder.open()
                onNavigate: next => window.files.listLocal(next)
                onReceive: window.files.transfer(false, remotePane.selection, limit.value, false)
            }
            FilePane {
                id: remotePane
                objectName: "remotePane"
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.preferredWidth: 1
                heading: qsTr("远端")
                path: window.files.remotePath
                entries: window.files.remote
                locations: window.files.remoteLocations
                remote: true
                canReceive: window.canUpload
                busy: window.busy
                onNavigate: next => window.files.listRemote(next)
                onReceive: window.files.transfer(true, local.selection, limit.value, false)
                acceptUrls: urls => window.confirmUpload(Array.from(urls, url => window.files.localName(url)))
            }
        }
        TransferRow { Layout.fillWidth: true; files: window.files; limitMbps: limit.value }
    }

    Dialogs.FolderDialog {
        id: folder
        title: qsTr("选择本地目录")
        onAccepted: window.files.listLocal(window.files.localName(selectedFolder))
    }
    Dialogs.FileDialog {
        id: picker
        title: qsTr("选择上传文件")
        fileMode: Dialogs.FileDialog.OpenFiles
        onAccepted: if (window.canUpload && window.visible)
            window.files.transfer(true, Array.from(selectedFiles, url => window.files.localName(url)), limit.value, true)
    }
    UploadConfirmation {
        id: confirm
        paths: window.incoming
        destination: qsTr("上传到 %1 的 %2").arg(window.bridge.peerName).arg(window.files.remotePath)
        canUpload: window.canUpload
        onAccepted: if (window.canUpload) window.files.transfer(true, window.incoming, limit.value, true)
        onClosed: window.incoming = []
    }
}
