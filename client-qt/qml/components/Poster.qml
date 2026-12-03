import QtQuick
import App

// Vertical 2:3 poster card.
Item {
    id: p
    Accessible.role: Accessible.Button
    Accessible.name: [p.t.title, p.t.year].filter(Boolean).join(" · ")
    Accessible.focusable: true
    Accessible.focused: p.focused
    Accessible.onPressAction: p.clicked()
    property var t: ({})
    property bool focused: false
    property int w: 232
    property bool showRating: true
    signal clicked()
    signal hoverEntered()

    // Audio titles (music albums / podcasts) get an album-style card: a SQUARE cover with the
    // title + artist printed below it, instead of the 2:3 film poster with the rating overlay — a
    // square cover reads as music, not a movie. Detected by the source the gateway projected.
    readonly property bool isAudio: ["musicCollection","audioTrack","audiobook","podcast"].indexOf(p.t.mediaKind) >= 0 || p.t.source === "music" || p.t.source === "subsonic" || p.t.source === "podcast" || p.t.source === "ytmusic"
    readonly property string audioSub: (p.t.desc !== undefined && p.t.desc.length > 0 && p.t.desc.indexOf("Сериал") !== 0 && p.t.desc.indexOf("Подкаст") !== 0)
        ? p.t.desc : (p.t.runtime !== undefined ? p.t.runtime : "")

    // #1 cover backfill: when the source provided no poster, fetch one from TMDB
    // client-side (the gateway can't do https). Routed back by a per-card key.
    property string _tmdbPoster: ""
    // Identity-stable routing key: prefer the tconst so two cards sharing a title+year (remakes,
    // franchise entries the IMDb search now surfaces in bulk) can't be handed each other's poster.
    readonly property string _pkey: (p.t.imdbId !== undefined && p.t.imdbId !== "")
                                    ? p.t.imdbId
                                    : ((p.t.id !== undefined ? p.t.id : "") + "#"
                                       + (p.t.title !== undefined ? p.t.title : "") + "|"
                                       + (p.t.year !== undefined ? p.t.year : 0))
    // Set when the source-provided poster fails to load → fall back to a TMDB cover.
    property bool _sourceFailed: false
    function _maybeBackfillPoster() {
        _tmdbPoster = ""
        if (typeof Tmdb === "undefined" || !Tmdb.enabled || p.isAudio) return
        // Skip only while the source poster is present AND hasn't failed — once it errors out we DO
        // want a TMDB cover (this is what made playable umedia hits show a blank poster).
        if (p.t.poster !== undefined && p.t.poster !== "" && !p._sourceFailed) return
        if (p.t.title === undefined || p.t.title === "") return
        Tmdb.fetchPoster(_pkey, p.t.title, p.t.year !== undefined ? p.t.year : 0,
                         p.t.imdbId !== undefined ? p.t.imdbId : "", p.t.type === "series")
    }
    onTChanged: { p._sourceFailed = false; _maybeBackfillPoster() }
    Component.onCompleted: _maybeBackfillPoster()
    Connections {
        target: typeof Tmdb !== "undefined" ? Tmdb : null
        function onPosterReady(key, url) { if (key === p._pkey && url !== "") p._tmdbPoster = url }
    }

    implicitWidth: w
    implicitHeight: Math.round(w * 1.5)
    width: w
    height: implicitHeight

    scale: focused ? Theme.focusLift : 1.0
    Behavior on scale { NumberAnimation { duration: Theme.motionMs(240); easing.type: Easing.OutCubic } }
    z: focused ? 2 : 0

    // No `clip` and no item opacity here any more (perf-audit-2026-11-03 P6): both break the scene
    // graph's batching, and every card on Home had both. Nothing in the card overflows it — the cover
    // is cropped by the Image itself (PreserveAspectCrop draws a sub-rectangle of the texture), the
    // texts are elided — and a Qt Quick clip is rectangular anyway, so it never rounded the corners.
    // The unfocused cards' 0.92 opacity is the dim layer below: the stage's base colour at 8 % over the
    // (opaque) card is what 92 % of the card over that dark background was, to within a level of
    // brightness.
    Rectangle {
        anchors.fill: parent
        radius: 14
        color: Theme.bgRaised

        // Cover art. Film: fills the 2:3 card. Audio: a square at the top (title/artist sit below it).
        ArtRect {
            id: art
            anchors.top: parent.top; anchors.left: parent.left; anchors.right: parent.right
            height: p.isAudio ? p.width : parent.height
            c0: p.t.g0 !== undefined ? p.t.g0 : "#222"
            c1: p.t.g1 !== undefined ? p.t.g1 : "#666"
            angle: p.t.ga !== undefined ? p.t.ga : 135
            // Source poster first; on its load failure (or when absent) use the TMDB backfill.
            posterUrl: (p.t.poster !== undefined && p.t.poster !== "" && !p._sourceFailed) ? p.t.poster : p._tmdbPoster
            opacity: p.t.available === false ? 0.45 : 1.0   // dim discovery titles we have no source for
            onLoadFailed: if (!p._sourceFailed) { p._sourceFailed = true; p._maybeBackfillPoster() }
        }
        // Audio cover fallback glyph (when the album/podcast has no real cover image).
        // The parts of the card that only some cards show are Loaders (04.11.2026): every card used to build
        // all of them hidden — both glyphs (a Shape each), the rating badge, the «нет источника» tag, the
        // film AND the audio caption (four Texts laid out, two of them never seen) and the focus ring. A
        // music shelf showed none of the badges and half the texts, and opening the music tab built ~150
        // cards (S1 on the TV: 2.3 s). Same look; only what a card shows is made.
        Loader {
            active: p.isAudio && (p.t.poster === undefined || p.t.poster === "")
            x: (p.width - width) / 2; y: (p.width - height) / 2
            sourceComponent: Glyph { name: "audioLines"; size: Math.round(p.width * 0.34); color: Qt.rgba(1, 1, 1, 0.55) }
        }

        // Film-only: bottom darkening + title/caption overlaid on the poster.
        Rectangle {
            visible: !p.isAudio
            anchors.fill: parent
            gradient: Gradient {
                GradientStop { position: 0.38; color: "transparent" }
                GradientStop { position: 1.0; color: Qt.rgba(0, 0, 0, 0.82) }
            }
        }

        Loader {
            active: p.showRating && p.t.imdb !== undefined && p.t.imdb > 0
            x: 12; y: 12
            sourceComponent: Rectangle {
                height: 26
                width: rr.implicitWidth + 18
                radius: 9
                color: Qt.rgba(0.03, 0.035, 0.055, 0.62)
                Row {
                    id: rr
                    anchors.centerIn: parent
                    spacing: 5
                    Glyph { name: "star"; size: 14; color: Theme.imdb; anchors.verticalCenter: parent.verticalCenter }
                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        text: (p.t.imdb !== undefined ? p.t.imdb : 0).toFixed(1)
                        color: "#fff"; font.family: Theme.font; font.weight: 700; font.pixelSize: Theme.readingSize(14)
                    }
                }
            }
        }

        // "no source" tag for IMDb-discovery titles we couldn't resolve on a provider.
        Loader {
            active: p.t.available === false
            anchors.right: parent.right; anchors.top: parent.top; anchors.margins: 12
            sourceComponent: Rectangle {
                height: 22; width: naLbl.implicitWidth + 14; radius: 7
                color: Qt.rgba(0, 0, 0, 0.6); border.color: Qt.rgba(1, 1, 1, 0.18)
                Text {
                    id: naLbl; anchors.centerIn: parent; text: "нет источника"
                    color: Theme.text2; font.family: Theme.font; font.weight: 700; font.pixelSize: Theme.readingSize(10); font.letterSpacing: 0.4
                }
            }
        }

        // Film: title + year·genre overlaid at the bottom of the poster. (The Loader is as wide as its anchors
        // make it, and gives that width to the Column; its height is the Column's, so anchors.bottom holds.)
        Loader {
            active: !p.isAudio
            anchors.left: parent.left; anchors.right: parent.right
            anchors.bottom: parent.bottom
            anchors.margins: 14
            anchors.bottomMargin: 13
            sourceComponent: Column {
                spacing: 5
                Text {
                    width: parent.width
                    text: p.t.title !== undefined ? p.t.title : ""
                    color: "#fff"; font.family: Theme.font; font.weight: 800; font.pixelSize: Theme.readingSize(19)
                    lineHeight: 1.05
                    wrapMode: Text.WordWrap; maximumLineCount: 2; elide: Text.ElideRight
                }
                Text {
                    width: parent.width
                    // Omit a 0/absent year and an empty genre (audio/DLNA cards carry neither) so the caption
                    // never reads "0" or "0 · undefined"; the separator shows only when both parts exist.
                    text: {
                        var y = (p.t.year && p.t.year > 0) ? String(p.t.year) : ""
                        var g = (p.t.genres && p.t.genres.length > 0 && p.t.genres[0]) ? p.t.genres[0] : ""
                        return (y && g) ? (y + " · " + g) : (y || g)
                    }
                    color: Theme.text2; font.family: Theme.font; font.weight: 500; font.pixelSize: Theme.readingSize(13)
                    elide: Text.ElideRight
                }
            }
        }

        // Audio: album/podcast title + artist printed below the square cover (no overlay).
        Loader {
            active: p.isAudio
            anchors.left: parent.left; anchors.right: parent.right
            anchors.top: art.bottom
            anchors.leftMargin: 6; anchors.rightMargin: 6; anchors.topMargin: 9
            sourceComponent: Column {
                spacing: 3
                Text {
                    width: parent.width
                    text: p.t.title !== undefined ? p.t.title : ""
                    color: Theme.text1; font.family: Theme.font; font.weight: 800; font.pixelSize: Theme.readingSize(16)
                    lineHeight: 1.05
                    wrapMode: Text.WordWrap; maximumLineCount: 2; elide: Text.ElideRight
                }
                Text {
                    visible: p.audioSub.length > 0
                    width: parent.width
                    text: p.audioSub
                    color: Theme.text3; font.family: Theme.font; font.weight: 500; font.pixelSize: Theme.readingSize(13)
                    elide: Text.ElideRight
                }
            }
        }
    }

    // The unfocused dim (was `opacity: 0.92` on the whole card). Square, like the cover under it: where
    // only the background shows (the rounded corners of an audio card's lower part) a dim in the
    // background's own colour changes nothing.
    Rectangle {
        anchors.fill: parent
        visible: !p.focused
        color: Theme.alpha(Theme.bgBase, 0.08)
    }

    Loader { anchors.fill: parent; active: p.focused; sourceComponent: FocusRing { on: true; radius: 14 } }

    MouseArea {
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        onClicked: p.clicked()
        onEntered: p.hoverEntered()
    }
}
