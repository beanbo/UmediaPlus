import QtQuick
import App

// Horizontally-virtualized strip of Poster cards: only on-screen posters (+ a small cache) are
// instantiated, so a 40-poster row costs ~8 items instead of 40 — keeps Home light on a TV box.
// Keeps the focused poster scrolled into view so D-pad/remote navigation never lands off-screen.
ListView {
    id: strip
    property int posterW: 232
    property int focusedIndex: -1            // = focused column when this row has focus, else -1
    // HomeScreen finds the card under the ring by this (the long-OK menu is drawn around it: itemAtIndex)
    readonly property bool isCardStrip: true
    signal activated(int index)
    signal hovered(int index)

    height: Math.round(posterW * 1.5)
    orientation: ListView.Horizontal
    layoutDirection: Qt.LeftToRight
    spacing: 22
    clip: false                              // let the focused poster's scale + glow overflow
    // Inset the first/last card so the focused index-0 poster's 1.07 scale + FocusRing halo isn't
    // clipped at x=0 by the Home Flickable's clip:true. positionViewAtIndex(Contain) honors these.
    leftMargin: 20
    rightMargin: 20
    interactive: false                       // navigation is D-pad/focus driven, not touch-drag
    boundsBehavior: Flickable.StopAtBounds
    cacheBuffer: posterW                      // 1 card of slack: 5 kept ~5 extra live posters PER row,
                                              // and with ~20 rows that alone was a hundred delegates
    Behavior on contentX { NumberAnimation { duration: Theme.motionMs(220); easing.type: Easing.OutCubic } }

    // Scrolling a row recycles the cards that leave it instead of destroying them and building new ones
    // (perf-audit-2026-11-03 P6). Poster keeps no state of its own that could leak into the next title:
    // `t` follows modelData, and its onTChanged resets the TMDB-backfill state (_sourceFailed,
    // _tmdbPoster); ArtRect's retry count resets with the new posterUrl; focus is a binding on index.
    reuseItems: true

    // When the focused column changes (and this row is the focused one), bring it on-screen.
    onFocusedIndexChanged: if (focusedIndex >= 0) positionViewAtIndex(focusedIndex, ListView.Contain)

    delegate: Poster {
        required property var modelData
        required property int index
        t: modelData
        w: strip.posterW
        focused: strip.focusedIndex === index
        onClicked: strip.activated(index)
        onHoverEntered: strip.hovered(index)
    }
}
