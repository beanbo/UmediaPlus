import QtQuick
import App

// Keep delegates only around the focused row. The full height preserves the scroll position.
Item {
    id: grid
    property var items: []
    property int cols: 4
    property int cardW: 400
    property int gap: 32
    property int focusRow: -1
    property int focusCol: -1
    property int ahead: 2                   // rows built past the ring (the first screen: rows 0..ahead)
    signal activated(int index)
    signal hovered(int row, int col)

    readonly property int spacing: 8
    readonly property int topPadding: 14
    readonly property int leftPadding: 20
    readonly property int rowCount: Math.ceil(items.length / cols)
    readonly property int rowH: Math.round(cardW * 9 / 16) + 96 + 30
    function rowLengths() {
        var out = []
        for (var r = 0; r < rowCount; r++) out.push(Math.min(cols, items.length - r * cols))
        return out
    }
    function rowY(r) { return r * (rowH + spacing) }

    implicitWidth: leftPadding + cols * cardW + (cols - 1) * gap
    height: topPadding + (rowCount > 0 ? rowCount * rowH + (rowCount - 1) * spacing : 0)

    readonly property int windowSize: Math.min(rowCount, 4 + 2 * ahead)
    readonly property int firstRow: Math.max(0, Math.min(rowCount - windowSize, focusRow - ahead))
    Repeater {
        model: grid.windowSize
        delegate: Row {
            id: gridRow
            required property int index
            readonly property int rowNumber: grid.firstRow + index
            readonly property int start: rowNumber * grid.cols
            x: grid.leftPadding
            y: grid.topPadding + rowNumber * (grid.rowH + grid.spacing)
            spacing: grid.gap
            height: grid.rowH
            Repeater {
                model: Math.min(grid.cols, grid.items.length - gridRow.start)
                delegate: YtCard {
                    required property int index
                    readonly property int at: gridRow.start + index
                    it: grid.items[at] || ({})
                    w: grid.cardW
                    focused: grid.focusRow === gridRow.rowNumber && grid.focusCol === index
                    onClicked: grid.activated(at)
                    onHoverEntered: grid.hovered(gridRow.rowNumber, index)
                }
            }
        }
    }
}
