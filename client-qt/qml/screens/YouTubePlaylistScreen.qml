import QtQuick
import App
import "YouTubePages.js" as Pages

// A YouTube playlist (docs/25-youtube.md): its picture, name, owner and «N видео • просмотры», «Канал»,
// and its videos four to a row, the next page loading at the last row. A video opens its own page.
// D-pad rows: 0 = the buttons (when the owner is known), then the rows of cards.
FocusScope {
    id: page
    property var seed: ({})                 // {id: "PL…", title, channel, poster, count}
    property var head: ({})
    property var items: []
    property string next: ""
    property bool loading: false
    property bool moreBusy: false
    property bool pageFailed: false
    property var completedPages: []
    property string error: ""
    property int _gen: 0
    signal openItem(var item)
    signal back()

    readonly property bool searchPage: seed.kind === "search"
    readonly property string plId: seed.id || ""
    readonly property string channelId: head.channelId || seed.channelId || ""
    readonly property string channel: head.channel || seed.channel || ""
    readonly property var buttons: !searchPage && channelId !== "" ? ["channel"] : []
    readonly property int row0: buttons.length > 0 ? 1 : 0     // the first grid row's D-pad row

    onSeedChanged: Qt.callLater(load)   // after the id binding has followed the new seed
    function load() {
        var gen = ++_gen
        moreBusy = false
        pageFailed = false
        completedPages = []
        head = ({})
        loading = true; error = ""; items = []; next = ""
        YouTube.get(searchPage ? "search" : "playlist", searchPage ? {q:plId} : {id:plId}, function (ok, data, err) {
            if (gen !== page._gen) return
            page.loading = false
            if (!ok) { page.error = err; page.pageFailed = true; return }
            page.head = data
            page.items = Pages.appendItems([], Pages.itemsOf(data), !page.searchPage)
            page.next = data.next || ""
            if (page.items.length === 0) page.error = page.searchPage ? "На YouTube ничего не найдено" : "В плейлисте нет доступных видео"
            else dpad.set(page.row0, 0)   // the ring on the first video
        })
    }
    function loadMore(retry) {
        if (next === "" || moreBusy || loading || (pageFailed && !retry)) return
        const cursor = next
        pageFailed = false
        moreBusy = true
        var gen = _gen
        YouTube.get(searchPage ? "search" : "playlist", searchPage ? {q:plId,next:cursor} : {id:plId,next:cursor}, function (ok, data) {
            if (gen !== page._gen) return
            page.moreBusy = false
            if (!ok) { page.pageFailed = true; return }
            page.completedPages = page.completedPages.concat([cursor])
            page.items = Pages.appendItems(page.items, Pages.itemsOf(data), !page.searchPage)
            page.next = Pages.nextCursor(data.next, page.completedPages)
        })
    }
    function retryPage() {
        if (next) loadMore(true)
        else load()
    }

    function rowLens() { return (buttons.length > 0 ? [buttons.length] : []).concat(grid.rowLengths(), pageFailed ? [1] : []) }
    function activate(r, c) {
        if (pageFailed && r === rowLens().length - 1) { retryPage(); return }
        if (r < row0) {
            page.openItem({ kind: "channel", id: page.channelId, title: page.channel })
            return
        }
        openAt((r - row0) * grid.cols + c)
    }
    function openAt(index) {
        const it = items[index]
        if (!it) return
        if (searchPage || it.kind !== "video") { page.openItem(it); return }
        page.openItem(Object.assign({}, it, {playlistContext:{
            id:plId, items:items.slice(), at:index, next:next, completed:completedPages.slice()}}))
    }
    function remoteKey(dir) {
        var m = { up: Qt.Key_Up, down: Qt.Key_Down, left: Qt.Key_Left, right: Qt.Key_Right, ok: Qt.Key_Return, back: Qt.Key_Escape }
        if (m[dir] !== undefined) dpad.handle(m[dir])
    }

    Dpad {
        id: dpad
        rowsFn: page.rowLens
        onActivated: (r, c) => page.activate(r, c)
        onBack: page.back()
        onRChanged: {
            var g = dpad.r - page.row0
            flick.contentY = g <= 0 ? 0 : Math.max(0, gridHolder.y + grid.rowY(g) - 40)
            if (g >= grid.rowCount - 2) page.loadMore()
        }
    }
    Keys.onPressed: (e) => { if (dpad.handle(e.key)) e.accepted = true }

    Rectangle { anchors.fill: parent; color: Theme.bgBase }

    Flickable {
        id: flick
        anchors.fill: parent
        contentHeight: col.height + 80
        interactive: false
        clip: true
        Behavior on contentY { NumberAnimation { duration: Theme.motionMs(180); easing.type: Easing.OutCubic } }

        Column {
            id: col
            width: flick.width
            Row {
                x: 80
                topPadding: 70
                bottomPadding: 20
                spacing: 40
                Rectangle {
                    visible: !page.searchPage
                    width: 480; height: 270; radius: 18; clip: true
                    color: Theme.bgRaised
                    Image { anchors.fill: parent; source: page.head.thumb || page.seed.poster || ""
                            fillMode: Image.PreserveAspectCrop; asynchronous: true; sourceSize.width: 480 }
                }
                Column {
                    width: 1200
                    spacing: 12
                    Text { text: page.searchPage ? "ПОИСК YOUTUBE" : "YOUTUBE · ПЛЕЙЛИСТ"; color: Theme.accent; font.family: Theme.font; font.weight: 800
                           font.pixelSize: 14; font.letterSpacing: 1.8 }
                    Text { width: parent.width; text: page.searchPage ? page.plId : page.head.title || page.seed.title || ""; color: "#f6f8fc"
                           font.family: Theme.font; font.weight: 800; font.pixelSize: 42; wrapMode: Text.WordWrap
                           maximumLineCount: 2; elide: Text.ElideRight }
                    Text { visible: text !== ""; text: page.channel; color: Theme.text1; font.family: Theme.font
                           font.weight: 700; font.pixelSize: 21 }
                    Text { width: parent.width; visible: text !== ""; text: page.head.subtitle || page.seed.count || ""
                           color: Theme.text2; font.family: Theme.font; font.weight: 600; font.pixelSize: 18; elide: Text.ElideRight }
                    Text { width: parent.width; visible: text !== ""; text: page.head.description || ""
                           color: Theme.text3; font.family: Theme.font; font.pixelSize: 16; wrapMode: Text.WordWrap
                           maximumLineCount: 2; elide: Text.ElideRight }
                    Text { visible: !page.searchPage && page.items.length > 0
                           text: "ОК на ролике — смотреть отсюда"; color: Theme.text2
                           font.family: Theme.font; font.pixelSize: Theme.readingSize(17) }
                    // «Канал» (row 0)
                    Rectangle {
                        visible: page.buttons.length > 0
                        readonly property bool foc: dpad.r === 0 && page.row0 === 1
                        width: chRow.implicitWidth + 48; height: 60; radius: 16
                        color: foc ? Qt.rgba(1, 1, 1, 0.16) : Theme.surface2
                        border.color: foc ? "#ffffff" : Theme.border2
                        border.width: foc ? 4 : 1
                        Row {
                            id: chRow
                            anchors.centerIn: parent
                            spacing: 10
                            Glyph { name: "video"; size: 20; color: Theme.text1; anchors.verticalCenter: parent.verticalCenter }
                            Text { text: "Канал"; color: Theme.text1; font.family: Theme.font; font.weight: 800; font.pixelSize: 20
                                   anchors.verticalCenter: parent.verticalCenter }
                        }
                        MouseArea { anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                                    onEntered: dpad.set(0, 0); onClicked: page.activate(0, 0) }
                    }
                }
            }
            Item {
                id: gridHolder
                x: 60
                width: parent.width - 60
                height: grid.height
                YtLazyGrid {   // rows built as the ring nears them (04.11.2026)
                    id: grid
                    items: page.items
                    focusRow: dpad.r - page.row0
                    focusCol: dpad.c
                    onActivated: (i) => page.openAt(i)
                    onHovered: (r, c) => dpad.set(r + page.row0, c)
                }
            }
            Btn {
                x: 80
                visible: page.pageFailed
                text: "Загрузить ещё раз"
                focused: dpad.r === page.rowLens().length - 1
                onHoverEntered: dpad.set(page.rowLens().length - 1, 0)
                onClicked: page.retryPage()
            }
            Text {
                x: 80
                visible: text !== ""
                topPadding: 30
                text: page.loading ? "Загружаю…" : page.moreBusy ? "Загружаю ещё…" : page.error
                color: Theme.text3; font.family: Theme.font; font.weight: 600; font.pixelSize: 20
            }
        }
    }
}
