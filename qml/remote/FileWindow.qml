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

    function confirmUpload(paths) {
        if (!canUpload || !visible || incoming.length || !paths.length)
            return
        incoming = paths
        requestActivate()
        confirm.open()
    }

    Connections {
        target: window.files
        function onUploaded() {
            if (window.controlling)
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
                from: 1
                to: 1000
                value: 8
                editable: true
                enabled: !window.busy
                Accessible.name: qsTr("传输限速")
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
                remote: true
                canReceive: window.canUpload
                busy: window.busy
                onNavigate: next => window.files.listRemote(next)
                onReceive: window.files.transfer(true, local.selection, limit.value, false)
                onUrlsDropped: urls => window.confirmUpload(Array.from(urls, url => window.files.localName(url)))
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
    Dialog {
        id: confirm
        objectName: "confirmUpload"
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(window.width - 64, 540)
        modal: true
        title: qsTr("确认上传 %1 项").arg(window.incoming.length)
        contentItem: ColumnLayout {
            spacing: 12
            SharedPathView {
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(60, contentHeight)
                text: qsTr("上传到 %1 的 %2").arg(window.bridge.peerName).arg(window.files.remotePath)
            }
            ListView {
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.minimumHeight: 48
                Layout.preferredHeight: Math.min(220, Math.max(48, count * 32))
                clip: true
                model: window.incoming
                ScrollBar.vertical: ScrollBar {}
                delegate: Label {
                    required property string modelData
                    width: ListView.view.width - 14
                    text: modelData
                    wrapMode: Text.WrapAnywhere
                    textFormat: Text.PlainText
                    bottomPadding: 4
                }
            }
        }
        footer: DialogButtonBox {
            Button {
                objectName: "confirmFiles"
                text: qsTr("上传")
                highlighted: true
                enabled: window.canUpload && window.incoming.length > 0
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
            }
            Button {
                text: qsTr("取消")
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            }
        }
        onAccepted: if (window.canUpload) window.files.transfer(true, window.incoming, limit.value, true)
        onClosed: window.incoming = []
    }
}
