pragma ComponentBehavior: Bound
import QtQuick
import App   // Theme

// One search result — the GridView delegate over Search.results. Deliberately cheap, because the
// grid is (re)filled while the user types on a weak TV box:
//   - every field is a model role (required properties), so a pooled delegate re-binds on reuse and
//     keeps no per-item state that could leak into the next title;
//   - the placeholder is a plain two-stop gradient Rectangle, not ArtRect's Canvas (software-
//     rasterised on the GUI thread, one backing image per card);
//   - no Glyph (a Shape with its own icon table), no FocusRing, no audio subtree, and no per-card
//     Connections on Tmdb — poster backfill is driven by SearchController through one Connections
//     in the overlay, which writes the `poster` role back.
// Home's Poster.qml keeps its richer card; this one only has to read well in a grid.
Item {
    id: card
    Accessible.role: Accessible.Button
    Accessible.name: [card.title, card.year].filter(Boolean).join(" · ")
    Accessible.focusable: true
    Accessible.focused: card.focused
    Accessible.onPressAction: card.clicked()
    required property string itemId
    required property string title
    required property int year
    required property string genre
    required property string poster
    required property real imdb
    required property bool available
    required property string g0
    required property string g1
    required property string posterKey

    property bool focused: false
    // The overlay's focus key for this card: highlights compare one string against this constant.
    readonly property string fk: "res:" + itemId

    signal clicked()
    signal hovered()
    // The cover did not load. The retry and the TMDB fallback (ArtRect/Poster.qml do them per card
    // on Home) live in SearchController — Search.coverFailed — so this card keeps no retry state a
    // pooled delegate could carry over to the next title, and needs no timer of its own.
    signal coverFailed(string key, string url)

    width: 172
    height: 258

    // Covers are decoded at the size they are shown: on the TV one stage px is one physical px;
    // desktop windows are larger (up to 4K), so 1.5× keeps them sharp there.
    readonly property bool _tv: Qt.platform.os === "android"

    Rectangle {
        id: frame
        anchors.fill: parent
        radius: 14
        clip: true
        color: Theme.bgRaised

        // Artwork: dimmed for discovery titles we have no source for (the tag below says why).
        Item {
            anchors.fill: parent
            opacity: card.available ? 1.0 : 0.45
            Rectangle {
                anchors.fill: parent
                visible: cover.status !== Image.Ready
                gradient: Gradient {
                    GradientStop { position: 0.0; color: card.g0 !== "" ? card.g0 : "#222222" }
                    GradientStop { position: 1.0; color: card.g1 !== "" ? card.g1 : "#666666" }
                }
            }
            Image {
                id: cover
                anchors.fill: parent
                // Already loadable as given: SearchController rewrites gateway-proxied covers for
                // direct mode (the same unwrap ArtRect does for Home) before they reach the model.
                source: card.poster
                sourceSize.width: card._tv ? 172 : 258
                fillMode: Image.PreserveAspectCrop
                asynchronous: true
                cache: true
                smooth: true
                visible: status === Image.Ready
                onStatusChanged: if (status === Image.Error) card.coverFailed(card.posterKey, card.poster)
            }
        }

        // Bottom darkening so the caption reads over any cover.
        Rectangle {
            anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
            height: parent.height * 0.62
            gradient: Gradient {
                GradientStop { position: 0.0; color: "transparent" }
                // Colour literals, not Qt.rgba(): a literal is set once at creation, Qt.rgba() is a
                // binding qmlcachegen cannot compile (it would run in the interpreter per card).
                GradientStop { position: 1.0; color: "#d6000000" }   // black, 84 %
            }
        }

        // Rating as plain text — no star Glyph.
        Rectangle {
            visible: card.imdb > 0
            x: 10; y: 10
            height: 24
            width: ratingT.implicitWidth + 16
            radius: 8
            color: "#a808090e"   // rgba(0.03, 0.035, 0.055, 0.66)
            Text {
                id: ratingT
                anchors.centerIn: parent
                // toFixed(1) by hand: Number.toFixed is not compiled by qmlcachegen, Math is.
                text: {
                    const t = Math.round(card.imdb * 10)
                    return "IMDb " + Math.floor(t / 10) + "." + (t % 10)
                }
                color: Theme.imdb
                font.family: Theme.font; font.weight: 800; font.pixelSize: Theme.readingSize(13)
            }
        }

        // IMDb-discovery title with no playable source. Under the rating, not beside it: on a 172 px
        // card «IMDb 8.5» and «нет источника» side by side overlapped.
        Rectangle {
            visible: !card.available
            x: 10; y: card.imdb > 0 ? 40 : 10
            height: 22; width: naT.implicitWidth + 14; radius: 7
            color: "#9e000000"; border.color: "#2effffff"   // black 62 %, white 18 %
            Text {
                id: naT
                anchors.centerIn: parent
                text: "нет источника"
                color: Theme.text2
                font.family: Theme.font; font.weight: 700; font.pixelSize: Theme.readingSize(10); font.letterSpacing: 0.4
            }
        }

        Column {
            anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
            anchors.margins: 12
            anchors.bottomMargin: 11
            spacing: 4
            Text {
                width: parent.width
                text: card.title
                color: "#ffffff"
                font.family: Theme.font; font.weight: 800; font.pixelSize: Theme.readingSize(17)
                lineHeight: 1.05
                wrapMode: Text.WordWrap; maximumLineCount: 2; elide: Text.ElideRight
            }
            Text {
                width: parent.width
                // No «0» for an unknown year, no dangling separator.
                text: card.year > 0 ? (card.genre !== "" ? card.year + " · " + card.genre : "" + card.year)
                                    : card.genre
                visible: text !== ""
                color: Theme.text2
                font.family: Theme.font; font.weight: 500; font.pixelSize: Theme.readingSize(13)
                elide: Text.ElideRight
            }
        }
    }

    // Focus = a white 3 px ring outside the card (the GridView's margins keep it unclipped). No scale
    // lift: a scaled card overlapped its neighbours and moved the ring geometry under the D-pad.
    Rectangle {
        anchors.fill: parent
        anchors.margins: -5
        radius: 19
        color: "transparent"
        border.color: "#ffffff"
        border.width: 3
        visible: card.focused
    }

    MouseArea {
        anchors.fill: parent
        hoverEnabled: !card._tv
        cursorShape: Qt.PointingHandCursor
        onEntered: card.hovered()
        onClicked: card.clicked()
    }
}
