import QtQuick
import App

Rectangle {
    id: rail
    property var player: null
    property var entry: ({})
    signal episode(int season, int number)
    readonly property bool music: !!player && player.isMusicPlayer === true
    readonly property bool series: !!player && player.isSeries === true
    readonly property var items: {
        var revision = Catalog.revision
        if (!visible || !player) return []
        return music ? player.tracks : Catalog.episodes(entry.id || "", entry.s || 1)
    }
    color: Theme.bgBase
    Column {
        anchors.fill: parent; anchors.margins: 26; spacing: 16
        Text { text: rail.music ? "Очередь" : "Серии"; color:Theme.text1; font.family:Theme.font; font.pixelSize:36 }
        ListView {
            id:list; width:parent.width; height:parent.height-74; clip:true; model:rail.items; spacing:8
            delegate:Btn {
                required property var modelData
                width:list.width; height:76
                text:modelData.n + " · " + (modelData.title || "")
                focused:modelData.n === Number(rail.entry.e || 1) || activeFocus
                activeFocusOnTab:true
                onClicked: {
                    if (rail.music) rail.player.pickTrack(modelData.n)
                    else rail.episode(rail.entry.s || 1,modelData.n)
                }
                Keys.onReturnPressed: clicked()
                Keys.onEnterPressed: clicked()
            }
        }
    }
}
