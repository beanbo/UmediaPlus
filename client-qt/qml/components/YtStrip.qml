import QtQuick
import App

// A row of YouTube cards (YtCard), virtualized like PosterStrip: only the cards on screen (+ one) live.
// The focused card is kept in view. nearEnd() fires when the ring comes within a few cards of the end —
// the row's owner loads the next page then (a feed, a channel's videos). `model`: a JS array of cards, or
// a one-role model of them (Home's rows: a ShelfModel, so a next page is inserts — the delegate's modelData
// is that one role).
ListView {
    id: strip
    property int cardW: 384
    property int focusedIndex: -1            // the focused column while this row has the remote, else -1
    // HomeScreen finds the card under the ring by this (the long-OK menu is drawn around it: itemAtIndex)
    readonly property bool isCardStrip: true
    signal activated(int index)
    signal hovered(int index)
    signal nearEnd()

    height: Math.round(cardW * 9 / 16) + 96 + 24
    orientation: ListView.Horizontal
    spacing: 28
    clip: false
    leftMargin: 20
    rightMargin: 20
    topMargin: 12
    interactive: false
    boundsBehavior: Flickable.StopAtBounds
    cacheBuffer: cardW
    Behavior on contentX { NumberAnimation { duration: 200; easing.type: Easing.OutCubic } }

    // nearEnd only for a row that has its cards: a strip is also made with the ring already on it (its Loader
    // activated under the remote), when `count` may still be 0 — and 16 ≥ 0 − 4 asked for a page nobody reached.
    onFocusedIndexChanged: {
        if (focusedIndex < 0) return
        positionViewAtIndex(focusedIndex, ListView.Contain)
        if (count > 0 && focusedIndex >= count - 4) nearEnd()
    }

    delegate: YtCard {
        required property var modelData
        required property int index
        it: modelData
        w: strip.cardW
        focused: strip.focusedIndex === index
        onClicked: strip.activated(index)
        onHoverEntered: strip.hovered(index)
    }
}
