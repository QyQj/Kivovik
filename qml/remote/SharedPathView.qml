import QtQuick
import QtQuick.Controls

ScrollView {
    id: view
    objectName: "sharedPathView"
    required property string text
    contentWidth: availableWidth
    contentHeight: caption.implicitHeight
    clip: true
    activeFocusOnTab: contentHeight > height
    ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
    onTextChanged: showStart()
    onVisibleChanged: if (visible) showStart()

    function showStart() {
        if (ScrollBar.vertical)
            ScrollBar.vertical.position = 0
    }

    Label {
        id: caption
        width: Math.max(0, view.availableWidth - 14)
        text: view.text
        textFormat: Text.PlainText
        wrapMode: Text.WrapAnywhere
    }
}
