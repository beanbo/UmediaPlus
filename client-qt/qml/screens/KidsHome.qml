import QtQuick
import App

// Kids mode's Home (docs/27-kids-mode.md, the plan's mockup 2). Shown in place of HomeScreen while
// KidsMode.active. Big cards, few words, a few shelves cut from the kids catalog the gateway already
// filtered (Catalog holds nothing else in this mode): «Смотрим дальше», «Мультфильмы», «Мультсериалы»,
// «Про природу». The tabs at the top narrow it to one shelf. «Взрослым» in the corner — or «Назад»
// held for 2.5 s — opens the grown-ups' PIN panel; nothing else here leads out of the mode.
// Stage 6: «Видео» — a shelf per YouTube channel a grown-up allowed, its newest videos — and «Песенки», the
// YouTube Music playlists they allowed (KidsMode.channels / songs). A video plays at once and its end comes
// back here; a playlist plays from its first song on repeat. Nothing else of YouTube is reachable.
// «Попросить у взрослых» (2026-10-30): the grown-ups' answer to what the child asked Трой for comes up here once
// (KidsAnswer) — «Можно!» plays the title.
Item {
    id: kh
    focus: true

    signal openTitle(string id)
    signal openPlayer(var entry)
    signal openVideo(var item)          // a YouTube card of an allowed channel
    signal openSongs(var item)          // {ref, title, poster}: an allowed playlist
    signal playTitle(string id)         // «Можно!» → «Смотреть»: the title's page, then its main button

    // Home's «Продолжить просмотр» list — HomeScreen stays alive under this screen and rebuilds it from
    // the ACTIVE profile's history, which in kids mode is the child's. Only titles of the kids catalog.
    readonly property bool hasKidsCatalog: Catalog.origin === "gateway" || Catalog.origin === "cache"
    property var continueList: []
    readonly property var conts: {
        const revision = Catalog.revision
        const rules = KidsMode.episodeRules
        const result = []
        for (const card of continueList) {
            const title = Catalog.title(card.id)
            if (!title || title.id === undefined) continue
            const blocked = rules[card.id] || {}
            if (!blocked[(card.s || 0) + ":" + (card.e || 0)]) {
                result.push(card)
            } else {
                const next = Catalog.nextEpisode(card.id,card.s,card.e)
                if (next && next.e && !next.guessed)
                    result.push(Object.assign({},card,{s:next.s,e:next.e,ep:next.title,still:next.still,
                                                        progress:0,posMs:0,durMs:0,next:true,left:""}))
            }
        }
        return result
    }

    // ---- the catalog in shelves ----------------------------------------------------------------
    readonly property var catOrder: ["toons", "toonSeries", "nature", "documentaries", "other"]
    readonly property var catNames: ({ toons: "Мультфильмы", toonSeries: "Мультсериалы",
                                       nature: "Про природу", documentaries: "Документальные", other: "Ещё для детей" })
    property var cats: ({ toons: [], toonSeries: [], nature: [], documentaries: [], other: [] })
    // «Любимое» (the heart on the kids title page): the child's own list, newest first, only what the kids catalog has.
    property var favs: []
    function catOf(t) {
        var g = (t.genres || []).map(function (x) { return String(x).toLowerCase() })
        function has(xs) { return xs.some(function (x) { return g.indexOf(x) >= 0 }) }
        if (has(["documentary", "документальный"])) {
            var topics = g.concat(t.keywords || [], t.tags || []).map(function (v) { return String(v).toLowerCase() })
            return topics.some(function (v) { return /природ|животн|дикая жизнь|wildlife|nature|natural history|animal|океан|ocean/.test(v) })
                ? "nature" : "documentaries"
        }
        if (has(["animation", "мультфильм", "мультсериал"])) return t.type === "series" ? "toonSeries" : "toons"
        return "other"
    }
    function rebuild() {
        var out = { toons: [], toonSeries: [], nature: [], documentaries: [], other: [] }
        var all = Catalog.search("")
        for (var i = 0; i < all.length; i++) {
            var t = all[i]
            if (!t || t.id === undefined || t.available === false) continue
            out[catOf(t)].push(t)
        }
        for (var k in out)
            out[k].sort(function (a, b) { return ((b.imdb || 0) - (a.imdb || 0)) || String(a.title).localeCompare(String(b.title)) })
        cats = out
        var f = [], ids = Watchlist.ids()
        for (var j = 0; j < ids.length; j++) {
            var ft = Catalog.title(ids[j])
            if (ft && ft.id !== undefined && ft.available !== false) f.push(ft)
        }
        favs = f
    }
    Connections { target: Catalog; function onRevisionChanged() { if (kh.visible) kh.rebuild() } }
    Connections { target: Watchlist; function onChanged() { if (kh.visible) kh.rebuild() } }
    onVisibleChanged: if (visible) { rebuild(); scrollToRow(); KidsMode.loadMedia(true); Qt.callLater(kh.maybeAnswer) }
    Component.onCompleted: { rebuild(); if (visible) KidsMode.loadMedia(true) }

    // ---- YouTube channels and songs (stage 6) ----------------------------------------------------
    // A channel shows once YouTube gave its videos (none, or no answer: no shelf).
    readonly property var vidChannels: KidsMode.channels.filter(function (c) { return c.items !== undefined && c.items.length > 0 })
    readonly property var songList: KidsMode.songs

    // «Всё» and every shelf that has something; «Ещё для детей» lives under «Всё» only.
    readonly property var tabs: {
        var a = [{ k: "all", n: "Всё" }]
        if (favs.length > 0) a.push({ k: "favs", n: "Любимое" })
        for (var i = 0; i < 3; i++) {
            var k = catOrder[i]
            if ((cats[k] || []).length > 0) a.push({ k: k, n: catNames[k] })
        }
        if (songList.length > 0) a.push({ k: "songs", n: "Песенки" })
        if (vidChannels.length > 0) a.push({ k: "video", n: "Видео" })
        return a
    }
    property string section: "all"
    onTabsChanged: if (!tabs.some(function (t) { return t.k === kh.section })) section = "all"

    // What is drawn under the header: [{title, kind: "cont"|"poster"|"song"|"video", items}]. «Всё» = one shelf
    // per category, «Песенки», a shelf per channel; a tab = its category six to a row («Видео»: the channels).
    readonly property var rowsModel: {
        var out = []
        if (section === "all" || section === "video") {
            if (section === "all") {
                if (conts.length > 0) out.push({ title: "Смотрим дальше", kind: "cont", items: conts })
                if (favs.length > 0) out.push({ title: "Любимое", kind: "poster", items: favs })
                for (var i = 0; i < catOrder.length; i++) {
                    var k = catOrder[i]
                    if ((cats[k] || []).length > 0) out.push({ title: catNames[k], kind: "poster", items: cats[k] })
                }
                if (songList.length > 0) out.push({ title: "Песенки", kind: "song", items: songList })
            }
            for (var c = 0; c < vidChannels.length; c++)
                out.push({ title: vidChannels[c].title, kind: "video", items: vidChannels[c].items })
        } else if (section === "songs") {
            for (var s = 0; s < songList.length; s += 6)
                out.push({ title: s === 0 ? "Песенки" : "", kind: "song", items: songList.slice(s, s + 6) })
        } else {
            var items = section === "favs" ? favs : (cats[section] || [])
            for (var j = 0; j < items.length; j += 6)
                out.push({ title: j === 0 ? (section === "favs" ? "Любимое" : catNames[section]) : "", kind: "poster",
                           items: items.slice(j, j + 6) })
        }
        return out
    }
    readonly property bool empty: rowsModel.length === 0

    // ---- D-pad ---------------------------------------------------------------------------------
    // Row 0: the tabs, then «Взрослым». Rows 1..: the shelves.
    function rowLens() {
        var a = [tabs.length + 1]
        for (var i = 0; i < rowsModel.length; i++) a.push(rowsModel[i].items.length)
        return a
    }
    function isFoc(r, c) { return dpad.r === r && dpad.c === c && !pinPad.opened }
    function activate(r, c) {
        if (r === 0) {
            if (c < tabs.length) section = tabs[c].k
            else pinPad.open("exit")
            return
        }
        var row = rowsModel[r - 1]
        var it = row ? row.items[c] : undefined
        if (!it) return
        if (row.kind === "cont") openPlayer(it)
        else if (row.kind === "video") openVideo(it)
        else if (row.kind === "song") openSongs(it)
        else openTitle(it.id)
    }
    function backToTop() {
        var i = 0
        for (var t = 0; t < tabs.length; t++) if (tabs[t].k === section) i = t
        dpad.set(0, i)
    }
    Dpad {
        id: dpad
        rowsFn: kh.rowLens
        onActivated: (r, c) => kh.activate(r, c)
        onBack: kh.backToTop()
    }
    Connections { target: dpad; function onRChanged() { kh.scrollToRow() } }
    function scrollToRow() {
        if (dpad.r <= 0) { flick.contentY = 0; return }
        var it = rowsRep.itemAt(dpad.r - 1)
        if (!it) return
        flick.contentY = Math.max(0, Math.min(it.y - 30, flick.contentHeight - flick.height))
    }
    // A new section or a rebuilt catalog: keep focus on something that exists.
    onRowsModelChanged: Qt.callLater(function () { dpad.set(dpad.r, dpad.c); kh.scrollToRow() })
    // Into kids mode: start at the top, on the first shelf if there is one.
    function reset() {
        section = "all"
        pinPad.opened = false
        dpad.set(rowsModel.length > 0 ? 1 : 0, 0)
        flick.contentY = 0
    }

    // «Назад» held 2.5 s also opens the PIN panel (the corner button is easy to miss); a short press
    // goes back to the tabs.
    Timer { id: backHold; interval: 2500; onTriggered: if (!pinPad.opened) pinPad.open("exit") }
    Keys.onReleased: (e) => { if (e.key === Qt.Key_Back || e.key === Qt.Key_Escape) backHold.stop() }
    Keys.onPressed: (e) => {
        if (pinPad.handleKey(e) || doneKey(e.key) || answerCard.handleKey(e.key)) { e.accepted = true; return }
        if ((e.key === Qt.Key_Back || e.key === Qt.Key_Escape) && !e.isAutoRepeat) backHold.restart()
        if (dpad.handle(e.key)) e.accepted = true
    }
    // The phone's D-pad (#38), through the same paths.
    function remoteKey(dir) {
        var m = { up: Qt.Key_Up, down: Qt.Key_Down, left: Qt.Key_Left,
                  right: Qt.Key_Right, ok: Qt.Key_Return, back: Qt.Key_Escape }
        if (m[dir] === undefined) return
        if (pinPad.handleKey({ key: m[dir], isAutoRepeat: false }) || doneKey(m[dir]) || answerCard.handleKey(m[dir])) return
        dpad.handle(m[dir])
    }

    // ---- screen time (stage 4) -------------------------------------------------------------------
    // The day's time is up, or it is bedtime, or a break after a row of episodes (the kids settings, mockup 7): the
    // shelves are covered and only the grown-ups' two buttons are left — «+15 минут» (a break: «Без перерыва») and
    // «Взрослым», both behind the PIN. A break lifts by itself.
    readonly property bool done: KidsMode.blocked
    readonly property bool onBreak: KidsMode.timeState === "break"
    // At bedtime more minutes change nothing (bedtime comes first): only the grown-ups' door.
    readonly property var doneButtons: KidsMode.timeState === "bed" ? [{ n: "Взрослым", g: "lock", m: "exit" }]
        : kh.onBreak ? [{ n: "Без перерыва", g: "clock", m: "nobreak" }, { n: "Взрослым", g: "lock", m: "exit" }]
        : [{ n: "+15 минут", g: "plus", m: "extend" }, { n: "Взрослым", g: "lock", m: "exit" }]
    property int doneIdx: 0
    onDoneChanged: { doneIdx = 0; maybeAnswer() }
    onDoneButtonsChanged: doneIdx = 0
    function doneKey(k) {
        if (!done) return false
        if (k === Qt.Key_Left) doneIdx = Math.max(0, doneIdx - 1)
        else if (k === Qt.Key_Right) doneIdx = Math.min(doneButtons.length - 1, doneIdx + 1)
        else if (k === Qt.Key_Return || k === Qt.Key_Enter || k === Qt.Key_Select)
            pinPad.open(doneButtons[doneIdx].m)
        return true   // everything else, «Назад» included, stays on this screen
    }
    function minutesWord(n) {
        var m10 = n % 10, m100 = n % 100
        if (m10 === 1 && m100 !== 11) return "минута"
        if (m10 >= 2 && m10 <= 4 && (m100 < 12 || m100 > 14)) return "минуты"
        return "минут"
    }
    readonly property int leftMin: Math.ceil(KidsMode.leftSec / 60)

    // ---- look ----------------------------------------------------------------------------------
    readonly property color kidBg: "#161a3d"
    readonly property color sun: "#ffd23f"
    Rectangle {
        anchors.fill: parent
        gradient: Gradient {
            GradientStop { position: 0.0; color: "#1f1d52" }
            GradientStop { position: 0.55; color: kh.kidBg }
            GradientStop { position: 1.0; color: "#122a3a" }
        }
    }
    // Two soft glows, the mockup's sky.
    Rectangle { x: 1300; y: -420; width: 1100; height: 1100; radius: 550; color: "#7c5cff"; opacity: 0.16 }
    Rectangle { x: -380; y: 640; width: 900; height: 900; radius: 450; color: "#20aaaa"; opacity: 0.10 }

    // header (row 0)
    Item {
        id: header
        x: 64; y: 0; z: 30
        width: parent.width - 128; height: 120
        Row {
            anchors.verticalCenter: parent.verticalCenter
            spacing: 22
            KidsFox { size: 72; anchors.verticalCenter: parent.verticalCenter }
            Text {
                anchors.verticalCenter: parent.verticalCenter
                text: "Привет!"
                color: "#ffffff"; font.family: Theme.font; font.pixelSize: 36; font.weight: 800
            }
            Item { width: 18; height: 1 }
            Row {
                anchors.verticalCenter: parent.verticalCenter
                spacing: 14
                Repeater {
                    model: kh.tabs
                    delegate: Rectangle {
                        id: tab
                        required property int index
                        required property var modelData
                        readonly property bool on: kh.section === modelData.k
                        readonly property bool foc: kh.isFoc(0, index)
                        height: 54; width: tabTxt.implicitWidth + 48; radius: 27
                        color: on ? kh.sun : Qt.rgba(1, 1, 1, foc ? 0.16 : 0.08)
                        border.color: foc ? "#ffffff" : "transparent"; border.width: 3
                        scale: foc && !Settings.reduceMotion ? 1.06 : 1.0
                        Behavior on scale { NumberAnimation { duration: Theme.motionMs(160) } }
                        Text {
                            id: tabTxt
                            anchors.centerIn: parent
                            text: tab.modelData.n
                            color: tab.on ? "#2a1d00" : "#ffffff"
                            font.family: Theme.font; font.pixelSize: 21; font.weight: 800
                        }
                        MouseArea { anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                                    onEntered: dpad.set(0, tab.index); onClicked: kh.activate(0, tab.index) }
                    }
                }
            }
        }
        // How much is left today: a sun that turns orange for the last five minutes.
        Rectangle {
            visible: KidsMode.timeState === "ok" || KidsMode.timeState === "warn"
            readonly property bool warn: KidsMode.timeState === "warn"
            anchors.right: adultBtn.left; anchors.rightMargin: 18; anchors.verticalCenter: parent.verticalCenter
            height: 54; width: timeRow.implicitWidth + 40; radius: 27
            color: warn ? Qt.rgba(1, 0.48, 0.1, 0.22) : Qt.rgba(1, 0.82, 0.25, 0.14)
            Row {
                id: timeRow
                anchors.centerIn: parent
                spacing: 10
                Glyph { name: "wxSun"; size: 26; color: parent.parent.warn ? "#ff9a3d" : kh.sun; anchors.verticalCenter: parent.verticalCenter }
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: "Ещё " + kh.leftMin + " " + kh.minutesWord(kh.leftMin)
                    color: parent.parent.warn ? "#ff9a3d" : kh.sun
                    font.family: Theme.font; font.pixelSize: 21; font.weight: 800
                }
            }
        }
        // «Взрослым»: quiet on purpose, the grown-ups' door.
        Rectangle {
            id: adultBtn
            readonly property bool foc: kh.isFoc(0, kh.tabs.length)
            anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter
            height: 48; width: adultRow.implicitWidth + 36; radius: 12
            color: foc ? Qt.rgba(1, 1, 1, 0.12) : "transparent"
            border.color: foc ? "#ffffff" : Qt.rgba(1, 1, 1, 0.16); border.width: foc ? 3 : 1
            Row {
                id: adultRow
                anchors.centerIn: parent
                spacing: 8
                Glyph { name: "lock"; size: 18; color: adultBtn.foc ? "#ffffff" : Qt.rgba(1, 1, 1, 0.45); anchors.verticalCenter: parent.verticalCenter }
                Text { text: "Взрослым"; anchors.verticalCenter: parent.verticalCenter
                       color: adultBtn.foc ? "#ffffff" : Qt.rgba(1, 1, 1, 0.45)
                       font.family: Theme.font; font.pixelSize: 17; font.weight: 600 }
            }
            MouseArea { anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                        onEntered: dpad.set(0, kh.tabs.length); onClicked: kh.activate(0, kh.tabs.length) }
        }
    }

    // shelves (rows 1..)
    Flickable {
        id: flick
        anchors.left: parent.left; anchors.right: parent.right
        anchors.top: header.bottom; anchors.bottom: parent.bottom
        contentHeight: shelves.height + 160
        interactive: false
        clip: true
        Behavior on contentY { NumberAnimation { duration: Theme.motionMs(260); easing.type: Easing.OutCubic } }

        Column {
            id: shelves
            x: 64; y: 20
            width: kh.width - 64
            spacing: 44
            Repeater {
                id: rowsRep
                model: kh.rowsModel
                delegate: Column {
                    id: shelf
                    required property int index
                    required property var modelData
                    readonly property bool wide: modelData.kind === "cont"
                    readonly property bool video: modelData.kind === "video"
                    readonly property bool song: modelData.kind === "song"
                    // Sized so «Смотрим дальше» and the first shelf both fit above the hint at the bottom.
                    readonly property int cardW: wide ? 520 : video ? 420 : song ? 260 : 230
                    readonly property int cardH: wide ? 292 : video ? 236 : song ? 260 : 345
                    width: shelves.width
                    spacing: 18
                    Text {
                        visible: shelf.modelData.title !== ""
                        text: shelf.modelData.title
                        color: "#ffffff"; font.family: Theme.font; font.pixelSize: 32; font.weight: 800
                    }
                    ListView {
                        id: lv
                        width: parent.width; height: shelf.cardH + 30
                        orientation: ListView.Horizontal
                        spacing: 30
                        interactive: false
                        clip: false
                        topMargin: 15
                        highlightRangeMode: ListView.ApplyRange
                        preferredHighlightBegin: 0
                        preferredHighlightEnd: width - shelf.cardW - 160
                        highlightMoveDuration: 240
                        model: shelf.modelData.items
                        Connections {
                            target: dpad
                            function onCChanged() { if (dpad.r === shelf.index + 1) lv.currentIndex = dpad.c }
                            function onRChanged() { if (dpad.r === shelf.index + 1) lv.currentIndex = dpad.c }
                        }
                        delegate: Item {
                            id: card
                            required property int index
                            required property var modelData
                            readonly property bool foc: kh.isFoc(shelf.index + 1, index)
                            readonly property var t: modelData
                            width: shelf.cardW; height: shelf.cardH
                            scale: foc && !Settings.reduceMotion ? 1.05 : 1.0
                            z: foc ? 2 : 0
                            Behavior on scale { NumberAnimation { duration: Theme.motionMs(200); easing.type: Easing.OutCubic } }
                            Rectangle {
                                anchors.fill: parent
                                radius: shelf.wide ? 28 : 24
                                clip: true
                                color: "#262c63"
                                // A YouTube video or a playlist: its own picture (hqdefault.jpg is 4:3 with the 16:9
                                // frame inside — the crop takes the bars away).
                                Image {
                                    visible: shelf.video || shelf.song
                                    anchors.fill: parent
                                    source: visible && card.t.poster !== undefined ? card.t.poster : ""
                                    fillMode: Image.PreserveAspectCrop
                                    asynchronous: true
                                    sourceSize.width: shelf.cardW
                                }
                                ArtRect {
                                    visible: !shelf.video && !shelf.song
                                    anchors.fill: parent
                                    c0: card.t.g0 !== undefined ? card.t.g0 : "#3a4a9a"
                                    c1: card.t.g1 !== undefined ? card.t.g1 : "#7c5cff"
                                    angle: card.t.ga !== undefined ? card.t.ga : 140
                                    cropTop: shelf.wide
                                    posterUrl: !visible ? ""
                                               : shelf.wide && card.t.still !== undefined && card.t.still !== "" ? card.t.still
                                               : (card.t.poster !== undefined ? card.t.poster : "")
                                }
                                Rectangle {
                                    anchors.fill: parent
                                    gradient: Gradient {
                                        GradientStop { position: 0.45; color: "transparent" }
                                        GradientStop { position: 1.0; color: Qt.rgba(0.04, 0.04, 0.12, 0.82) }
                                    }
                                }
                                // A big yellow play button on «Смотрим дальше»: OK starts the episode at once.
                                Rectangle {
                                    visible: shelf.wide
                                    anchors.right: parent.right; anchors.top: parent.top; anchors.margins: 22
                                    width: 64; height: 64; radius: 32; color: kh.sun
                                    Glyph { name: "play"; size: 28; color: "#2a1d00"; anchors.centerIn: parent; anchors.horizontalCenterOffset: 3 }
                                }
                                // A playlist: a yellow note; a video: how long it is.
                                Rectangle {
                                    visible: shelf.song
                                    anchors.right: parent.right; anchors.top: parent.top; anchors.margins: 18
                                    width: 56; height: 56; radius: 28; color: kh.sun
                                    Glyph { name: "music"; size: 26; color: "#2a1d00"; anchors.centerIn: parent }
                                }
                                Rectangle {
                                    visible: shelf.video && card.t.length !== undefined && card.t.length !== ""
                                    anchors.right: parent.right; anchors.top: parent.top; anchors.margins: 14
                                    height: 34; width: lenTxt.implicitWidth + 20; radius: 10
                                    color: Qt.rgba(0.04, 0.04, 0.12, 0.8)
                                    Text { id: lenTxt; anchors.centerIn: parent; text: card.t.length !== undefined ? card.t.length : ""
                                           color: "#ffffff"; font.family: Theme.font; font.pixelSize: 18; font.weight: 800 }
                                }
                                Column {
                                    anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
                                    anchors.margins: shelf.wide ? 24 : 18
                                    spacing: 6
                                    Text {
                                        width: parent.width
                                        text: card.t.title !== undefined ? card.t.title : ""
                                        color: "#ffffff"; font.family: Theme.font
                                        font.pixelSize: shelf.wide ? 34 : shelf.video ? 20 : 22; font.weight: 800
                                        wrapMode: Text.WordWrap; maximumLineCount: 2; elide: Text.ElideRight
                                    }
                                    Text {
                                        visible: shelf.wide && (card.t.s || 0) > 0
                                        text: (card.t.s || 1) + " сезон · " + (card.t.e || 1) + " серия"
                                        color: Qt.rgba(1, 1, 1, 0.85); font.family: Theme.font; font.pixelSize: 19; font.weight: 700
                                    }
                                    Rectangle {
                                        visible: shelf.wide
                                        width: parent.width; height: 8; radius: 4
                                        color: Qt.rgba(1, 1, 1, 0.25)
                                        Rectangle {
                                            width: parent.width * Math.max(0.03, Math.min(1, card.t.progress || 0))
                                            height: parent.height; radius: 4; color: kh.sun
                                        }
                                    }
                                }
                            }
                            // The ring: white, as everywhere on the TV — the accent is for state.
                            Rectangle {
                                anchors.fill: parent; anchors.margins: -9
                                radius: (shelf.wide ? 28 : 24) + 9
                                color: "transparent"; border.color: "#ffffff"; border.width: 5
                                visible: card.foc
                            }
                            MouseArea {
                                anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                                onEntered: dpad.set(shelf.index + 1, card.index)
                                onClicked: kh.activate(shelf.index + 1, card.index)
                            }
                        }
                    }
                }
            }
        }
    }

    // Nothing on the kids list yet (or no catalog at all — the PC is off and nothing was cached).
    Column {
        visible: kh.empty
        anchors.centerIn: parent
        spacing: 14
        KidsFox { size: 120; anchors.horizontalCenter: parent.horizontalCenter }
        Text {
            anchors.horizontalCenter: parent.horizontalCenter
            text: kh.hasKidsCatalog ? "Мультиков пока нет" : "Детская медиатека пока недоступна"
            color: "#ffffff"; font.family: Theme.font; font.pixelSize: 40; font.weight: 800
        }
        Text {
            anchors.horizontalCenter: parent.horizontalCenter
            text: kh.hasKidsCatalog ? "Взрослые могут добавить их в разделе «Что можно детям»" : "Проверьте связь с домашним ПК. Загрузим список, когда он ответит."
            color: Qt.rgba(1, 1, 1, 0.6); font.family: Theme.font; font.pixelSize: 22; font.weight: 600
        }
    }

    // The schedule turned the mode on («Сам включается»): for a grown-up who wonders why, a while in place of the hint.
    property string autoNote: ""
    Timer { id: autoNoteTimer; interval: 20000; onTriggered: kh.autoNote = "" }
    Connections {
        target: KidsMode
        function onAutoEntered(when) { kh.autoNote = when; autoNoteTimer.restart() }
        function onActiveChanged() { if (!KidsMode.active) { kh.autoNote = ""; answerCard.ask = ({}) } }
        function onAsksChanged() { kh.maybeAnswer() }
    }

    // ---- «Попросить у взрослых»: the grown-ups' answer, once, while nothing covers the shelves ------------------
    function maybeAnswer() {
        if (!kh.visible || kh.done || pinPad.opened || answerCard.opened) return
        var a = KidsMode.answer
        if (a && a.id !== undefined) answerCard.show(a)
    }
    Connections { target: pinPad; function onOpenedChanged() { if (!pinPad.opened) kh.maybeAnswer() } }
    KidsAnswer {
        id: answerCard
        anchors.fill: parent
        z: 250
        onWatch: (id) => kh.playTitle(id)
    }
    Rectangle {
        visible: kh.autoNote !== "" && !kh.done
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom; anchors.bottomMargin: 26
        z: 21
        height: 56; width: autoRow.implicitWidth + 52; radius: 28
        color: Qt.rgba(0.055, 0.063, 0.15, 0.94)
        border.color: Qt.rgba(1, 1, 1, 0.12)
        Row {
            id: autoRow
            anchors.centerIn: parent
            spacing: 12
            Glyph { name: "clock"; size: 22; color: kh.sun; anchors.verticalCenter: parent.verticalCenter }
            Text {
                anchors.verticalCenter: parent.verticalCenter
                text: "Детский режим включился сам: " + kh.autoNote + " · выйти — «Взрослым»"
                color: "#ffffff"; font.family: Theme.font; font.pixelSize: 20; font.weight: 700
            }
        }
    }
    // A hint at the bottom: a child who cannot read can still ask Трой.
    Rectangle {
        visible: !kh.empty && (kh.cats.toons.length + kh.cats.toonSeries.length) > 0 && kh.autoNote === ""
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom; anchors.bottomMargin: 26
        z: 20
        height: 56; width: sayRow.implicitWidth + 52; radius: 28
        color: Qt.rgba(0.055, 0.063, 0.15, 0.9)
        border.color: Qt.rgba(1, 1, 1, 0.12)
        Row {
            id: sayRow
            anchors.centerIn: parent
            spacing: 12
            Glyph { name: "mic"; size: 22; color: kh.sun; anchors.verticalCenter: parent.verticalCenter }
            Text {
                anchors.verticalCenter: parent.verticalCenter
                text: "Скажи: «Трой, включи " + kh.sayTitle + "»"
                color: "#ffffff"; font.family: Theme.font; font.pixelSize: 20; font.weight: 700
            }
        }
    }
    readonly property string sayTitle: cats.toonSeries.length > 0 ? cats.toonSeries[0].title
                                       : cats.toons.length > 0 ? cats.toons[0].title : ""

    // «На сегодня всё» / «Пора спать» (the plan's mockup 6).
    Rectangle {
        visible: kh.done
        anchors.fill: parent
        z: 300
        gradient: Gradient {
            GradientStop { position: 0.0; color: "#2b2470" }
            GradientStop { position: 0.6; color: "#0f1130" }
        }
        MouseArea { anchors.fill: parent }
        // The moon: a sunny disc with a second one in the sky's colour over it. A break: the fox.
        KidsFox { visible: kh.onBreak; size: 230; anchors.horizontalCenter: parent.horizontalCenter; y: 140 }
        Item {
            visible: !kh.onBreak
            anchors.horizontalCenter: parent.horizontalCenter
            y: 150; width: 200; height: 200
            Rectangle { anchors.fill: parent; radius: 100; color: kh.sun }
            Rectangle { x: 62; y: -26; width: 180; height: 180; radius: 90; color: "#2a2470" }
        }
        Rectangle { x: 700; y: 190; width: 10; height: 10; radius: 5; color: "#ffffff"; opacity: 0.8 }
        Rectangle { x: 1240; y: 260; width: 8; height: 8; radius: 4; color: kh.sun }
        Rectangle { x: 1180; y: 130; width: 6; height: 6; radius: 3; color: "#ffffff"; opacity: 0.6 }
        Column {
            anchors.horizontalCenter: parent.horizontalCenter
            y: 420
            spacing: 18
            Text {
                anchors.horizontalCenter: parent.horizontalCenter
                text: KidsMode.timeState === "bed" ? "Пора спать" : kh.onBreak ? "Перерыв!" : "Мультики на сегодня закончились"
                color: "#ffffff"; font.family: Theme.font; font.pixelSize: 64; font.weight: 800
            }
            Text {
                anchors.horizontalCenter: parent.horizontalCenter
                text: KidsMode.timeState === "bed" ? "Спокойной ночи! Мультики будут завтра с " + KidsMode.bedTo
                      : kh.onBreak ? "Пора размяться! Мультики будут " + KidsMode.breakLeftText + "."
                                                   : "Завтра будут снова!"
                color: Qt.rgba(1, 1, 1, 0.8); font.family: Theme.font; font.pixelSize: 32; font.weight: 700
            }
        }
        Row {
            anchors.horizontalCenter: parent.horizontalCenter
            y: 820
            spacing: 26
            Repeater {
                model: kh.doneButtons
                delegate: Rectangle {
                    id: db
                    required property int index
                    required property var modelData
                    readonly property bool foc: kh.doneIdx === index && !pinPad.opened
                    height: 64; width: dbRow.implicitWidth + 56; radius: 32
                    color: Qt.rgba(1, 1, 1, foc ? 0.16 : 0.06)
                    border.color: foc ? "#ffffff" : Qt.rgba(1, 1, 1, 0.16); border.width: foc ? 3 : 1
                    Row {
                        id: dbRow
                        anchors.centerIn: parent
                        spacing: 10
                        Glyph { name: db.modelData.g; size: 20; color: Qt.rgba(1, 1, 1, db.foc ? 1 : 0.6); anchors.verticalCenter: parent.verticalCenter }
                        Text { text: db.modelData.n; color: Qt.rgba(1, 1, 1, db.foc ? 1 : 0.6); anchors.verticalCenter: parent.verticalCenter
                               font.family: Theme.font; font.pixelSize: 21; font.weight: 700 }
                    }
                    MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor
                                onClicked: { kh.doneIdx = db.index; pinPad.open(db.modelData.m) } }
                }
            }
        }
        Text {
            anchors.horizontalCenter: parent.horizontalCenter
            y: 905
            text: KidsMode.timeState === "bed"
                  ? (KidsMode.voiceAdults.length > 0 ? "Взрослым: выйти из детского режима — по PIN или «Трой, выключи детский режим»."
                                                     : "Взрослым: выйти из детского режима — по PIN.")
                  : kh.onBreak ? "Взрослым: PIN — и можно смотреть дальше без перерыва."
                                               : "Взрослым: PIN — и мультики продлятся. Или кнопкой в телефоне."
            color: Qt.rgba(1, 1, 1, 0.45); font.family: Theme.font; font.pixelSize: 18; font.weight: 600
        }
    }

    PinPad { id: pinPad; anchors.fill: parent; z: 500 }
}
