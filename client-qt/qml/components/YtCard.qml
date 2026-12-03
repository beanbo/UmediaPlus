import QtQuick
import App

// One YouTube card (docs/25-youtube.md): a video (16:9 picture, length badge), a playlist (picture, the
// count over its right part, a stack edge), a channel (round avatar on a tile) or a song of the YouTube Music
// likes (its square cover in the middle, the same cover dimmed behind). `it` is an item of
// /api/youtube/* — {kind, id, ref, title, channel, poster, meta, count, length}.
// Focus is the white ring (the TV D-pad model: white = where the remote is, accent = a state).
Item {
    id: card
    property var it: ({})
    property bool focused: false
    property int w: 384
    signal clicked()
    signal hoverEntered()

    readonly property string kind: it && it.kind !== undefined ? String(it.kind) : "video"
    readonly property int picH: Math.round(w * 9 / 16)
    width: w
    height: picH + 96
    z: focused ? 2 : 1
    scale: Settings.reduceMotion ? 1 : focused ? 1.05 : 1.0
    Behavior on scale { NumberAnimation { duration: Theme.motionMs(160); easing.type: Easing.OutCubic } }

    // the playlist's stack edge, behind the picture
    Rectangle {
        visible: card.kind === "playlist"
        x: 14; y: -8
        width: card.w - 28; height: 16; radius: 8
        color: Qt.rgba(1, 1, 1, 0.16)
    }

    Rectangle {
        id: pic
        width: card.w
        height: card.picH
        radius: 14
        clip: true
        color: Theme.bgRaised

        Image {
            id: img
            visible: card.kind !== "channel" && status === Image.Ready
            opacity: card.kind === "song" ? 0.28 : 1.0      // a song: its square cover dimmed behind, the cover itself below
            anchors.fill: parent
            source: card.kind !== "channel" && card.it.poster !== undefined ? card.it.poster : ""
            fillMode: Image.PreserveAspectCrop
            asynchronous: true
            cache: true
            sourceSize.width: Math.ceil(card.w * (Qt.platform.os === "android" ? 1.0 : 1.5))
        }
        // a channel: its avatar, round, on the tile. `clip` cuts only a rectangle, and a mask (Shape fillItem,
        // MultiEffect) is a render pass per card on the TV — so a ring of the tile's own colour covers the
        // square's corners instead: its outer edge (r + 0.42 r) reaches past them (r·√2), and the tile is one colour.
        // What only one kind of card shows is a Loader (04.11.2026): every card built the avatar, the song's cover
        // and the playlist's glyph hidden — a feed of ~70 videos parsed ~140 SVG glyphs in one go (S4 on the TV).
        Loader {
            id: chAva
            active: card.kind === "channel"
            anchors.centerIn: parent
            width: card.picH - 40; height: width
            sourceComponent: Item {
                Rectangle { anchors.fill: parent; radius: width / 2; color: Qt.rgba(1, 1, 1, 0.08) }
                Image {
                    anchors.fill: parent
                    source: card.it.poster !== undefined ? card.it.poster : ""
                    fillMode: Image.PreserveAspectCrop
                    asynchronous: true
                    sourceSize.width: 256
                }
                Rectangle {
                    readonly property real ring: Math.ceil(chAva.width / 2 * 0.42) + 1
                    anchors.centerIn: parent
                    width: chAva.width + 2 * ring; height: width; radius: width / 2
                    color: "transparent"
                    border.color: pic.color
                    border.width: ring
                }
            }
        }
        // a song (the YouTube Music likes): the square cover, whole, in the middle of the tile
        Loader {
            active: card.kind === "song"
            anchors.centerIn: parent
            width: card.picH; height: card.picH
            sourceComponent: Image {
                visible: status === Image.Ready
                source: card.it.poster !== undefined ? card.it.poster : ""
                fillMode: Image.PreserveAspectCrop
                asynchronous: true
                cache: true
                sourceSize.width: Math.ceil(card.picH * (Qt.platform.os === "android" ? 1.0 : 1.5))
            }
        }
        // The placeholder while the picture loads: built a slice later (asynchronous), so a picture that is
        // already in the cache — or comes within a frame or two — never has it made at all.
        Loader {
            active: card.kind !== "channel" && img.status !== Image.Ready
            asynchronous: true
            anchors.centerIn: parent
            sourceComponent: Glyph {
                name: card.kind === "playlist" ? "listMusic" : card.kind === "song" ? "music" : "video"
                size: 44
                color: Theme.text4
            }
        }
        // length (a video) / the count (a playlist)
        Rectangle {
            visible: lenT.text !== ""
            anchors.right: parent.right; anchors.bottom: parent.bottom
            anchors.margins: 10
            width: lenT.implicitWidth + 16; height: 30; radius: 7
            color: Qt.rgba(0, 0, 0, 0.78)
            Row {
                anchors.centerIn: parent
                spacing: 6
                Loader {
                    active: card.kind === "playlist"
                    visible: active
                    anchors.verticalCenter: parent.verticalCenter
                    sourceComponent: Glyph { name: "listMusic"; size: 16; color: "#fff" }
                }
                Text {
                    id: lenT
                    anchors.verticalCenter: parent.verticalCenter
                    text: (card.kind === "video" || card.kind === "song") ? (card.it.length || "") : card.kind === "playlist" ? (card.it.count || "") : ""
                    color: "#fff"; font.family: Theme.font; font.weight: 700; font.pixelSize: Theme.readingSize(16)
                }
            }
        }
    }
    // the account's red bar: how far the video has been watched (it.watched, percent)
    Rectangle {
        visible: card.kind === "video" && Number(card.it.watched || 0) > 0
        x: 0; y: card.picH - height
        width: Math.round(card.w * Math.min(100, Number(card.it.watched || 0)) / 100); height: 5
        color: "#ff3b30"
    }
    // the ring
    Rectangle {
        visible: card.focused
        x: -6; y: -6
        width: pic.width + 12; height: pic.height + 12
        radius: 19
        color: "transparent"
        border.color: "#ffffff"
        border.width: 4
    }

    Column {
        y: card.picH + 14
        width: card.w
        spacing: 4
        Text {
            width: parent.width
            text: card.it.title || ""
            horizontalAlignment: card.kind === "channel" ? Text.AlignHCenter : Text.AlignLeft
            color: card.focused ? Theme.text1 : Theme.text2
            font.family: Theme.font; font.weight: 700; font.pixelSize: Theme.readingSize(19)
            wrapMode: Text.WordWrap; maximumLineCount: 2; elide: Text.ElideRight
            lineHeight: 1.1
        }
        Row {
            width: parent.width
            spacing: 8
            visible: metaT.text !== ""
            // the channel's avatar, as on YouTube (feeds, «Похожие», search)
            Rectangle {
                id: ava
                visible: card.kind === "video" && (card.it.channelThumb || "") !== ""
                width: 24; height: 24; radius: 12; clip: true
                color: Qt.rgba(1, 1, 1, 0.08)
                anchors.verticalCenter: parent.verticalCenter
                Image {
                    anchors.fill: parent
                    source: ava.visible ? card.it.channelThumb : ""
                    fillMode: Image.PreserveAspectCrop
                    asynchronous: true
                    sourceSize.width: 48
                }
            }
        Text {
            id: metaT
            width: parent.width - (ava.visible ? ava.width + parent.spacing : 0)
            anchors.verticalCenter: parent.verticalCenter
            text: card.kind === "channel" ? (card.it.meta || "")
                  : [card.it.channel || "", card.kind === "video" ? (card.it.meta || "") : ""].filter(function (s) { return s !== "" }).join("  ·  ")
            horizontalAlignment: card.kind === "channel" ? Text.AlignHCenter : Text.AlignLeft
            color: Theme.text3
            font.family: Theme.font; font.weight: 500; font.pixelSize: Theme.readingSize(15)
            elide: Text.ElideRight
        }
        }
    }

    MouseArea {
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        onEntered: card.hoverEntered()
        onClicked: card.clicked()
    }
}
