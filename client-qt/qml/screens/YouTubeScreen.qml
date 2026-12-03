import QtQuick
import App

// Channels and playlists remain on a stack so Back restores the selected card.
// Selecting a video opens the player and leaves the stack in place.
FocusScope {
    id: host
    signal play(var item)
    signal closed()

    readonly property int depth: stack.count
    // What is on top, for Трой's «что на экране»: {kind, title}.
    readonly property var topPage: depth > 0 ? JSON.parse(stack.get(depth - 1).seed) : ({})

    ListModel { id: stack }

    function open(item) {
        if (!item || !item.id) return
        var kind = item.kind
        if (kind !== "channel" && kind !== "playlist" && kind !== "search") { host.play(item); return }
        // The channel or playlist may already be on the stack.
        for (var i = stack.count - 1; i >= 0; i--) {
            var s = JSON.parse(stack.get(i).seed)
            if (s.kind === kind && s.id === item.id) { while (stack.count > i + 1) stack.remove(stack.count - 1); return }
        }
        stack.append({ seed: JSON.stringify(item) })
        if (stack.count > 12) stack.remove(0)       // a long walk keeps the last dozen pages
    }
    function reset() { stack.clear() }
    function back() {
        if (stack.count > 0) stack.remove(stack.count - 1)
        if (stack.count === 0) host.closed()
    }
    function remoteKey(dir) {
        var it = rep.count > 0 ? rep.itemAt(rep.count - 1) : null
        if (it && it.item && typeof it.item.remoteKey === "function") it.item.remoteKey(dir)
    }

    Rectangle { anchors.fill: parent; color: Theme.bgBase }

    // Keep the previous page visible while the new one is built in the background.
    property bool topBuilding: false
    Repeater {
        id: rep
        model: stack
        delegate: Loader {
            id: pageLoader
            required property int index
            required property string seed
            readonly property bool isTop: index === host.depth - 1
            readonly property var seedObj: JSON.parse(seed)
            anchors.fill: parent
            asynchronous: true
            visible: isTop || (index === host.depth - 2 && host.topBuilding)
            focus: isTop
            sourceComponent: seedObj.kind === "channel" ? channelComp : playlistComp
            onStatusChanged: if (isTop) host.topBuilding = status === Loader.Loading
            onIsTopChanged: if (isTop) host.topBuilding = status === Loader.Loading
            Component.onCompleted: if (isTop) host.topBuilding = status === Loader.Loading
            onLoaded: { item.seed = seedObj; item.focus = true }
            Connections {
                target: pageLoader.item
                ignoreUnknownSignals: true
                function onOpenItem(it) { host.open(it) }
                function onBack() { host.back() }
            }
        }
    }
    Component { id: channelComp; YouTubeChannelScreen {} }
    Component { id: playlistComp; YouTubePlaylistScreen {} }
}
