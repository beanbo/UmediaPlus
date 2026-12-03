import QtQuick
import QtQuick.Shapes
import App
import "MusicMeta.js" as MM

// -------------------------------------------------------------------------------------------------
// The page of a music collection — an album, a playlist, a podcast, an audiobook — shown instead of
// the film/series page (TitleScreen), whose «Смотреть», season tabs and «Серия N» made choosing a
// song feel like choosing an episode. Laid out after Metrolist's album and playlist screens
// (AlbumScreen.kt, OnlinePlaylistScreen.kt, SongListItem in Items.kt), turned sideways for the TV:
//   * left: the big shadowed cover, the title, who made it, «Альбом · 13 треков · 1 ч 14 мин» and the
//     round buttons — ♥ (into «Моё»), a large ▶, shuffle;
//   * right: the track list, a row per song — its number (an album) or its own cover (a playlist), the
//     title, «artist • 3:52» — and the track playing now (or played last) marked with sound bars.
// The rows are season 1 of the catalogue's "series" (Catalog.episodes). A collection the catalogue has
// no list for (a voice-search hit, a «Продолжить» card the daily shelf refresh dropped), or whose rows
// predate the per-track artist and length, is asked for at the gateway (/api/umedia/series).
// Main.qml shows this page for every audio title (win.audioTitle) and the player stays the music one.
// -------------------------------------------------------------------------------------------------
Item {
    id: page
    focus: true
    clip: true      // the blurred cover is drawn larger than the stage: not past it on a wider window

    signal back()
    signal openPlayer(var entry)

    property string tid: ""
    // The music player playing THIS collection right now (the desktop mini-player): which track and
    // whether it sounds. Bound by Main.qml; 0 = it is not playing this collection.
    property int playingE: 0
    property bool playingNow: false

    function str(v) { return MM.str(v) }
    readonly property var t: (Catalog.revision >= 0 && tid !== "") ? Catalog.title(tid) : ({})   // see TitleScreen.t
    readonly property string source: {
        var s = str(t.source).toLowerCase()
        return s !== "" ? s : MM.sourceFromId(tid)
    }
    readonly property bool spoken: MM.isSpoken(source)
    readonly property var about: MM.about(tid, str(t.desc), str(t.title), str(t.type), source)
    // A lone song is a "movie" in the catalogue: its page lists just itself.
    readonly property bool single: str(t.type) === "movie" || about.kind === "song"
    readonly property string cover: str(t.poster)
    // Shown at 420 px on a stage the TV scales up: ask YouTube Music's CDN for more than the 544 px it
    // hands out (the "=w544-h544" part, percent-encoded inside /api/img?u=), as the player does.
    property bool coverHiFailed: false
    readonly property string coverHi: {
        if (page.coverHiFailed || page.cover.indexOf("googleusercontent") < 0) return page.cover
        return page.cover.replace(/(%3D|=)w\d{2,4}-h\d{2,4}/, "$1w900-h900")
    }
    onCoverChanged: coverHiFailed = false
    readonly property color g0: (t.g0 !== undefined) ? t.g0 : "#2a2340"
    readonly property color g1: (t.g1 !== undefined) ? t.g1 : "#0f0d18"

    // ---- the track list --------------------------------------------------------------------------
    property var tracks: []
    property string _sig: ""
    // The rows say who sings and how long (durSec): a YouTube Music list without it predates that and
    // is asked for again; other sources have what they have.
    property bool tracksFresh: false
    property string listState: "ready"           // "ready" | "loading" | "failed" | "none"
    property string _asked: ""
    readonly property bool askable: tid.indexOf("ytm_album_") === 0 || tid.indexOf("ytm_pl_") === 0
    function readTracks() {
        var out = [], fresh = false, i
        if (page.single) {
            out = [{ n: 1, title: page.about.title, artist: page.about.artist, durSec: -1, dur: "", still: "" }]
            fresh = true
        } else {
            var eps = Catalog.episodes(page.tid, 1), invented = eps.length > 0
            for (i = 0; i < eps.length; i++) {
                var ep = eps[i], nm = page.str(ep.title)
                // For an id it has never heard of, Catalog.episodes() makes up eight «Серия N» rows —
                // that is "no track list", not an eight-track album.
                if (!/^Серия \d+$/.test(nm)) invented = false
                if (ep.durSec !== undefined) fresh = true
                out.push({ n: ep.n, title: nm, artist: page.str(ep.artist),
                           durSec: ep.durSec !== undefined ? Number(ep.durSec) : -1,
                           dur: page.str(ep.dur), still: page.str(ep.still) })
            }
            if (invented) out = []
        }
        page.tracksFresh = fresh || page.tid.indexOf("ytm_") !== 0
        // Reassigning the model rebuilds every row and drops the scroll: only for a real change (a
        // catalogue bump for a poster elsewhere must not throw the list back to the top).
        var sig = page.tid + "#" + out.length
        for (i = 0; i < out.length; i++)
            sig += "|" + out[i].n + ":" + out[i].title + ":" + out[i].artist + ":" + out[i].durSec + ":" + out[i].still
        if (sig !== page._sig) {
            page._sig = sig
            page.tracks = out
            if (page.listIdx >= out.length) page.listIdx = Math.max(0, out.length - 1)
            if (out.length === 0 && page.zone === "list") page.zone = "buttons"
            Qt.callLater(page.keepInView)
        }
        if (out.length > 0) page.listState = "ready"
        else if (!page.askable) page.listState = "none"
    }
    function askTracks() {
        if (page.single || page.tid === "" || !page.askable) return
        if ((page.tracks.length > 0 && page.tracksFresh) || page._asked === page.tid) return
        page._asked = page.tid
        if (page.tracks.length === 0) page.listState = "loading"
        DebugRelay.mark("album page: asking for the track list of " + page.tid)
        Catalog.requestSeries(page.tid, 1)
    }
    // A playlist's rows carry their own covers; an album's are all its cover, so they show the number.
    readonly property bool thumbs: {
        for (var i = 0; i < page.tracks.length; i++) if (page.tracks[i].still !== "") return true
        return false
    }
    readonly property int totalSec: {
        var s = 0
        for (var i = 0; i < page.tracks.length; i++) {
            if (!(page.tracks[i].durSec > 0)) return 0   // a partial sum would be a wrong one
            s += page.tracks[i].durSec
        }
        return s
    }
    function countWord(n) {
        if (page.about.kind === "podcast") return MM.episodesWord(n)
        if (page.about.kind === "audiobook") return MM.plural(n, "часть", "части", "частей")
        return MM.tracksWord(n)
    }
    // Who made it: the card says (YouTube Music's "Album • Daft Punk"); a collection known only from the
    // history or a voice search does not — then the artist most of its tracks name first, if one does.
    readonly property string tracksArtist: {
        var count = {}, best = "", bestN = 0
        for (var i = 0; i < page.tracks.length; i++) {
            var a = page.tracks[i].artist.split(/ & |, /)[0]
            if (a === "") continue
            count[a] = (count[a] || 0) + 1
            if (count[a] > bestN) { best = a; bestN = count[a] }
        }
        return (page.tracks.length > 0 && bestN * 10 >= page.tracks.length * 6) ? best : ""
    }
    readonly property string artistLine: page.about.kind === "playlist" ? page.about.featured
                                        : (page.about.artist !== "" ? page.about.artist
                                           : (page.spoken ? "" : page.tracksArtist))
    readonly property string metaLine: {
        var parts = [MM.kindLabel(page.about.kind)]
        if (page.t.year !== undefined && page.t.year > 0) parts.push(String(page.t.year))
        if (!page.single && page.tracks.length > 0) parts.push(page.tracks.length + " " + page.countWord(page.tracks.length))
        var tot = MM.totalLabel(page.totalSec)
        if (tot !== "") parts.push(tot)
        return parts.join(" · ")
    }
    // "Artist • 3:52", Metrolist's subtitle; a podcast episode's length comes as "45 мин".
    function subOf(tr) {
        var parts = []
        if (tr.artist !== "") parts.push(tr.artist)
        var d = tr.durSec > 0 ? MM.clock(tr.durSec) : tr.dur
        if (d !== "") parts.push(d)
        return parts.join(" • ")
    }

    // ---- what was heard here ---------------------------------------------------------------------
    property int lastE: 0                        // the newest track of this collection in the history
    // recentFor = this collection's part of recent(200) (04.11.2026): it runs at every track change, even with the
    // page hidden under the player, and used to ship 200 history maps into JS to keep one.
    function refreshLast() {
        var rec = ProgressStore.recentFor(page.tid, 200, Settings.profileName)
        page.lastE = rec.length > 0 ? (rec[0].e || 0) : 0
    }
    // The row Metrolist calls active: the one playing now, else the one heard last.
    readonly property int activeE: page.playingE > 0 ? page.playingE : page.lastE
    property bool inList: false                  // ♥ = in the «Моё» watchlist

    // A collection the catalogue does not hold (a «Продолжить» tile of the TV launcher, Home Assistant's
    // resume): the history keeps its name and cover — teach the catalogue, as TitleScreen does. No source
    // stamp: the id's prefix names it.
    function adoptFromHistory() {
        if (page.tid === "" || page.t.title !== undefined) return
        var rec = ProgressStore.recentFor(page.tid, 1000, Settings.profileName)
        for (var i = 0; i < rec.length; i++) {
            var r = rec[i]
            if (r.title === undefined || r.title === "") continue
            Catalog.rememberTitle({ "id": page.tid, "title": r.title,
                                    "poster": r.poster !== undefined ? r.poster : "",
                                    "year": r.year !== undefined ? r.year : 0,
                                    "type": r.type !== undefined && r.type !== "" ? r.type : "series" })
            return
        }
    }

    function reset() {
        page.zone = "buttons"; page.btnKey = "play"; page.listIdx = 0
        page._sig = ""; page.tracks = []; page.tracksFresh = false
        page.listState = "ready"; page._asked = ""
        page.inList = Watchlist.has(page.tid)
        if (page.tid === "") return
        page.adoptFromHistory()
        page.refreshLast()
        page.readTracks()
        if (page.visible) page.askTracks()
        list.positionViewAtBeginning()
    }
    onTidChanged: page.reset()
    onVisibleChanged: {
        if (!visible || tid === "") return
        page.readTracks(); page.refreshLast(); page.askTracks()
        Qt.callLater(page.startScript)
    }
    Connections {
        target: Catalog
        function onRevisionChanged() { if (page.visible && page.tid !== "") Qt.callLater(page.readTracks) }
        function onSeriesReady(id, season, seasons, notFound) {
            if (id !== page.tid || season !== 1) return
            page.readTracks()
            if (page.tracks.length === 0) page.listState = notFound ? "none" : "failed"
            DebugRelay.mark("album page " + id + ": " + (page.tracks.length > 0 ? page.tracks.length + " tracks"
                            : (notFound ? "no tracks (404)" : "no answer")))
        }
    }
    Connections { target: ProgressStore; function onChanged() { if (page.tid !== "") page.refreshLast() } }
    Connections { target: Watchlist; function onChanged() { page.inList = Watchlist.has(page.tid) } }

    // ---- playing -----------------------------------------------------------------------------------
    function playTrack(n) {
        // A lone song too is track 1 of season 1: the gateway resolves a ytm_song_ at s=1&e=1 (as the voice
        // path opens it) and answers 404 for the film-shaped s=0&e=0.
        page.openPlayer({ id: page.tid, s: 1, e: page.single ? 1 : n })
    }
    property string queueNote: ""
    Timer { id: queueNoteTimer; interval: 2500; onTriggered: page.queueNote = "" }
    function queueTrack(n) {
        if (KidsMode.active) return
        var item = page.tracks.find(function(t) { return t.n === n })
        if (!item) return
        MusicQueue.enqueue({id:page.tid,s:1,e:n,title:page.about.title,track:item.title,poster:page.cover})
        page.queueNote = "Следующим · " + item.title; queueNoteTimer.restart()
    }
    function playAll() {
        const saved = MusicQueue.saved(page.tid)
        if (saved.shuffle && page.tracks.some(function(t) { return t.n === saved.e })) {
            page.openPlayer({id:page.tid,s:saved.s || 1,e:saved.e,restoreQueue:true}); return
        }
        if (page.single || page.tracks.length === 0) { page.playTrack(1); return }
        page.playTrack(page.spoken ? page.resumeE() : page.tracks[0].n)
    }
    // Shuffle: a random first track, and the player shuffles from there (entry.shuffle).
    function playShuffled() {
        if (page.tracks.length === 0) { page.playAll(); return }
        var n = page.tracks[Math.floor(Math.random() * page.tracks.length)].n
        page.openPlayer({ id: page.tid, s: 1, e: n, shuffle: true })
    }
    // A podcast or an audiobook goes on where it was left: the newest unfinished episode, or the one
    // after the newest finished one.
    function resumeE() {
        var rec = ProgressStore.recentFor(page.tid, 200, Settings.profileName)
        for (var i = 0; i < rec.length; i++) {
            var r = rec[i]
            if (!ProgressStore.isWatched(r)) return r.e || page.tracks[0].n
            for (var j = 0; j + 1 < page.tracks.length; j++) if (page.tracks[j].n === r.e) return page.tracks[j + 1].n
            break
        }
        return page.tracks[0].n
    }
    // «Детям» (kids mode, stage 6 — docs/27-kids-mode.md): with the kids PIN, a YouTube Music playlist or album
    // goes into the kids' «Песенки», or comes out. Never a radio or a mix (RD…): YouTube fills those itself.
    readonly property bool kidsBtn: KidsMode.configured && !KidsMode.active
                                    && /^ytm_(pl_(?!RD)|album_)[A-Za-z0-9_-]{2,80}$/.test(page.tid)
    readonly property bool kidsAllowed: KidsMode.songs.length >= 0 && KidsMode.songAllowed(page.tid)   // re-read on mediaChanged
    onKidsBtnChanged: if (kidsBtn) KidsMode.loadMedia(false)
    function press(k) {
        if (k === "kids") pinPad.open("media", { kind: "song", on: !page.kidsAllowed, name: page.about.title,
                                                 item: { ref: page.tid, title: page.about.title, poster: page.cover } })
        else if (k === "like") Watchlist.toggle(page.tid, Catalog.title(page.tid))
        else if (k === "play") page.playAll()
        else if (k === "shuffle") page.playShuffled()
    }

    // ---- focus: the back button, the round buttons, the list (white ring = focus, accent = state) ----
    property string zone: "buttons"              // "top" | "buttons" | "list"
    property string btnKey: "play"               // kept by name: «Перемешать» comes with the list
    property int listIdx: 0
    readonly property var buttons: {
        var b = ["like", "play"]
        if (!page.single && !page.spoken && page.tracks.length > 2) b.push("shuffle")
        if (page.kidsBtn) b.push("kids")
        return b
    }
    onButtonsChanged: if (page.buttons.indexOf(page.btnKey) < 0) page.btnKey = "play"
    function btnFoc(k) { return page.zone === "buttons" && page.btnKey === k }
    readonly property string btnHint: {
        if (page.zone !== "buttons") return ""
        if (page.btnKey === "like") return page.inList ? "Убрать из «Моё»" : "Добавить в «Моё»"
        if (page.btnKey === "shuffle") return "Перемешать"
        if (page.btnKey === "kids") return page.kidsAllowed ? "Есть в детских «Песенках» · убрать" : "В детские «Песенки»"
        if (!KidsMode.active && MusicQueue.saved(page.tid).shuffle) return "Продолжить очередь"
        if (page.spoken && page.lastE > 0) return "Продолжить"
        return (page.single || page.tracks.length === 0) ? "Слушать" : "Слушать с начала"
    }
    // Back from the player: the ring on the track that was playing, the list scrolled to it.
    function landOn(e) {
        for (var i = 0; i < page.tracks.length; i++)
            if (page.tracks[i].n === e) { page.zone = "list"; page.listIdx = i; Qt.callLater(page.centerOnFocus); return }
    }
    function toList() {
        if (page.tracks.length === 0) return
        if (page.zone !== "list") {
            // Into the list on the track heard last, if there is one in view of it.
            var at = -1
            for (var i = 0; i < page.tracks.length && at < 0; i++) if (page.tracks[i].n === page.activeE) at = i
            if (at >= 0 && page.listIdx === 0) page.listIdx = at
        }
        page.zone = "list"
        Qt.callLater(page.keepInView)
    }
    function keepInView() { if (page.zone === "list" && page.tracks.length > 0) list.positionViewAtIndex(page.listIdx, ListView.Contain) }
    function centerOnFocus() { if (page.tracks.length > 0) list.positionViewAtIndex(page.listIdx, ListView.Center) }
    onListIdxChanged: page.keepInView()

    // Where the mouse last was, on this page: a row takes the ring only when the mouse really moves over
    // it — rows scrolling under a resting cursor (the list loading, the D-pad walking it) must not.
    property real mx: -1
    property real my: -1
    function pointerMoved(p) {   // p: the cursor in window coordinates
        var first = page.mx < 0   // the first report is where the cursor rests, not a move (rows appear under it)
        if (!first && Math.abs(p.x - page.mx) < 1 && Math.abs(p.y - page.my) < 1) return false
        page.mx = p.x; page.my = p.y
        return !first
    }
    Keys.onPressed: (e) => { if (page.handleKey(e.key)) e.accepted = true }
    function handleKey(k) {
        if (pinPad.handleKey({ key: k, isAutoRepeat: false })) return true
        if (k === Qt.Key_Escape || k === Qt.Key_Back || k === Qt.Key_Backspace) { page.back(); return true }
        if (k === Qt.Key_MediaPlay || k === Qt.Key_Play || k === Qt.Key_MediaTogglePlayPause) { page.playAll(); return true }
        // Key_Select = Android DPAD_CENTER (the TV remote's OK button) — Qt maps it to Select, not Return.
        var ok = k === Qt.Key_Return || k === Qt.Key_Enter || k === Qt.Key_Select
        var n = page.tracks.length
        if (page.zone === "list") {
            if (k === Qt.Key_Up)       { if (page.listIdx > 0) page.listIdx--; return true }
            if (k === Qt.Key_Down)     { if (page.listIdx < n - 1) page.listIdx++; return true }
            if (k === Qt.Key_PageUp)   { page.listIdx = Math.max(0, page.listIdx - 8); return true }
            if (k === Qt.Key_PageDown) { page.listIdx = Math.max(0, Math.min(n - 1, page.listIdx + 8)); return true }
            if (k === Qt.Key_Home)     { page.listIdx = 0; return true }
            if (k === Qt.Key_End)      { page.listIdx = Math.max(0, n - 1); return true }
            if (k === Qt.Key_Left)     { page.zone = "buttons"; page.btnKey = "play"; return true }
            if (k === Qt.Key_Right) { if (page.tracks[page.listIdx]) page.queueTrack(page.tracks[page.listIdx].n); return true }
            if (ok) { if (page.tracks[page.listIdx]) page.playTrack(page.tracks[page.listIdx].n); return true }
            return false
        }
        if (page.zone === "top") {
            if (k === Qt.Key_Down)  { page.zone = "buttons"; return true }
            if (k === Qt.Key_Right) { page.toList(); return true }
            if (ok) { page.back(); return true }
            return k === Qt.Key_Up || k === Qt.Key_Left
        }
        var b = page.buttons, i = Math.max(0, b.indexOf(page.btnKey))
        if (k === Qt.Key_Left)  { if (i > 0) page.btnKey = b[i - 1]; return true }
        if (k === Qt.Key_Right) { if (i < b.length - 1) page.btnKey = b[i + 1]; else page.toList(); return true }
        if (k === Qt.Key_Up)    { page.zone = "top"; return true }
        if (k === Qt.Key_Down)  { page.toList(); return true }
        if (ok) { page.press(b[i]); return true }
        return false
    }
    // The phone remote's D-pad (RemoteRelay "key").
    function remoteKey(dir) {
        var m = { up: Qt.Key_Up, down: Qt.Key_Down, left: Qt.Key_Left, right: Qt.Key_Right,
                  ok: Qt.Key_Return, back: Qt.Key_Escape }
        if (m[dir] !== undefined) page.handleKey(m[dir])
    }

    // ---- verification hook: UMP_SCREEN=title UMP_TITLE=<id> UMP_PLAY_SCRIPT="T:action;…" (T in ms after
    // the page first shows): key=up|down|left|right|ok|back|pgdn, landon=<n> (back from the player on
    // track n), grab=<png> (the whole window — the player too, once it is up), log, quit. ----------------
    readonly property string _scriptSrc: (typeof initPlayScript !== "undefined" && typeof initScreen !== "undefined"
                                          && initScreen === "title") ? String(initPlayScript) : ""
    property var _script: []
    property double _scriptT0: 0
    function scriptLog(s) {
        var m = "ASCRIPT " + s + " | zone=" + page.zone + (page.zone === "buttons" ? ":" + page.btnKey : page.zone === "list" ? "@" + page.listIdx : "")
                + " tracks=" + page.tracks.length + " list=" + page.listState + " fresh=" + page.tracksFresh
                + " last=" + page.lastE + " thumbs=" + page.thumbs + " meta «" + page.metaLine + "»"
        DebugRelay.mark(m)
        console.log(m)
    }
    function startScript() {
        if (page._scriptT0 > 0 || page._scriptSrc === "" || page.tid === "") return
        var steps = [], parts = page._scriptSrc.split(";")
        for (var i = 0; i < parts.length; i++) {
            var c = parts[i].indexOf(":")
            if (c <= 0) continue
            var tm = parseInt(parts[i].substring(0, c))
            if (!isNaN(tm)) steps.push({ t: tm, a: parts[i].substring(c + 1).trim() })
        }
        steps.sort(function (x, y) { return x.t - y.t })
        page._script = steps
        page._scriptT0 = Date.now()
        page.scriptLog("start, " + steps.length + " steps")
    }
    Component.onCompleted: if (visible) Qt.callLater(page.startScript)
    function runScriptAction(a) {
        var eq = a.indexOf("="), name = eq > 0 ? a.substring(0, eq) : a, arg = eq > 0 ? a.substring(eq + 1) : ""
        var keys = { up: Qt.Key_Up, down: Qt.Key_Down, left: Qt.Key_Left, right: Qt.Key_Right, ok: Qt.Key_Select,
                     back: Qt.Key_Back, pgdn: Qt.Key_PageDown, pgup: Qt.Key_PageUp }
        // The music player opened from here, found in the window: pkey=back walks the way back to this page.
        var findPlayer = function (it) {
            if (!it) return null
            if (it.isMusicPlayer === true) return it
            for (var i = 0; i < it.children.length; i++) { var r = findPlayer(it.children[i]); if (r) return r }
            return null
        }
        var pl = (name === "pkey" || name === "pstate") ? findPlayer(page.Window.window ? page.Window.window.contentItem : null) : null
        if (name === "key") { if (keys[arg] !== undefined) page.handleKey(keys[arg]) }
        else if (name === "pkey") { if (pl && keys[arg] !== undefined) pl.handleKey(keys[arg]); else page.scriptLog("no player") }
        else if (name === "pstate") page.scriptLog("player: " + (pl ? pl.scriptState() + " shuffle=" + pl.shuffle : "none"))
        else if (name === "landon") page.landOn(parseInt(arg))
        else if (name === "grab") {
            var root = page.Window.window ? page.Window.window.contentItem : page
            root.grabToImage(function (r) { r.saveToFile(arg); page.scriptLog("grabbed " + arg) })
        }
        else if (name === "quit") Qt.quit()
        page.scriptLog(a)
    }
    Timer {
        interval: 100; repeat: true
        running: page._scriptT0 > 0 && page._script.length > 0
        onTriggered: {
            var el = Date.now() - page._scriptT0, rest = page._script
            while (rest.length > 0 && rest[0].t <= el) page.runScriptAction(rest.shift().a)
            page._script = rest   // reassigned: an in-place shift() does not notify `running`
        }
    }

    // =================================================================================================
    // ---- the backdrop: the cover's own colours, as on the player ----
    // Flattened into one small cached texture, like the player's (MusicPlayerScreen `backdrop`; perf-audit-
    // 2026-11-03 P10): drawn as five full-screen layers — the gradient, the 2.5k-px blurred cover, two
    // darkening gradients and the grain — it was blended five times over on every frame the page redraws
    // (each move of the D-pad ring down the track list). Now it is one textured quad, and the layer is
    // re-rendered only when the cover changes. Everything in it is a soft blur, so 640×360 loses nothing.
    Item {
        id: backdrop
        anchors.fill: parent
        layer.enabled: true
        layer.textureSize: Qt.size(640, 360)
        layer.smooth: true
        Rectangle {
            anchors.fill: parent
            gradient: Gradient {
                GradientStop { position: 0.0; color: page.g0 }
                GradientStop { position: 1.0; color: page.g1 }
            }
        }
        // Decoded at 28×28 on purpose: stretched over the screen, the GPU's bilinear filter turns it into a
        // soft blur of the artwork's colours — no shader, one textured quad (MusicPlayerScreen's trick).
        Image {
            anchors.centerIn: parent
            width: Math.max(parent.width, parent.height) * 1.3
            height: width
            source: page.cover
            sourceSize: Qt.size(28, 28)
            fillMode: Image.PreserveAspectCrop
            smooth: true
            asynchronous: true
            opacity: status === Image.Ready ? 0.9 : 0
            Behavior on opacity { NumberAnimation { duration: Theme.motionMs(500) } }
        }
        Rectangle {   // darker towards the list, so its rows read on any cover
            anchors.fill: parent
            gradient: Gradient {
                orientation: Gradient.Horizontal
                GradientStop { position: 0.0;  color: Qt.rgba(0.031, 0.035, 0.055, 0.48) }
                GradientStop { position: 0.38; color: Qt.rgba(0.031, 0.035, 0.055, 0.62) }
                GradientStop { position: 1.0;  color: Qt.rgba(0.031, 0.035, 0.055, 0.86) }
            }
        }
        Rectangle {
            anchors.fill: parent
            gradient: Gradient {
                GradientStop { position: 0.0;  color: Qt.rgba(0.031, 0.035, 0.055, 0.45) }
                GradientStop { position: 0.22; color: Qt.rgba(0.031, 0.035, 0.055, 0.0) }
                GradientStop { position: 0.8;  color: Qt.rgba(0.031, 0.035, 0.055, 0.0) }
                GradientStop { position: 1.0;  color: Qt.rgba(0.031, 0.035, 0.055, 0.55) }
            }
        }
        // The grain, laid out at the layer's own 640×360 and scaled up over it: one grain pixel per texel
        // (at 1920×1080 each texel would average 3×3 of them away), as on the player.
        Image {
            readonly property real k: backdrop.width > 0 ? backdrop.width / backdrop.layer.textureSize.width : 1
            width: backdrop.width / k; height: backdrop.height / k
            scale: k; transformOrigin: Item.TopLeft
            source: "qrc:/assets/noise.png"; fillMode: Image.Tile; opacity: 0.05
        }
    }

    // ---- top bar: back, and where the music comes from ----
    RoundBtn {
        x: 56; y: 40
        icon: "arrowLeft"; size: 56; iconScale: 0.43
        focused: page.zone === "top"
        onHovered: (at) => { if (page.pointerMoved(at)) page.zone = "top" }
        onClicked: page.back()
    }
    Rectangle {
        anchors.right: parent.right; anchors.rightMargin: 90
        y: 45
        height: 46; width: srcRow.implicitWidth + 32; radius: 23
        color: Qt.rgba(0.03, 0.035, 0.055, 0.45)
        border.color: Qt.rgba(1, 1, 1, 0.12)
        Row {
            id: srcRow
            anchors.centerIn: parent
            spacing: 9
            Glyph { name: "music"; size: 18; color: Theme.accent; anchors.verticalCenter: parent.verticalCenter }
            Text {
                anchors.verticalCenter: parent.verticalCenter
                text: MM.sourceName(page.source)
                color: Theme.text1; font.family: Theme.font; font.weight: 700; font.pixelSize: 15
            }
        }
    }

    // ---- the header: cover, title, who, numbers, buttons (Metrolist's album header) ----
    Item {
        id: head
        x: 110
        width: 620
        height: parent.height

        Item {
            id: coverBox
            readonly property int r: 16
            width: 420; height: 420
            anchors.horizontalCenter: parent.horizontalCenter
            y: 124
            // Soft shadow from stacked translucent rounded rects (no blur effect in the build).
            Repeater {
                model: 8
                delegate: Rectangle {
                    required property int index
                    anchors.centerIn: parent
                    anchors.verticalCenterOffset: 18
                    width: coverBox.width + (index + 1) * 10
                    height: width
                    radius: coverBox.r + (index + 1) * 5
                    color: Qt.rgba(0, 0, 0, 0.07)
                }
            }
            Rectangle {   // while the artwork loads, or when the collection has none
                anchors.fill: parent
                radius: coverBox.r
                visible: coverImg.status !== Image.Ready
                gradient: Gradient {
                    GradientStop { position: 0.0; color: Qt.lighter(page.g0, 1.25) }
                    GradientStop { position: 1.0; color: page.g1 }
                }
                Glyph { anchors.centerIn: parent; name: "music"; size: 120; stroke: 1.4; color: Qt.rgba(1, 1, 1, 0.42) }
            }
            // The artwork, twice (see MusicPlayerScreen): the rounded copy is a Shape filled with the
            // picture; the plain one underneath, inset by a third of the radius, hides behind the rounded
            // corners — and is the square fallback where a GPU path cannot texture-fill a Shape.
            Image {
                id: coverImg
                anchors.fill: parent
                anchors.margins: Math.ceil(coverBox.r * 0.31)
                source: page.coverHi
                sourceSize: Qt.size(560, 560)
                fillMode: Image.PreserveAspectCrop
                asynchronous: true
                smooth: true
                mipmap: true
                onStatusChanged: if (status === Image.Error && page.coverHi !== page.cover) page.coverHiFailed = true
            }
            Image {
                id: coverTex
                visible: false
                width: coverBox.width; height: coverBox.height
                source: coverImg.source
                sourceSize: coverImg.sourceSize
                fillMode: Image.Stretch
                asynchronous: true
                smooth: true
                mipmap: true
            }
            Shape {
                anchors.fill: parent
                visible: coverTex.status === Image.Ready
                preferredRendererType: Shape.CurveRenderer
                ShapePath {
                    strokeWidth: -1
                    strokeColor: "transparent"
                    fillColor: "transparent"
                    fillItem: coverTex
                    // Without it the picture filled only a corner on the TV (dpr 2) — MusicMeta.coverFit.
                    fillTransform: {
                        var f = MM.coverFit(coverBox.width, coverBox.height, coverTex.implicitWidth,
                                            coverTex.implicitHeight, Screen.devicePixelRatio)
                        return PlanarTransform.fromAffineMatrix(f.s, 0, 0, f.s, f.tx, f.ty)
                    }
                    PathRectangle { x: 0; y: 0; width: coverBox.width; height: coverBox.height; radius: coverBox.r }
                }
            }
            Rectangle {   // a hairline edge, so a dark cover doesn't melt into a dark backdrop
                anchors.fill: parent
                radius: coverBox.r
                color: "transparent"
                border.color: Qt.rgba(1, 1, 1, 0.10)
                border.width: 1
            }
            MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: page.playAll() }
        }

        Column {
            anchors.top: coverBox.bottom; anchors.topMargin: 34
            width: parent.width
            spacing: 0
            Text {
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                text: page.about.title
                color: Theme.text1; font.family: Theme.font; font.weight: 800; font.pixelSize: 40
                lineHeight: 1.08
                wrapMode: Text.WordWrap; maximumLineCount: 2; elide: Text.ElideRight
            }
            Item { width: 1; height: 10; visible: artistTxt.visible }
            Text {
                id: artistTxt
                visible: text !== ""
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                text: page.artistLine
                color: Theme.text2; font.family: Theme.font; font.weight: 600; font.pixelSize: 22
                wrapMode: Text.WordWrap; maximumLineCount: 2; elide: Text.ElideRight
            }
            Item { width: 1; height: 12 }
            Text {
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                text: page.metaLine
                color: Theme.text3; font.family: Theme.font; font.weight: 600; font.pixelSize: 18
                elide: Text.ElideRight
            }
            Item { width: 1; height: 32 }
            Row {
                anchors.horizontalCenter: parent.horizontalCenter
                spacing: 26
                RoundBtn {
                    anchors.verticalCenter: parent.verticalCenter
                    icon: page.inList ? "heartFill" : "heart"
                    iconColor: page.inList ? Theme.error : "#ffffff"
                    size: 68; iconScale: 0.4
                    focused: page.btnFoc("like")
                    onHovered: (at) => { if (page.pointerMoved(at)) { page.zone = "buttons"; page.btnKey = "like" } }
                    onClicked: page.press("like")
                }
                RoundBtn {
                    anchors.verticalCenter: parent.verticalCenter
                    primary: true
                    icon: "play"; size: 100; iconScale: 0.36; iconShift: 3
                    focused: page.btnFoc("play")
                    onHovered: (at) => { if (page.pointerMoved(at)) { page.zone = "buttons"; page.btnKey = "play" } }
                    onClicked: page.press("play")
                }
                RoundBtn {
                    visible: page.buttons.indexOf("shuffle") >= 0
                    anchors.verticalCenter: parent.verticalCenter
                    icon: "shuffle"; size: 68; iconScale: 0.4
                    focused: page.btnFoc("shuffle")
                    onHovered: (at) => { if (page.pointerMoved(at)) { page.zone = "buttons"; page.btnKey = "shuffle" } }
                    onClicked: page.press("shuffle")
                }
                RoundBtn {
                    visible: page.kidsBtn
                    anchors.verticalCenter: parent.verticalCenter
                    icon: "baby"; size: 68; iconScale: 0.42
                    iconColor: page.kidsAllowed ? "#5ee0b5" : "#ffffff"
                    focused: page.btnFoc("kids")
                    onHovered: (at) => { if (page.pointerMoved(at)) { page.zone = "buttons"; page.btnKey = "kids" } }
                    onClicked: page.press("kids")
                }
            }
            Item { width: 1; height: 18 }
            Text {   // what the ringed button does — the round buttons carry no words of their own
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                text: page.btnHint
                opacity: text !== "" ? 1 : 0
                color: Theme.text2; font.family: Theme.font; font.weight: 700; font.pixelSize: 17
            }
        }
    }

    // ---- the track list (Metrolist's SongListItem rows) ----
    ListView {
        id: list
        x: 800
        y: 118
        width: parent.width - x - 90
        // Exactly ten rows (84 + 4 apart): the D-pad scrolls whole rows, so none is ever cut at an edge.
        height: 10 * 88 - 4
        clip: true
        spacing: 4
        model: page.tracks
        boundsBehavior: Flickable.StopAtBounds
        keyNavigationEnabled: false
        delegate: Item {
            id: row
            required property var modelData
            required property int index
            readonly property bool foc: page.zone === "list" && page.listIdx === index
            readonly property bool act: page.activeE > 0 && modelData.n === page.activeE
            readonly property bool live: page.playingE > 0 && modelData.n === page.playingE
            width: list.width
            height: 84
            Rectangle {
                anchors.fill: parent
                radius: 14
                color: row.foc ? Qt.rgba(1, 1, 1, 0.11) : (row.act ? Theme.alpha(Theme.accent, 0.12) : "transparent")
                border.color: row.foc ? "#ffffff" : "transparent"
                border.width: row.foc ? 3 : 0
            }
            Item {
                id: lead
                x: 14
                width: 60; height: 60
                anchors.verticalCenter: parent.verticalCenter
                Text {   // an album: the track's number
                    visible: !page.thumbs && !row.act
                    anchors.centerIn: parent
                    text: row.modelData.n
                    color: Theme.text3; font.family: Theme.font; font.weight: 700; font.pixelSize: 21
                }
                Image {  // a playlist: the track's own cover (the collection's where it has none)
                    id: thumb
                    visible: page.thumbs
                    anchors.fill: parent
                    source: page.thumbs ? (row.modelData.still !== "" ? row.modelData.still : page.cover) : ""
                    sourceSize: Qt.size(120, 120)
                    fillMode: Image.PreserveAspectCrop
                    asynchronous: true
                    smooth: true
                }
                Rectangle {
                    visible: page.thumbs
                    anchors.fill: parent
                    color: row.act ? Qt.rgba(0, 0, 0, 0.5) : (thumb.status === Image.Ready ? "transparent" : Qt.rgba(1, 1, 1, 0.06))
                    border.color: Qt.rgba(1, 1, 1, 0.08)
                    border.width: 1
                }
                SoundBars {
                    visible: row.act
                    anchors.centerIn: parent
                    color: page.thumbs ? "#ffffff" : Theme.accent
                    playing: row.live && page.playingNow
                }
            }
            Column {
                anchors.left: lead.right; anchors.leftMargin: 20
                anchors.right: trail.left; anchors.rightMargin: 12
                anchors.verticalCenter: parent.verticalCenter
                spacing: 4
                Text {
                    width: parent.width
                    text: row.modelData.title !== "" ? row.modelData.title : ("Трек " + row.modelData.n)
                    color: row.act ? Theme.accent : Theme.text1
                    font.family: Theme.font; font.weight: 700; font.pixelSize: 22
                    elide: Text.ElideRight
                }
                Text {
                    readonly property string sub: page.subOf(row.modelData)
                    visible: sub !== ""
                    width: parent.width
                    text: sub
                    color: Theme.text3; font.family: Theme.font; font.weight: 600; font.pixelSize: 17
                    elide: Text.ElideRight
                }
            }
            Item {
                id: trail
                anchors.right: parent.right; anchors.rightMargin: 18
                width: 36; height: parent.height
                Glyph { visible: row.foc; anchors.centerIn: parent; name: "play"; size: 20; color: "#ffffff" }
            }
            MouseArea {
                id: rowMouse
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onPositionChanged: (mouse) => {
                    if (page.pointerMoved(rowMouse.mapToItem(null, mouse.x, mouse.y))) { page.zone = "list"; page.listIdx = row.index }
                }
                onClicked: { page.zone = "list"; page.listIdx = row.index; page.playTrack(row.modelData.n) }
            }
        }
    }

    // ---- no list (yet) ----
    Column {
        visible: page.tracks.length === 0 && page.tid !== ""
        x: list.x; width: list.width
        anchors.verticalCenter: parent.verticalCenter
        spacing: 16
        Rectangle {
            anchors.horizontalCenter: parent.horizontalCenter
            width: 84; height: 84; radius: 26
            color: Qt.rgba(1, 1, 1, 0.05); border.color: Qt.rgba(1, 1, 1, 0.1)
            Glyph {
                anchors.centerIn: parent
                name: page.listState === "loading" ? "audioLines" : "listMusic"; size: 38; color: Theme.text3
                SequentialAnimation on opacity {
                    running: !Settings.reduceMotion && page.listState === "loading" && page.visible
                    loops: Animation.Infinite
                    NumberAnimation { to: 0.35; duration: 600; easing.type: Easing.InOutSine }
                    NumberAnimation { to: 1.0; duration: 600; easing.type: Easing.InOutSine }
                }
            }
        }
        Text {
            anchors.horizontalCenter: parent.horizontalCenter
            text: page.listState === "loading" ? "Загружаю треки…" : "Список треков не пришёл"
            color: Theme.text1; font.family: Theme.font; font.weight: 800; font.pixelSize: 24
        }
        Text {
            visible: page.listState !== "loading"
            anchors.horizontalCenter: parent.horizontalCenter
            width: 560; horizontalAlignment: Text.AlignHCenter; wrapMode: Text.WordWrap
            text: "Включить можно и так — плеер пройдёт по трекам по порядку."
            color: Theme.text3; font.family: Theme.font; font.weight: 600; font.pixelSize: 17
        }
    }

    // ---- inline controls (white ring = focus, accent = state; see tv-dpad-navigation-model) ----------
    // The kids PIN for «Детям» (stage 6); its keys come through handleKey while it is open.
    PinPad { id: pinPad; anchors.fill: parent; z: 500 }

    component RoundBtn: Item {
        id: rb
        property string icon: ""
        property int size: 68
        property real iconScale: 0.4
        property int iconShift: 0                 // ▶ sits a little right of centre to look centred
        property bool primary: false              // Metrolist's big filled play button
        property color iconColor: primary ? Theme.accentInk : "#ffffff"
        property bool focused: false
        signal clicked()
        signal hovered(point at)                  // the cursor moved over it (window coordinates)
        width: size; height: size
        scale: focused && !Settings.reduceMotion ? 1.08 : 1.0
        Behavior on scale { NumberAnimation { duration: Theme.motionMs(160); easing.type: Easing.OutCubic } }
        Rectangle {
            anchors.fill: parent
            radius: width / 2
            color: rb.primary ? Theme.accent : (rb.focused ? Qt.rgba(1, 1, 1, 0.16) : Qt.rgba(1, 1, 1, 0.08))
            border.color: rb.focused ? "#ffffff" : (rb.primary ? "transparent" : Qt.rgba(1, 1, 1, 0.14))
            border.width: rb.focused ? 3 : 1
        }
        Glyph {
            anchors.centerIn: parent
            anchors.horizontalCenterOffset: rb.iconShift
            name: rb.icon; size: Math.round(rb.size * rb.iconScale); color: rb.iconColor
        }
        MouseArea {
            id: rbMouse
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onPositionChanged: (mouse) => rb.hovered(rbMouse.mapToItem(null, mouse.x, mouse.y))
            onClicked: rb.clicked()
        }
    }
    // Metrolist's PlayingIndicator: three bars that dance while the track sounds and rest when it does not.
    component SoundBars: Item {
        id: bars
        property bool playing: false
        property color color: Theme.accent
        width: 26; height: 24
        Repeater {
            model: 3
            delegate: Rectangle {
                id: bar
                required property int index
                property real h: [0.55, 1.0, 0.72][index]
                x: index * 10
                width: 6; radius: 2
                height: Math.max(4, bars.height * h)
                anchors.bottom: parent.bottom
                color: bars.color
                SequentialAnimation on h {
                    running: !Settings.reduceMotion && bars.playing && bars.visible
                    loops: Animation.Infinite
                    NumberAnimation { to: 0.22 + 0.12 * bar.index; duration: 260 + 90 * bar.index; easing.type: Easing.InOutSine }
                    NumberAnimation { to: 1.0 - 0.12 * bar.index; duration: 300 + 70 * bar.index; easing.type: Easing.InOutSine }
                }
            }
        }
    }
    Text {
        visible: page.zone === "list" && !KidsMode.active
        anchors.right: parent.right; anchors.rightMargin: 56; anchors.bottom: parent.bottom; anchors.bottomMargin: 15
        text: page.queueNote || "→ Поставить следующим"
        color: page.queueNote ? Theme.accent : Theme.text2; font.family: Theme.font; font.pixelSize: Theme.readingSize(17)
        MouseArea { anchors.fill: parent; onClicked: if (page.tracks[page.listIdx]) page.queueTrack(page.tracks[page.listIdx].n) }
    }

}
