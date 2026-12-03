import QtQuick
import App

// YouTube cards in rows of `cols` (a channel's videos, a playlist): each visual row is one D-pad row, so
// the owner's Dpad sees [cols, cols, …, rest]. focusRow/focusCol = the ring (focusRow −1: not here).
Column {
    id: grid
    property var items: []
    property int cols: 4
    property int cardW: 400
    property int gap: 32
    property int focusRow: -1
    property int focusCol: -1
    signal activated(int index)
    signal hovered(int row, int col)

    readonly property int rowCount: Math.ceil(items.length / cols)
    readonly property int rowH: Math.round(cardW * 9 / 16) + 96 + 30
    function rowLengths() {
        var out = []
        for (var r = 0; r < rowCount; r++) out.push(Math.min(cols, items.length - r * cols))
        return out
    }
    function rowY(r) { return r * (rowH + spacing) }

    spacing: 8
    topPadding: 14
    leftPadding: 20

    Repeater {
        model: grid.rowCount
        delegate: Row {
            id: gridRow
            required property int index
            spacing: grid.gap
            height: grid.rowH
            Repeater {
                model: Math.min(grid.cols, grid.items.length - gridRow.index * grid.cols)
                delegate: YtCard {
                    required property int index
                    readonly property int at: gridRow.index * grid.cols + index
                    it: grid.items[at] || ({})
                    w: grid.cardW
                    focused: grid.focusRow === gridRow.index && grid.focusCol === index
                    onClicked: grid.activated(at)
                    onHoverEntered: grid.hovered(gridRow.index, index)
                }
            }
        }
    }
}
