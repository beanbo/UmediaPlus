import QtQuick
import QtQuick.Shapes
import App

// "u" monogram with orange tittle dot — Logo Assets.html (viewBox 0 0 120 120).
// The 120-grid coordinates AND the stroke width are baked to actual pixels via `s = size/120` —
// NOT via an Item `transform: Scale`, which does not scale a Shape's strokeWidth reliably (that bug
// rendered the stroke at full 16px on a ~15px glyph, filling it into a solid blob).
Item {
    id: root
    property int size: 30
    property color uColor: Theme.text1
    property color dotColor: Theme.accent
    implicitWidth: size
    implicitHeight: size
    readonly property real s: size / 120.0

    Shape {
        anchors.fill: parent
        preferredRendererType: Shape.CurveRenderer
        ShapePath {
            strokeColor: root.uColor
            strokeWidth: 16 * root.s
            fillColor: "transparent"
            capStyle: ShapePath.RoundCap
            joinStyle: ShapePath.RoundJoin
            startX: 38 * root.s; startY: 47 * root.s
            PathLine { x: 38 * root.s; y: 69 * root.s }
            // Bottom semicircle of the "u". Design SVG sweep-flag is 0 → Counterclockwise here; the old
            // Clockwise drew the arc on TOP, turning the glyph into a blob.
            PathArc { x: 82 * root.s; y: 69 * root.s; radiusX: 22 * root.s; radiusY: 22 * root.s; direction: PathArc.Counterclockwise }
            PathLine { x: 82 * root.s; y: 47 * root.s }
        }
    }

    // Orange dot tittle above the "u" — circle r9 at (60,25) on the 120-grid (Logo Assets.html).
    Rectangle {
        width: root.size * (18 / 120)
        height: width
        radius: width / 2
        color: root.dotColor
        x: root.size * (60 / 120) - width / 2
        y: root.size * (25 / 120) - height / 2
    }
}
