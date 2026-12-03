import QtQuick
import App

// The screensaver's «Продолжить смотреть» (the owner, 20.10.2026): the first card of Home's continue row — the
// episode being watched, or the next one — small, at the bottom left above the credit. OK on the remote opens
// it (Launcher.saverKey → Main.qml); every other key just ends the saver as before.
Row {
    id: nx
    property var entry: null
    readonly property bool shown: entry !== null && entry !== undefined && entry.id !== undefined && entry.id !== ""
    visible: shown
    spacing: 24
    property bool _stillFailed: false
    onEntryChanged: _stillFailed = false

    Rectangle {
        width: 208; height: 117; radius: 12
        clip: true
        color: "#15171f"
        opacity: 0.92
        ArtRect {
            anchors.fill: parent
            c0: nx.shown && nx.entry.g0 !== undefined ? nx.entry.g0 : "#222"
            c1: nx.shown && nx.entry.g1 !== undefined ? nx.entry.g1 : "#666"
            angle: (nx.shown && nx.entry.ga !== undefined ? nx.entry.ga : 135) + 30
            cropTop: true
            posterUrl: !nx.shown ? ""
                       : (nx.entry.still !== undefined && nx.entry.still !== "" && !nx._stillFailed) ? nx.entry.still
                       : (nx.entry.poster !== undefined ? nx.entry.poster : "")
            onLoadFailed: nx._stillFailed = true
        }
    }
    Column {
        anchors.verticalCenter: parent.verticalCenter
        spacing: 4
        Text {
            text: nx.shown && nx.entry.next === true ? "Следующая серия" : "Продолжить смотреть"
            color: Qt.rgba(1, 1, 1, 0.55); font.family: Theme.font; font.pixelSize: 18; font.weight: 600
            font.letterSpacing: 1; font.capitalization: Font.AllUppercase
        }
        Text {
            width: Math.min(implicitWidth, 760); elide: Text.ElideRight
            text: nx.shown ? String(nx.entry.title || "") : ""
            color: Qt.rgba(1, 1, 1, 0.9); font.family: Theme.font; font.pixelSize: 30; font.weight: 600
            style: Text.Raised; styleColor: Qt.rgba(0, 0, 0, 0.25)
        }
        Text {
            width: Math.min(implicitWidth, 760); elide: Text.ElideRight
            visible: text !== ""
            text: {
                if (!nx.shown) return ""
                var parts = []
                if ((nx.entry.e || 0) > 0) parts.push((nx.entry.s || 1) + " сезон, " + nx.entry.e + " серия")
                if (nx.entry.ep) parts.push("«" + nx.entry.ep + "»")
                if (nx.entry.next !== true && nx.entry.left) parts.push("осталось " + nx.entry.left)
                return parts.join(" · ")
            }
            color: Qt.rgba(1, 1, 1, 0.7); font.family: Theme.font; font.pixelSize: 22; font.weight: 500
        }
        Text {
            text: "OK — смотреть"
            color: Qt.rgba(1, 1, 1, 0.45); font.family: Theme.font; font.pixelSize: 18; font.weight: 500
        }
    }
}
