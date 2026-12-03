import QtQuick
import App
import "YouTubePages.js" as Pages

// A YouTube channel (docs/25-youtube.md): its avatar, name and «@handle • подписчики • видео», the tabs
// «Видео» / «Плейлисты», and the cards four to a row; the next page loads when the ring reaches the last
// row. D-pad rows: 0 = the tabs (and «Детям»), 1… = the rows of cards.
// «Детям» (kids mode, stage 6 — docs/27-kids-mode.md): with the kids PIN, the channel's newest videos go onto
// the kids screen, or come off it. Only where a kids profile exists.
FocusScope {
    id: page
    property var seed: ({})                 // {id: "UC…", title, poster}
    property string tab: "videos"
    property var head: ({})                 // the page's own header (title, subtitle, thumb, banner)
    property var items: []
    property string next: ""
    property bool loading: false
    property bool moreBusy: false
    property bool pageFailed: false
    property var completedPages: []
    property string error: ""
    property int _gen: 0
    property bool _landed: false
    signal openItem(var item)
    signal back()

    readonly property var tabs: ["videos", "playlists"]
    readonly property string chId: seed.id || ""
    readonly property bool kidsBtn: KidsMode.configured && !KidsMode.active && chId !== ""
    readonly property bool kidsAllowed: KidsMode.channels.length >= 0 && KidsMode.channelAllowed(chId)   // re-read on mediaChanged
    function toggleKids() {
        var name = String(page.head.title || page.seed.title || "")
        pinLoader.active = true
        pinLoader.item.open("media", { kind: "channel", on: !page.kidsAllowed, name: name,
                               item: { id: page.chId, title: name, thumb: String(page.head.thumb || page.seed.poster || "") } })
    }

    onSeedChanged: Qt.callLater(load)   // after the id binding has followed the new seed
    function load() {
        var gen = ++_gen
        moreBusy = false
        pageFailed = false
        completedPages = []
        head = ({})
        if (page.kidsBtn) KidsMode.loadMedia(false)   // whether «Детям» is on, as the gateway has it now
        loading = true; error = ""; items = []; next = ""
        YouTube.get("channel", { id: chId, tab: tab }, function (ok, data, err) {
            if (gen !== page._gen) return
            page.loading = false
            if (!ok) { page.error = err; page.pageFailed = true; return }
            page.head = data
            page.items = Pages.appendItems([], Pages.itemsOf(data), false)
            page.next = data.next || ""
            if (page.items.length === 0) page.error = page.tab === "videos" ? "На канале нет видео" : "У канала нет плейлистов"
            else if (!page._landed) { page._landed = true; dpad.set(1, 0) }   // first load: the ring on the first card
        })
    }
    function loadMore(retry) {
        if (next === "" || moreBusy || loading || (pageFailed && !retry)) return
        const cursor = next
        pageFailed = false
        moreBusy = true
        var gen = _gen
        YouTube.get("channel", { id: chId, tab: tab, next: cursor }, function (ok, data) {
            if (gen !== page._gen) return
            page.moreBusy = false
            if (!ok) { page.pageFailed = true; return }
            page.completedPages = page.completedPages.concat([cursor])
            page.items = Pages.appendItems(page.items, Pages.itemsOf(data), false)
            page.next = Pages.nextCursor(data.next, page.completedPages)
        })
    }
    function retryPage() {
        if (next) loadMore(true)
        else load()
    }
    function setTab(t) {
        if (t === tab) return
        tab = t
        load()
    }

    function rowLens() { return [tabs.length + (kidsBtn ? 1 : 0)].concat(grid.rowLengths(), pageFailed ? [1] : []) }
    function activate(r, c) {
        if (pageFailed && r === rowLens().length - 1) { retryPage(); return }
        if (r === 0) { if (c < tabs.length) setTab(tabs[c]); else page.toggleKids(); return }
        var it = items[(r - 1) * grid.cols + c]
        if (it) page.openItem(it)
    }
    function remoteKey(dir) {
        var m = { up: Qt.Key_Up, down: Qt.Key_Down, left: Qt.Key_Left, right: Qt.Key_Right, ok: Qt.Key_Return, back: Qt.Key_Escape }
        if (m[dir] === undefined || page.pinKey({ key: m[dir], isAutoRepeat: false })) return
        dpad.handle(m[dir])
    }

    Dpad {
        id: dpad
        rowsFn: page.rowLens
        onActivated: (r, c) => page.activate(r, c)
        onBack: page.back()
        onRChanged: {
            flick.contentY = dpad.r <= 1 ? 0 : Math.max(0, gridHolder.y + grid.rowY(dpad.r - 1) - 40)
            if (dpad.r >= grid.rowCount - 1 && dpad.r > 0) page.loadMore()
        }
    }
    Keys.onPressed: (e) => { if (page.pinKey(e) || dpad.handle(e.key)) e.accepted = true }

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
            // banner + header
            Item {
                width: parent.width
                height: 300
                Image {
                    anchors.fill: parent
                    source: page.head.banner || ""
                    fillMode: Image.PreserveAspectCrop
                    asynchronous: true
                    opacity: 0.45
                    sourceSize.width: 1920
                }
                Rectangle {
                    anchors.fill: parent
                    gradient: Gradient {
                        GradientStop { position: 0.0; color: Theme.alpha(Theme.bgBase, 0.2) }
                        GradientStop { position: 1.0; color: Theme.bgBase }
                    }
                }
                Row {
                    x: 80
                    anchors.bottom: parent.bottom
                    anchors.bottomMargin: 20
                    spacing: 32
                    Rectangle {
                        width: 150; height: 150; radius: 75; clip: true
                        color: Qt.rgba(1, 1, 1, 0.08)
                        Image { anchors.fill: parent; source: page.head.thumb || page.seed.poster || ""
                                fillMode: Image.PreserveAspectCrop; asynchronous: true; sourceSize.width: 300 }
                    }
                    Column {
                        anchors.verticalCenter: parent.verticalCenter
                        spacing: 10
                        Text { text: "YOUTUBE · КАНАЛ"; color: Theme.accent; font.family: Theme.font; font.weight: 800
                               font.pixelSize: 14; font.letterSpacing: 1.8 }
                        Text { text: page.head.title || page.seed.title || ""; color: "#f6f8fc"; font.family: Theme.font
                               font.weight: 800; font.pixelSize: 46; width: 1400; elide: Text.ElideRight }
                        Text { text: page.head.subtitle || page.seed.meta || ""; color: Theme.text2; font.family: Theme.font
                               font.weight: 600; font.pixelSize: 19; width: 1400; elide: Text.ElideRight }
                    }
                }
            }
            // the tabs (row 0)
            Row {
                x: 80
                topPadding: 14
                bottomPadding: 10
                spacing: 16
                Repeater {
                    model: page.tabs
                    delegate: Rectangle {
                        required property string modelData
                        required property int index
                        readonly property bool foc: dpad.r === 0 && dpad.c === index
                        readonly property bool on: page.tab === modelData
                        width: tabT.implicitWidth + 44; height: 52; radius: 26
                        color: on ? Theme.alpha(Theme.accent, 0.22) : (foc ? Qt.rgba(1, 1, 1, 0.14) : Theme.surface2)
                        border.color: foc ? "#ffffff" : (on ? Theme.accent : Theme.border2)
                        border.width: foc ? 4 : 1
                        Text { id: tabT; anchors.centerIn: parent; text: parent.modelData === "videos" ? "Видео" : "Плейлисты"
                               color: parent.on ? Theme.accent : Theme.text1; font.family: Theme.font; font.weight: 800; font.pixelSize: 19 }
                        MouseArea { anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                                    onEntered: dpad.set(0, parent.index); onClicked: { dpad.set(0, parent.index); page.setTab(parent.modelData) } }
                    }
                }
                // «Детям»: a state (allowed: mint, with a tick) and an action (the PIN panel).
                Rectangle {
                    id: kidsPill
                    visible: page.kidsBtn
                    readonly property bool foc: dpad.r === 0 && dpad.c === page.tabs.length && !(pinLoader.item && pinLoader.item.opened)
                    width: kidsRow.implicitWidth + 40; height: 52; radius: 26
                    color: page.kidsAllowed ? Qt.rgba(0.37, 0.88, 0.71, 0.18) : (foc ? Qt.rgba(1, 1, 1, 0.14) : Theme.surface2)
                    border.color: foc ? "#ffffff" : (page.kidsAllowed ? "#5ee0b5" : Theme.border2)
                    border.width: foc ? 4 : 1
                    Row {
                        id: kidsRow
                        anchors.centerIn: parent
                        spacing: 10
                        Glyph { name: page.kidsAllowed ? "check" : "baby"; size: 22; stroke: 2.4
                                color: page.kidsAllowed ? "#5ee0b5" : Theme.text1; anchors.verticalCenter: parent.verticalCenter }
                        Text { text: page.kidsAllowed ? "Можно детям" : "Детям"; anchors.verticalCenter: parent.verticalCenter
                               color: page.kidsAllowed ? "#5ee0b5" : Theme.text1; font.family: Theme.font; font.weight: 800; font.pixelSize: 19 }
                    }
                    MouseArea { anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                                onEntered: dpad.set(0, page.tabs.length); onClicked: { dpad.set(0, page.tabs.length); page.toggleKids() } }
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
                    focusRow: dpad.r - 1
                    focusCol: dpad.c
                    onActivated: (i) => page.openItem(page.items[i])
                    onHovered: (r, c) => dpad.set(r + 1, c)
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

    // The kids PIN pad («Детям») is built the first time it is asked for (04.11.2026): every channel page built it,
    // hidden, though only a grown-up with a kids profile ever opens it.
    function pinKey(e) { return pinLoader.item ? pinLoader.item.handleKey(e) : false }
    Loader { id: pinLoader; anchors.fill: parent; z: 500; active: false; sourceComponent: PinPad { anchors.fill: parent } }
}
