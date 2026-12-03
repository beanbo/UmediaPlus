import QtQuick
import App

// Wide 16:9 "continue watching" card with progress.
Item {
    id: cc
    objectName: "continue-card"
    Accessible.role: Accessible.Button
    Accessible.name: "Продолжить " + (cc.entry.title || "")
    Accessible.focusable: true
    Accessible.focused: cc.focused
    Accessible.onPressAction: cc.clicked()
    property var entry: ({})
    property bool focused: false
    property int w: 432
    signal clicked()
    signal hoverEntered()

    // Cover backfill, mirroring Poster.qml: without it this card was the only one with no TMDB leg —
    // an entry whose source poster is missing (or fails to load) dropped straight to the bare gradient
    // even when a cover was a lookup away. Keyed by tconst so two shows can't swap art.
    property string _tmdbPoster: ""
    property bool _sourceFailed: false
    property bool _stillFailed: false
    readonly property string _pkey: (cc.entry.imdbId !== undefined && cc.entry.imdbId !== "")
                                    ? cc.entry.imdbId
                                    : ("cc#" + (cc.entry.id !== undefined ? cc.entry.id : ""))
    function _maybeBackfillPoster() {
        _tmdbPoster = ""
        if (typeof Tmdb === "undefined" || !Tmdb.enabled) return
        if (cc.entry.poster !== undefined && cc.entry.poster !== "" && !cc._sourceFailed) return
        if (cc.entry.title === undefined || cc.entry.title === "") return
        Tmdb.fetchPoster(_pkey, cc.entry.title, cc.entry.year !== undefined ? cc.entry.year : 0,
                         cc.entry.imdbId !== undefined ? cc.entry.imdbId : "",
                         cc.entry.type === "series")
    }
    onEntryChanged: { cc._sourceFailed = false; cc._stillFailed = false; _maybeBackfillPoster() }
    Component.onCompleted: _maybeBackfillPoster()
    Connections {
        target: typeof Tmdb !== "undefined" ? Tmdb : null
        function onPosterReady(key, url) { if (key === cc._pkey && url !== "") cc._tmdbPoster = url }
    }

    implicitWidth: w
    implicitHeight: Math.round(w * 9 / 16)
    width: w
    height: implicitHeight

    scale: focused ? Theme.focusLift : 1.0
    opacity: focused ? 1.0 : 0.92
    Behavior on scale { NumberAnimation { duration: Theme.motionMs(240); easing.type: Easing.OutCubic } }
    z: focused ? 2 : 0

    Rectangle {
        anchors.fill: parent
        radius: 16
        clip: true
        color: "#15171f"

        ArtRect {
            anchors.fill: parent
            c0: cc.entry.g0 !== undefined ? cc.entry.g0 : "#222"
            c1: cc.entry.g1 !== undefined ? cc.entry.g1 : "#666"
            angle: (cc.entry.ga !== undefined ? cc.entry.ga : 135) + 30
            // A 2:3 poster on this 16:9 card must crop to the TOP (faces), not the center (torsos).
            // No effect for real 16:9 episode stills, which fill the card edge-to-edge.
            cropTop: true
            // Episode still (native 16:9, fills this card) -> show poster -> TMDB backfill -> gradient.
            // Each leg drops to the next when it FAILS to load, not just when it's absent.
            posterUrl: (cc.entry.still !== undefined && cc.entry.still !== "" && !cc._stillFailed)
                       ? cc.entry.still
                       : ((cc.entry.poster !== undefined && cc.entry.poster !== "" && !cc._sourceFailed)
                          ? cc.entry.poster : cc._tmdbPoster)
            onLoadFailed: {
                if (cc.entry.still !== undefined && cc.entry.still !== "" && !cc._stillFailed) {
                    cc._stillFailed = true          // rebinds to the poster leg below
                    return
                }
                if (!cc._sourceFailed) { cc._sourceFailed = true; cc._maybeBackfillPoster() }
            }
        }
        Rectangle {
            anchors.fill: parent
            gradient: Gradient {
                GradientStop { position: 0.30; color: Qt.rgba(0, 0, 0, 0.05) }
                GradientStop { position: 1.0; color: Qt.rgba(0, 0, 0, 0.78) }
            }
        }

        // season/episode pill — series only: a movie has no seasons, and its progress entry carries
        // s=0/e=0, which the "|| 1" fallbacks dressed up as a bogus «Сезон 1 · Серия 1».
        Rectangle {
            visible: cc.entry.type !== "movie" && (cc.entry.s || 0) > 0
            x: 14; y: 12; height: 26; width: se.implicitWidth + 20; radius: 8
            color: Qt.rgba(0.03, 0.035, 0.055, 0.6)
            Text {
                id: se
                anchors.centerIn: parent
                // `next` = the previous episode was watched to (near) the end, so this card resumes
                // the FOLLOWING one from 00:00 — say so, or the pill silently jumping an episode
                // number reads like the card lost your place.
                text: (cc.entry.next === true ? "Далее · " : "")
                      + "Сезон " + (cc.entry.s || 1) + " · Серия " + (cc.entry.e || 1)
                color: "#fff"; font.family: Theme.font; font.weight: 700; font.pixelSize: Theme.readingSize(13)
            }
        }
        // play badge
        Rectangle {
            anchors.right: parent.right; anchors.top: parent.top; anchors.margins: 14
            width: 42; height: 42; radius: 21
            color: Qt.rgba(0.03, 0.035, 0.055, 0.55)
            Glyph { name: "play"; size: 20; color: "#fff"; anchors.centerIn: parent }
        }

        Column {
            anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
            anchors.margins: 14
            spacing: 9
            Text {
                width: parent.width
                text: cc.entry.title !== undefined ? cc.entry.title : ""
                color: "#fff"; font.family: Theme.font; font.weight: 800; font.pixelSize: 21
                elide: Text.ElideRight
            }
            ProgressBar { width: parent.width; value: cc.entry.progress !== undefined ? cc.entry.progress : 0 }
            Row {
                width: parent.width
                Text {
                    // No quotes around nothing: an episode whose name is not known (yet — TMDB may
                    // still fill it in) showed a bare «».
                    text: (cc.entry.ep !== undefined && cc.entry.ep !== "") ? ("«" + cc.entry.ep + "»") : ""
                    color: Theme.text2; font.family: Theme.font; font.weight: 600; font.pixelSize: Theme.readingSize(13)
                    elide: Text.ElideRight
                    width: parent.width - leftText.implicitWidth - 12
                }
                Item { width: 12; height: 1 }
                Text {
                    id: leftText
                    // Nothing is "left" of an episode that hasn't started: a rolled-over card shows
                    // the approximate full length instead (taken from the episode just watched).
                    text: (cc.entry.next === true ? "≈ " : "Осталось ") + (cc.entry.left || "")
                    color: Theme.text2; font.family: Theme.font; font.weight: 600; font.pixelSize: Theme.readingSize(13)
                }
            }
        }
    }

    // Only the focused card has a ring (04.11.2026: it was four items built hidden on every card).
    Loader { anchors.fill: parent; active: cc.focused; sourceComponent: FocusRing { on: true; radius: 16 } }

    MouseArea {
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        onClicked: cc.clicked()
        onEntered: cc.hoverEntered()
    }
}
