pragma ComponentBehavior: Bound
import QtQuick
import App

// On-screen keyboard for the search overlay — the TV remote's only way to type (the system IME is
// never raised in search on the TV, see SearchOverlay). A dumb view: the page layout comes in as
// `rows` (SearchNav.kbRows(page)), the highlight as `focKey`, and presses go out as signals. Only
// the CURRENT page is instantiated (≈40 keys instead of the old 74 that were all built at startup).
//
// Keys sit on a fixed 7-column grid, left-aligned, so a key's x-range is plain arithmetic
// (SearchNav.keyRect) and ↑/↓ keep the visual column. Special keys span whole columns.
// Highlight rule, same as everywhere in search: white ring = where the remote is; accent = state.
Item {
    id: kb
    // [[{ k, label, c0, span }, …], …] — one entry per visual row.
    property var rows: []
    property string focKey: ""
    signal keyPressed(string k)
    signal keyHovered(string fk)

    readonly property int keySize: 64
    readonly property int pitch: 72
    // Key colours as typed properties, computed once per pane: the per-key `color` bindings below are
    // the ones that re-run on every D-pad move (the ring leaves one key, lands on another), and with
    // plain colour operands qmlcachegen compiles them — Theme.alpha()/Qt.rgba() calls it cannot.
    readonly property color fillFocus: "#2effffff"
    readonly property color fillNormal: "#0fffffff"                          // white 6 %
    readonly property color fillPrimary: Theme.alpha(Theme.accent, 0.20)
    readonly property color borderFocus: "#ffffff"
    readonly property color borderNormal: "#1fffffff"                        // white 12 %
    readonly property color borderPrimary: Theme.alpha(Theme.accent, 0.55)

    width: 7 * pitch - 8
    height: keyRows.count * kb.pitch - 8

    Repeater {
        id: keyRows
        model: kb.rows
        delegate: Item {
            id: rowItem
            required property var modelData
            required property int index
            y: index * kb.pitch
            width: kb.width
            height: kb.keySize

            Repeater {
                model: rowItem.modelData
                // The key's fields arrive as typed required properties (Qt maps a JS object's fields
                // onto them), not as `modelData.k`: reads off an untyped modelData cannot be compiled
                // by qmlcachegen, so every key of a freshly built page ran six bindings in the
                // interpreter — on the TV, on every open and every page switch.
                delegate: Rectangle {
                    id: key
                    required property string k
                    required property string label
                    required property int c0
                    required property int span
                    readonly property string fk: "key:" + k
                    readonly property bool foc: kb.focKey === fk
                    readonly property bool special: span > 1
                    readonly property bool primary: k === "go"
                    x: c0 * kb.pitch
                    width: span * kb.pitch - 8
                    height: kb.keySize
                    radius: 12
                    // Focus = white 3 px ring + neutral fill. «Искать» carries a faint accent tint as
                    // the primary action (like the primary Btn elsewhere), never as the focus colour.
                    color: foc ? kb.fillFocus : (primary ? kb.fillPrimary : kb.fillNormal)
                    border.color: foc ? kb.borderFocus : (primary ? kb.borderPrimary : kb.borderNormal)
                    border.width: foc ? 3 : 1
                    Text {
                        anchors.centerIn: parent
                        text: key.label
                        color: Theme.text1
                        font.family: Theme.font
                        font.pixelSize: key.special ? 19 : 26
                        font.weight: key.special ? 700 : 600
                    }
                    MouseArea {
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onEntered: kb.keyHovered(key.fk)
                        onClicked: kb.keyPressed(key.k)
                    }
                }
            }
        }
    }
}
