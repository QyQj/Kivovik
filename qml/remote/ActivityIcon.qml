import QtQuick
import QtQuick.Shapes

Item {
    id: icon

    required property bool active
    required property bool dark
    required property string glyph
    readonly property color ink: active ? (dark ? "#50e2aa" : "#06734d")
                                        : (dark ? "#a1a1a1" : "#767676")

    implicitWidth: 20
    implicitHeight: 28
    Accessible.role: Accessible.Graphic

    Shape {
        anchors.centerIn: parent
        width: 20
        height: 20
        scale: icon.width / width
        preferredRendererType: Shape.CurveRenderer
        ShapePath {
            strokeColor: icon.ink
            fillColor: "transparent"
            strokeWidth: 1.6
            capStyle: ShapePath.RoundCap
            joinStyle: ShapePath.RoundJoin
            PathSvg { path: icon.glyph }
        }
    }
}
