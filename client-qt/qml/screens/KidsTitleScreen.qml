import QtQuick
import App

// A title's page in kids mode (docs/27-kids-mode.md, the plan's mockup 3): one big button and the
// episodes as pictures. No ratings, no wall of text, no dub / source / quality choice (the player
// takes the default dub), no «Желаемое», no download. Its episode list follows the same rules as
// TitleScreen's — the same Catalog listing, the same ProgressStore «watched» rule — only drawn simply.
// «Любимое» (the heart) puts the title on the child's own list (Watchlist, its kids-mode half), a shelf of KidsHome.
Item {
    id: kt
    focus: true

    signal back()
    signal openPlayer(var entry)
    signal openTitle(string id)

    property string tid: ""
    readonly property var t: Catalog.revision >= 0 ? Catalog.title(tid) : ({})
    readonly property bool isSeries: t.type === "series"
    readonly property string tName: t.title !== undefined ? t.title : ""
    property int season: 1
    property int _umSeasons: 0
    property var eps: []
    property var contEp: ({ s: 1, e: 1, resume: false })
    property var movieProg: ({})
    readonly property int seasonCount: Math.min(30, _umSeasons > 0 ? _umSeasons : Math.max(1, t.seasons !== undefined ? t.seasons : 1))
    readonly property string _imdbId: Catalog.revision >= 0 ? Catalog.imdbIdFor(tid) : ""
    readonly property bool movieResume: !isSeries && movieProg.progress !== undefined
                                        && movieProg.progress > 0.02 && !ProgressStore.isWatched(movieProg)
    readonly property bool resume: isSeries ? contEp.resume === true : movieResume

    // ---- the same rules as TitleScreen ---------------------------------------------------------
    // The season's ticks in one call and this title's part of recent(50) (04.11.2026) — see TitleScreen.
    function mergedEpisodes() {
        var base = Catalog.episodes(tid, season)
        var st = ProgressStore.episodeStates(tid, season, Settings.profileName)
        var curN = -1, curProg = 0
        var rec = ProgressStore.recentFor(tid, 50, Settings.profileName)
        for (var r = 0; r < rec.length; r++) {
            var it = rec[r]
            if (it.s === season && !ProgressStore.isWatched(it)) { curN = it.e; curProg = it.progress; break }
        }
        var out = []
        for (var j = 0; j < base.length; j++) {
            var ep = Object.assign({}, base[j])
            if (!KidsMode.episodeAllowed(tid,season,ep.n)) continue
            var p = st[ep.n]
            ep.watched = p !== undefined && p.progress !== undefined && p.watched === true
            ep.current = ep.n === curN
            ep.progress = ep.current ? curProg : 0
            out.push(ep)
        }
        return out
    }
    function firstEpisode() {
        for (const s of Catalog.knownSeasons(tid)) {
            for (const ep of Catalog.episodes(tid,s))
                if (KidsMode.episodeAllowed(tid,s,ep.n)) return {s:s, e:ep.n, resume:false}
        }
        if (!Catalog.knownSeasons(tid).length && KidsMode.episodeAllowed(tid,1,1))
            return {s:1,e:1,resume:false}
        return {}
    }
    function continueEntry() {
        var rec = ProgressStore.recentFor(tid, 50, Settings.profileName)
        for (var i = 0; i < rec.length; i++) {
            var r = rec[i]
            if (r.s === undefined || r.progress === undefined) continue
            if (!ProgressStore.isWatched(r) && KidsMode.episodeAllowed(tid,r.s,r.e)) return { s: r.s, e: r.e, resume: true }
            var nx = (r.s > 0) ? Catalog.nextEpisode(tid, r.s, r.e) : null
            if (nx && nx.e !== undefined && nx.guessed !== true) return { s: nx.s, e: nx.e, resume: true }
            break
        }
        return firstEpisode()
    }
    function refresh() {
        _histRev = ProgressStore.revisionFor(tid, 50, Settings.profileName)
        eps = isSeries ? mergedEpisodes() : []
        contEp = continueEntry()
        movieProg = isSeries ? ({}) : ProgressStore.latestForEpisode(tid, 0, 0, Settings.profileName)
    }
    function resolveSeries() {
        if (!isSeries || (tid.indexOf("cat_id=") < 0 && tid.indexOf("imdb_") !== 0)) return
        Catalog.requestSeries(tid, season, _imdbId, t.poster !== undefined ? t.poster : "")
    }
    // Recompute first: opening a title switches the screen and then the id, and the refresh those two
    // trigger can read the PREVIOUS title's type — a series from the HDD (no listing to ask the gateway
    // for, nothing would recompute it) then showed no episodes at all.
    Timer { id: resolveDefer; interval: 250; onTriggered: if (kt.visible) { kt.refresh(); kt.resolveSeries() } }
    Connections {
        target: Catalog
        function onSeriesReady(id, s, seasons, notFound) {
            if (id !== kt.tid) return
            if (s === kt.season) {
                if (seasons > 0) kt._umSeasons = seasons
                kt.eps = notFound === true ? [] : kt.mergedEpisodes()
            }
            kt.contEp = kt.continueEntry()
        }
    }
    // Only a change this page can show (04.11.2026, as TitleScreen): this title's entries, or their place in recent(50).
    property string _histRev: ""
    Connections {
        target: ProgressStore
        function onChanged() {
            if (kt.visible && ProgressStore.revisionFor(kt.tid, 50, Settings.profileName) !== kt._histRev)
                kt.refresh()
        }
    }
    onTidChanged: { season = 1; _umSeasons = 0; eps = []; refresh(); similar = computeSimilar(); inFav = Watchlist.has(tid); dpad.set(0, 0); resolveDefer.restart() }
    onSeasonChanged: { refresh(); resolveDefer.restart() }
    onVisibleChanged: if (visible) { refresh(); similar = computeSimilar(); inFav = Watchlist.has(tid); resolveDefer.restart() }
    property bool inFav: false
    Connections { target: Watchlist; function onChanged() { kt.inFav = Watchlist.has(kt.tid) } }

    // «Похожие мультики»: the rest of the kids catalog, same kind first.
    property var similar: []
    function computeSimilar() {
        var all = Catalog.search(""), same = [], other = []
        for (var i = 0; i < all.length; i++) {
            var o = all[i]
            if (!o || o.id === undefined || o.id === tid || o.available === false) continue
            ;(o.type === t.type ? same : other).push(o)
        }
        return same.concat(other).slice(0, 12)
    }

    // ---- D-pad: 0 buttons · 1 seasons · 2 episodes · 3 similar ---------------------------------
    readonly property int favCell: resume && isSeries ? 2 : 1   // «Любимое», after «С начала» when there is one
    function rowLens() {
        return [favCell + 1,
                isSeries && seasonCount > 1 ? seasonCount : 0,
                isSeries ? eps.length : 0,
                similar.length]
    }
    function isFoc(r, c) { return dpad.r === r && dpad.c === c }
    Connections { target: KidsMode; function onRowChanged() {if (kt.visible) kt.refresh()} }
    function playMain() {
        if (!isSeries) openPlayer({ id:tid })
        else if (contEp.e) openPlayer({ id:tid, s:contEp.s, e:contEp.e })
    }
    function playFromStart() {
        const ep = isSeries ? firstEpisode() : {}
        if (!isSeries || ep.e) openPlayer(Object.assign({id:tid,fromStart:true},ep))
    }
    function activate(r, c) {
        if (r === 0) { if (c === 0) playMain(); else if (c === favCell) Watchlist.toggle(tid, Catalog.title(tid)); else playFromStart() }
        else if (r === 1) season = c + 1
        else if (r === 2) { if (eps[c]) openPlayer({ id: tid, s: season, e: eps[c].n }) }
        else if (r === 3) { if (similar[c]) openTitle(similar[c].id) }
    }
    Dpad {
        id: dpad
        rowsFn: kt.rowLens
        onActivated: (r, c) => kt.activate(r, c)
        onBack: kt.back()
    }
    Connections { target: dpad; function onRChanged() { kt.scrollTo() } }
    function scrollTo() {
        var y = dpad.r <= 1 ? 0 : dpad.r === 2 ? 300 : 620
        flick.contentY = Math.max(0, Math.min(y, flick.contentHeight - flick.height))
    }
    Keys.onPressed: (e) => { if (dpad.handle(e.key)) e.accepted = true }
    function remoteKey(dir) {
        var m = { up: Qt.Key_Up, down: Qt.Key_Down, left: Qt.Key_Left,
                  right: Qt.Key_Right, ok: Qt.Key_Return, back: Qt.Key_Escape }
        if (m[dir] !== undefined) dpad.handle(m[dir])
    }

    // ---- look ----------------------------------------------------------------------------------
    readonly property color sun: "#ffd23f"
    Rectangle { anchors.fill: parent; color: "#161a3d" }
    // The poster as a backdrop on the right, fading into the page.
    Item {
        anchors.right: parent.right; anchors.top: parent.top
        width: parent.width * 0.62; height: 760
        ArtRect {
            anchors.fill: parent
            maxDecodeWidth: 960   // a portrait poster as a backdrop: no 1786-px upscale of it (ArtRect)
            c0: kt.t.g0 !== undefined ? kt.t.g0 : "#3a4a9a"
            c1: kt.t.g1 !== undefined ? kt.t.g1 : "#7c5cff"
            angle: kt.t.ga !== undefined ? kt.t.ga : 140
            cropTop: true
            posterUrl: kt.t.poster !== undefined ? kt.t.poster : ""
        }
        Rectangle {
            anchors.fill: parent
            gradient: Gradient {
                orientation: Gradient.Horizontal
                GradientStop { position: 0.0; color: "#161a3d" }
                GradientStop { position: 0.45; color: Qt.rgba(0.086, 0.102, 0.239, 0.55) }
                GradientStop { position: 1.0; color: "transparent" }
            }
        }
        Rectangle {
            anchors.fill: parent
            gradient: Gradient {
                GradientStop { position: 0.55; color: "transparent" }
                GradientStop { position: 1.0; color: "#161a3d" }
            }
        }
    }

    Flickable {
        id: flick
        anchors.fill: parent
        contentHeight: col.height + 120
        interactive: false
        Behavior on contentY { NumberAnimation { duration: Theme.motionMs(260); easing.type: Easing.OutCubic } }

        Column {
            id: col
            x: 96; y: 48
            width: kt.width - 96
            spacing: 0

            // «‹ Назад»: Back on the remote does the same.
            Rectangle {
                height: 44; width: backRow.implicitWidth + 34; radius: 22
                color: Qt.rgba(1, 1, 1, 0.08)
                Row {
                    id: backRow
                    anchors.centerIn: parent
                    spacing: 6
                    Glyph { name: "chevronLeft"; size: 20; color: "#ffffff"; anchors.verticalCenter: parent.verticalCenter }
                    Text { text: "Назад"; color: "#ffffff"; font.family: Theme.font; font.pixelSize: 18; font.weight: 700
                           anchors.verticalCenter: parent.verticalCenter }
                }
                MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: kt.back() }
            }
            Item { width: 1; height: 40 }
            Text {
                width: 1050
                text: kt.tName
                color: "#ffffff"; font.family: Theme.font; font.pixelSize: 84; font.weight: 800
                wrapMode: Text.WordWrap; maximumLineCount: 2; elide: Text.ElideRight
                lineHeight: 0.95
            }
            Item { width: 1; height: 14 }
            Text {
                text: kt.kindLabel() + (kt.isSeries ? (kt.seasonCount > 1 ? " · " + kt.seasonCount + " " + kt.plural(kt.seasonCount, "сезон", "сезона", "сезонов") : "")
                                                    : ((kt.t.year > 0 ? " · " + kt.t.year : "") + (kt.t.runtime ? " · " + kt.t.runtime : "")))
                color: Qt.rgba(1, 1, 1, 0.8); font.family: Theme.font; font.pixelSize: 24; font.weight: 700
            }
            Item { width: 1; height: 40 }

            // row 0: the big button (+ «С начала» for a show already started)
            Row {
                spacing: 22
                Rectangle {
                    id: mainBtn
                    readonly property bool foc: kt.isFoc(0, 0)
                    height: 86; width: mainRow.implicitWidth + 80; radius: 43
                    color: kt.sun
                    scale: foc && !Settings.reduceMotion ? 1.06 : 1.0
                    Behavior on scale { NumberAnimation { duration: Theme.motionMs(160) } }
                    Row {
                        id: mainRow
                        anchors.centerIn: parent
                        spacing: 16
                        Glyph { name: "play"; size: 30; color: "#2a1d00"; anchors.verticalCenter: parent.verticalCenter }
                        Text {
                            anchors.verticalCenter: parent.verticalCenter
                            text: !kt.resume ? "Смотреть"
                                  : !kt.isSeries ? "Продолжить"
                                  : kt.seasonCount > 1 ? ("Смотреть: " + kt.contEp.s + " сезон, " + kt.contEp.e + " серия")
                                  : ("Смотреть " + kt.contEp.e + " серию")
                            color: "#2a1d00"; font.family: Theme.font; font.pixelSize: 30; font.weight: 800
                        }
                    }
                    Rectangle { anchors.fill: parent; anchors.margins: -9; radius: 52; color: "transparent"
                                border.color: "#ffffff"; border.width: 5; visible: mainBtn.foc }
                    MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: kt.playMain() }
                }
                Rectangle {
                    id: fromStart
                    visible: kt.resume && kt.isSeries
                    readonly property bool foc: kt.isFoc(0, 1)
                    height: 86; width: fsTxt.implicitWidth + 64; radius: 43
                    color: Qt.rgba(1, 1, 1, foc ? 0.18 : 0.10)
                    scale: foc && !Settings.reduceMotion ? 1.06 : 1.0
                    Behavior on scale { NumberAnimation { duration: Theme.motionMs(160) } }
                    Text { id: fsTxt; anchors.centerIn: parent; text: "С начала"; color: "#ffffff"
                           font.family: Theme.font; font.pixelSize: 26; font.weight: 800 }
                    Rectangle { anchors.fill: parent; anchors.margins: -9; radius: 52; color: "transparent"
                                border.color: "#ffffff"; border.width: 5; visible: fromStart.foc }
                    MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: kt.activate(0, 1) }
                }
                Rectangle {
                    id: favBtn
                    readonly property bool foc: kt.isFoc(0, kt.favCell)
                    height: 86; width: favRow.implicitWidth + 64; radius: 43
                    color: Qt.rgba(1, 1, 1, foc ? 0.18 : 0.10)
                    scale: foc && !Settings.reduceMotion ? 1.06 : 1.0
                    Behavior on scale { NumberAnimation { duration: Theme.motionMs(160) } }
                    Row {
                        id: favRow
                        anchors.centerIn: parent
                        spacing: 12
                        Glyph { name: kt.inFav ? "heartFill" : "heart"; size: 30; color: kt.inFav ? "#ff8a6b" : "#ffffff"
                                anchors.verticalCenter: parent.verticalCenter }
                        Text { text: "Любимое"; color: "#ffffff"; font.family: Theme.font; font.pixelSize: 26; font.weight: 800
                               anchors.verticalCenter: parent.verticalCenter }
                    }
                    Rectangle { anchors.fill: parent; anchors.margins: -9; radius: 52; color: "transparent"
                                border.color: "#ffffff"; border.width: 5; visible: favBtn.foc }
                    MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: Watchlist.toggle(kt.tid, Catalog.title(kt.tid)) }
                }
            }

            // row 1: seasons
            Item { width: 1; height: kt.isSeries && kt.seasonCount > 1 ? 44 : 0 }
            Row {
                visible: kt.isSeries && kt.seasonCount > 1
                spacing: 14
                Repeater {
                    model: kt.isSeries && kt.seasonCount > 1 ? kt.seasonCount : 0
                    delegate: Rectangle {
                        id: chip
                        required property int index
                        readonly property bool on: kt.season === index + 1
                        readonly property bool foc: kt.isFoc(1, index)
                        height: 54; width: chipTxt.implicitWidth + 44; radius: 27
                        color: on ? "#ffffff" : Qt.rgba(1, 1, 1, foc ? 0.18 : 0.08)
                        border.color: foc ? kt.sun : "transparent"; border.width: 3
                        Text { id: chipTxt; anchors.centerIn: parent; text: (chip.index + 1) + " сезон"
                               color: chip.on ? "#161a3d" : "#ffffff"; font.family: Theme.font; font.pixelSize: 21; font.weight: 800 }
                        MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: kt.season = chip.index + 1 }
                    }
                }
            }

            // row 2: the episodes, as pictures
            Item { width: 1; height: kt.isSeries ? 36 : 0 }
            ListView {
                id: epList
                visible: kt.isSeries
                width: col.width; height: kt.isSeries ? 300 : 0
                orientation: ListView.Horizontal
                spacing: 26
                interactive: false
                topMargin: 12
                highlightRangeMode: ListView.ApplyRange
                preferredHighlightBegin: 0
                preferredHighlightEnd: width - 420
                highlightMoveDuration: 240
                model: kt.eps
                Connections {
                    target: dpad
                    function onCChanged() { if (dpad.r === 2) epList.currentIndex = dpad.c }
                }
                delegate: Item {
                    id: ep
                    required property int index
                    required property var modelData
                    readonly property bool foc: kt.isFoc(2, index)
                    width: 368; height: 270
                    scale: foc && !Settings.reduceMotion ? 1.05 : 1.0
                    z: foc ? 2 : 0
                    Behavior on scale { NumberAnimation { duration: Theme.motionMs(200) } }
                    Rectangle {
                        id: frame
                        width: 368; height: 207; radius: 22
                        clip: true
                        color: "#262c63"
                        border.color: ep.modelData.current === true ? kt.sun : "transparent"; border.width: 4
                        ArtRect {
                            anchors.fill: parent; anchors.margins: frame.border.width
                            c0: kt.t.g0 !== undefined ? kt.t.g0 : "#3a4a9a"
                            c1: kt.t.g1 !== undefined ? kt.t.g1 : "#7c5cff"
                            angle: 120 + ep.index * 17
                            cropTop: true
                            posterUrl: ep.modelData.still !== undefined && ep.modelData.still !== "" ? ep.modelData.still
                                       : (kt.t.poster !== undefined ? kt.t.poster : "")
                        }
                        Rectangle {   // the episode's number, big enough to read before letters
                            x: 14; y: 14; width: 50; height: 50; radius: 25
                            color: Qt.rgba(0.055, 0.063, 0.15, 0.85)
                            Text { anchors.centerIn: parent; text: ep.modelData.n; color: "#ffffff"
                                   font.family: Theme.font; font.pixelSize: 22; font.weight: 800 }
                        }
                        Rectangle {   // watched: a green tick
                            visible: ep.modelData.watched === true
                            anchors.right: parent.right; anchors.top: parent.top; anchors.margins: 14
                            width: 50; height: 50; radius: 25; color: "#5ee0b5"
                            Glyph { name: "check"; size: 26; stroke: 3.2; color: "#0d3a2c"; anchors.centerIn: parent }
                        }
                        Rectangle {
                            visible: ep.modelData.current === true && (ep.modelData.progress || 0) > 0
                            anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
                            anchors.margins: 14
                            height: 8; radius: 4; color: Qt.rgba(1, 1, 1, 0.3)
                            Rectangle { width: parent.width * Math.min(1, ep.modelData.progress || 0); height: parent.height; radius: 4; color: kt.sun }
                        }
                    }
                    Rectangle { x: -9; y: -9; width: frame.width + 18; height: frame.height + 18; radius: 31
                                color: "transparent"; border.color: "#ffffff"; border.width: 5; visible: ep.foc }
                    Text {
                        y: frame.height + 14
                        width: frame.width
                        text: "Серия " + ep.modelData.n + (ep.modelData.current === true ? " · смотрим" : "")
                        color: "#ffffff"; font.family: Theme.font; font.pixelSize: 21; font.weight: 800
                        elide: Text.ElideRight
                    }
                    MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: kt.activate(2, ep.index) }
                }
            }

            // row 3: more from the kids catalog
            Item { width: 1; height: 40 }
            Text {
                visible: kt.similar.length > 0
                text: kt.isSeries ? "Ещё мультики" : "Похожие мультики"
                color: "#ffffff"; font.family: Theme.font; font.pixelSize: 30; font.weight: 800
            }
            Item { width: 1; height: 18 }
            ListView {
                id: simList
                width: col.width; height: 380
                orientation: ListView.Horizontal
                spacing: 26
                interactive: false
                topMargin: 12
                highlightRangeMode: ListView.ApplyRange
                preferredHighlightBegin: 0
                preferredHighlightEnd: width - 400
                highlightMoveDuration: 240
                model: kt.similar
                Connections {
                    target: dpad
                    function onCChanged() { if (dpad.r === 3) simList.currentIndex = dpad.c }
                }
                delegate: Item {
                    id: sim
                    required property int index
                    required property var modelData
                    readonly property bool foc: kt.isFoc(3, index)
                    width: 226; height: 339
                    scale: foc && !Settings.reduceMotion ? 1.05 : 1.0
                    z: foc ? 2 : 0
                    Behavior on scale { NumberAnimation { duration: Theme.motionMs(200) } }
                    Rectangle {
                        anchors.fill: parent; radius: 22; clip: true; color: "#262c63"
                        ArtRect {
                            anchors.fill: parent
                            c0: sim.modelData.g0 !== undefined ? sim.modelData.g0 : "#3a4a9a"
                            c1: sim.modelData.g1 !== undefined ? sim.modelData.g1 : "#7c5cff"
                            angle: sim.modelData.ga !== undefined ? sim.modelData.ga : 140
                            posterUrl: sim.modelData.poster !== undefined ? sim.modelData.poster : ""
                        }
                        Rectangle {
                            anchors.fill: parent
                            gradient: Gradient {
                                GradientStop { position: 0.5; color: "transparent" }
                                GradientStop { position: 1.0; color: Qt.rgba(0.04, 0.04, 0.12, 0.82) }
                            }
                        }
                        Text {
                            anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
                            anchors.margins: 16
                            text: sim.modelData.title !== undefined ? sim.modelData.title : ""
                            color: "#ffffff"; font.family: Theme.font; font.pixelSize: 20; font.weight: 800
                            wrapMode: Text.WordWrap; maximumLineCount: 2; elide: Text.ElideRight
                        }
                    }
                    Rectangle { anchors.fill: parent; anchors.margins: -9; radius: 31; color: "transparent"
                                border.color: "#ffffff"; border.width: 5; visible: sim.foc }
                    MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: kt.activate(3, sim.index) }
                }
            }
        }
    }

    // «Мультсериал», «Фильм о природе»… — what the thing IS, in place of the grown-ups' genre list.
    function kindLabel() {
        var g = (t.genres || []).map(function (x) { return String(x).toLowerCase() })
        if (g.indexOf("documentary") >= 0 || g.indexOf("документальный") >= 0) return isSeries ? "Сериал о природе" : "Фильм о природе"
        if (g.indexOf("animation") >= 0 || g.indexOf("мультфильм") >= 0) return isSeries ? "Мультсериал" : "Мультфильм"
        return isSeries ? "Сериал" : "Фильм"
    }
    function plural(n, one, few, many) {
        var m10 = n % 10, m100 = n % 100
        if (m10 === 1 && m100 !== 11) return one
        if (m10 >= 2 && m10 <= 4 && (m100 < 12 || m100 > 14)) return few
        return many
    }
}
