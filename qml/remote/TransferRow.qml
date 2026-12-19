import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ColumnLayout {
    id: row
    required property QtObject files
    required property int limitMbps
    readonly property var task: files.task
    visible: !!task.name || !!files.error
    RowLayout {
        Layout.fillWidth: true
        visible: !!row.task.name
        Label {
            Layout.fillWidth: true
            elide: Text.ElideMiddle
            textFormat: Text.PlainText
            text: qsTr("%1  %2").arg(row.task.operation || "").arg(row.task.name || "")
        }
        Label { text: row.task.size || "" }
        Label { text: row.task.state || "" }
        Label {
            visible: !!row.task.running && !row.task.paused
            text: qsTr("%1/s · %2").arg(row.task.speed || "").arg(row.task.remaining || "")
        }
        Button {
            visible: !!row.task.running
            text: row.task.paused ? qsTr("继续") : qsTr("暂停")
            onClicked: row.files.pause(!row.task.paused)
        }
        Button {
            visible: !!row.task.running
            text: qsTr("取消")
            onClicked: row.files.cancel()
        }
        Button {
            visible: !!row.task.retry
            text: qsTr("重新开始")
            enabled: !row.files.busy
            onClicked: row.files.retry(row.limitMbps)
        }
    }
    Label {
        objectName: "retainedNotice"
        Layout.fillWidth: true
        visible: !!row.task.retry
        wrapMode: Text.Wrap
        text: row.task.retained >= 0
            ? qsTr("目标端已保留 %1 项。重新开始会传输全部内容，同名项将自动改名。").arg(row.task.retained)
            : qsTr("目标端可能已保留部分内容。重新开始会传输全部内容，同名项将自动改名。")
    }
    ProgressBar {
        Layout.fillWidth: true
        visible: !!row.task.running
        value: row.task.percent || 0
    }
    Label {
        Layout.fillWidth: true
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
        visible: !!row.files.error
        text: row.files.error
    }
}
