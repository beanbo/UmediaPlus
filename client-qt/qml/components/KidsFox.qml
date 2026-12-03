import QtQuick
import QtQuick.Shapes

// The kids profile's avatar: a fox face on a sunny circle (the plan's mockups, docs/27-kids-mode.md).
// Drawn in a 40×40 box and scaled, like Glyph.qml draws its 24×24 icons.
Item {
    id: fox
    property int size: 72
    width: size; height: size

    Rectangle { anchors.fill: parent; radius: width / 2; color: "#ffd23f" }
    Shape {
        anchors.fill: parent
        preferredRendererType: Shape.CurveRenderer
        transform: Scale { xScale: fox.size / 40; yScale: fox.size / 40 }
        ShapePath {   // the head with both ears
            fillColor: "#ff8a3d"; strokeColor: "transparent"
            PathSvg { path: "M8.5 9.5 L15 19 L25 19 L31.5 9.5 L31.5 24 Q20 35 8.5 24 Z" }
        }
        ShapePath {   // the white cheeks
            fillColor: "#fff4e0"; strokeColor: "transparent"
            PathSvg { path: "M12 23.5 Q20 31.5 28 23.5 Q20 27 12 23.5 Z" }
        }
        ShapePath {   // eyes and nose
            fillColor: "#1b1430"; strokeColor: "transparent"
            PathSvg { path: "M14.1 21.2 a1.7 1.7 0 1 0 3.4 0 a1.7 1.7 0 1 0 -3.4 0 M22.5 21.2 a1.7 1.7 0 1 0 3.4 0 a1.7 1.7 0 1 0 -3.4 0 M18.6 26.2 a1.4 1.4 0 1 0 2.8 0 a1.4 1.4 0 1 0 -2.8 0" }
        }
    }
}
