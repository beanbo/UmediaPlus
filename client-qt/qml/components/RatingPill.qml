import QtQuick
import App

Row {
    id: rp
    property string kind: "tmdb"   // "tmdb" | "imdb"
    property real value: 8.0
    property int votes: 0
    visible: value > 0             // hide entirely when there's no rating (e.g. unmatched title)
    spacing: 6

    Rectangle {
        anchors.verticalCenter: parent.verticalCenter
        height: 22
        width: lbl.implicitWidth + 12
        radius: 5
        color: rp.kind === "tmdb" ? Theme.tmdb : Theme.imdb
        Text {
            id: lbl
            anchors.centerIn: parent
            text: rp.kind === "tmdb" ? "TMDB" : "IMDb"
            font.family: Theme.font; font.weight: 800; font.pixelSize: 12; font.letterSpacing: 0.7
            color: rp.kind === "tmdb" ? "#001b24" : "#1a1a1a"
        }
    }
    Text {
        anchors.verticalCenter: parent.verticalCenter
        text: rp.value.toFixed(1)
        color: Theme.text1
        font.family: Theme.font; font.weight: 700; font.pixelSize: 16
    }
    Text {
        visible: rp.votes > 0
        anchors.verticalCenter: parent.verticalCenter
        text: rp.votes >= 1000000 ? (rp.votes / 1000000).toFixed(1) + "M"
            : rp.votes >= 1000 ? Math.round(rp.votes / 1000) + "K" : rp.votes
        color: Theme.text3
        font.family: Theme.font; font.weight: 600; font.pixelSize: 13
    }
}
