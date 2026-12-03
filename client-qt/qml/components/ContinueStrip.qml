import QtQuick
import App

// Horizontally-scrollable strip of "continue watching" cards — the wide-card twin of PosterStrip.
// «Продолжить просмотр» used to be a plain Row: only the first ~4 cards fit on screen, the rest sat
// outside the viewport with nothing able to scroll to them, so the D-pad highlight walked onto cards
// the viewer could not see. As a ListView the focused card is always brought into view, and the row
// is virtualized like every other shelf.
ListView {
    id: strip
    property int cardW: 432
    property int focusedIndex: -1            // = focused column when this row has focus, else -1
    // HomeScreen finds the card under the ring by this (the long-OK menu is drawn around it: itemAtIndex)
    readonly property bool isCardStrip: true
    signal activated(int index)
    signal hovered(int index)

    height: Math.round(cardW * 9 / 16)
    orientation: ListView.Horizontal
    layoutDirection: Qt.LeftToRight
    spacing: 22
    clip: false                              // let the focused card's scale + glow overflow
    // Inset the first/last card so the focused index-0 card's scale + FocusRing halo isn't clipped
    // at x=0 by the Home Flickable's clip:true. positionViewAtIndex(Contain) honors these.
    leftMargin: 20
    rightMargin: 20
    interactive: false                       // navigation is D-pad/focus driven, not touch-drag
    boundsBehavior: Flickable.StopAtBounds
    cacheBuffer: cardW
    Behavior on contentX { NumberAnimation { duration: 220; easing.type: Easing.OutCubic } }

    function reveal() { if (focusedIndex >= 0) positionViewAtIndex(focusedIndex, ListView.Contain) }
    onFocusedIndexChanged: reveal()
    // A fresh model resets contentX, which would leave the focused card off-screen again until the next key
    // press. (Since 03.11.2026 the model is Home's continueModel, a ShelfModel that changes card by card — a
    // card's data changing keeps its delegate — so this is only the tab switch now.)
    onModelChanged: Qt.callLater(reveal)
    onCountChanged: Qt.callLater(reveal)

    delegate: ContinueCard {
        required property var shelf          // ShelfModel's one role: the card's entry
        required property int index
        entry: shelf
        w: strip.cardW
        focused: strip.focusedIndex === index
        onClicked: strip.activated(index)
        onHoverEntered: strip.hovered(index)
    }
}
