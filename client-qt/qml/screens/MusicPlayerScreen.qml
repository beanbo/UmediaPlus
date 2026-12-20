import QtQuick
import QtQuick.Shapes
import App
import "MusicMeta.js" as MM

// -------------------------------------------------------------------------------------------------
// Music player: the now-playing screen for AUDIO titles (YouTube Music through InnerTube + yt-dlp,
// Subsonic, the PC's music folder, podcasts, audiobooks). Main.qml loads it instead of PlayerScreen
// when the entry being PLAYED comes from an audio source (Main.qml `audioPlayer`).
//
// There is no picture to show, so the screen is the cover: big artwork over a soft field of its own
// colours, the track, the transport and the album's queue. Everything underneath is the video
// player's: the same engine item (VlcVideoItem — libVLC, or ExoPlayer on the TV; no video surface is
// shown, the item just plays), the same gateway resolve (Streams.resolveAsync), the same watch
// history, and the same host contract (back / nextEp / requestPip / handleRemote / now*), so Main.qml,
// Home Assistant and the phone remote drive both players alike.
//
// An album or playlist is a "series" in the catalogue — season 1, its tracks are the episodes — so the
// entry is {id, s, e} and a track change goes through nextEp(s, e) exactly like an episode change.
// What differs from the video player:
//   * the next track's stream is resolved AHEAD (yt-dlp takes ~3 s a track), so an album plays on
//     without a silent gap and «Далее» answers at once;
//   * a collection the catalogue has no track list for (a voice-search hit) gets one from the gateway
//     (YouTube Music: listed from InnerTube); until it lands, or if it never does, the collection is
//     walked by asking the gateway for the next track BEFORE switching: a 404 means the list ended
//     there, not an error;
//   * inside a list it does hold, a track the gateway will never play (pulled from YouTube, a region
//     gate) is stepped over the way YouTube Music greys it out; the look-ahead usually finds it first;
//   * music starts every track at 0:00 (a «Продолжить» card's position is the one exception);
//     podcasts and audiobooks resume like video;
//   * shuffle / repeat, the queue panel, and an "ambient" state: the controls fade after a while and
//     the cover, the title and the progress stay.
// -------------------------------------------------------------------------------------------------
Item {
    id: player
    focus: true

    // ---- the host contract (Main.qml treats both players alike) ----
    signal back()
    signal nextEp(int s, int e)      // play another track of this collection, in either direction
    signal requestPip()              // desktop: shrink to the corner and keep playing while browsing
    signal playEntry(var entry)      // play ANOTHER collection: the radio once this one has run out
    signal swapClip(string query, int posMs)   // «Клип»: this song's music video in the video player (Main.swapToClip)
    property bool swapping: false              // the host is looking for it

    property bool pip: false
    onPipChanged: { if (pip) { player.queueOpen = false; idleTimer.stop() } else player.wake() }
    property var entry: ({ id: "", s: 1, e: 1 })

    readonly property bool isMusicPlayer: true
    readonly property bool nowPlaying: vlc.playing
    readonly property string nowTitle: player.line2 !== "" ? (player.trackTitle + " — " + player.line2) : player.trackTitle
    readonly property int nowPositionMs: vlc.positionMs
    readonly property int nowDurationMs: vlc.durationMs

    // ---- what is playing -------------------------------------------------------------------------
    function str(v) { return (v === undefined || v === null) ? "" : String(v) }
    readonly property var t: Catalog.revision >= 0 ? Catalog.title(entry.id) : ({})   // see TitleScreen.t
    readonly property string sid: str(entry.id)
    // Catalog first, the entry as the fallback: a «Продолжить» card or a voice-search hit may carry a
    // collection the catalogue no longer (or never) held — the YouTube Music shelf is replaced daily.
    readonly property string collTitle: str(t.title) !== "" ? str(t.title) : str(entry.title)
    readonly property string collCover: str(t.poster) !== "" ? str(t.poster) : str(entry.poster)
    // A playlist mixes albums: a track with its own square art (YouTube Music's googleusercontent — the
    // CDN hands any size) shows that instead of the playlist's mosaic. A video's 16:9 frame does not.
    readonly property string cover: ((about.kind === "playlist" || about.kind === "radio") && player.trackStill.indexOf("googleusercontent") >= 0)
                                    ? player.trackStill : player.collCover
    // The big cover is shown at ~620 px; YouTube Music hands out 544 px art, and its CDN serves any size
    // the URL asks for (the "=w544-h544" part, percent-encoded inside the gateway's /api/img?u=). A
    // failed hi-res load falls back to the original URL.
    property bool coverHiFailed: false
    onCoverChanged: coverHiFailed = false
    readonly property string coverHi: {
        if (player.coverHiFailed || player.cover.indexOf("googleusercontent") < 0) return player.cover
        return player.cover.replace(/(%3D|=)w\d{2,4}-h\d{2,4}/, "$1w1200-h1200")
    }
    readonly property color g0: (t.g0 !== undefined) ? t.g0 : "#2a2340"
    readonly property color g1: (t.g1 !== undefined) ? t.g1 : "#0f0d18"
    readonly property string source: {
        var s = str(t.source).toLowerCase()
        return s !== "" ? s : MM.sourceFromId(sid)
    }
    // Spoken word (a podcast, an audiobook) behaves like video: it resumes, and it gets ±15 s buttons.
    readonly property bool spoken: MM.isSpoken(source)
    readonly property string sourceName: MM.sourceName(source)

    // What the collection is and who made it (MusicMeta.about — the album page reads it the same way).
    readonly property var about: MM.about(player.sid, player.str(player.t.desc), player.collTitle,
                                          player.str(player.t.type), player.source)
    readonly property string kindLabel: MM.kindLabel(about.kind)

    // ---- the track list --------------------------------------------------------------------------
    readonly property int season: (entry.s !== undefined && entry.s > 0) ? entry.s : 1
    readonly property int trackNo: (entry.e !== undefined && entry.e > 0) ? entry.e : 1
    // A lone song is a "movie" in the catalogue: one track, nothing before or after it.
    readonly property bool single: str(t.type) === "movie" || about.kind === "song"
    // «Клип» — this song as its music video, in the video player (Main.swapToClip; YouTube Music only:
    // a podcast or an audiobook has no clip). Not in kids mode: the clip is YouTube's, and its radio after it.
    readonly property bool canClip: sid.indexOf("ytm_") === 0 && !spoken && !KidsMode.active
    function toClip() {
        var who = player.trackArtist !== "" ? player.trackArtist : player.about.artist
        if (!player.swapping) player.swapClip((who !== "" ? who + " " : "") + player.trackTitle, vlc.positionMs)
    }
    // Catalog.episodes() is a function call, not a binding source: re-read on every catalogue change.
    property var tracks: []
    function readTracks() {
        if (player.single) { player.tracks = []; return }
        var eps = Catalog.episodes(player.sid, player.season), out = [], invented = eps.length > 0
        for (var i = 0; i < eps.length; i++) {
            var nm = player.str(eps[i].title)
            // For an id it has never heard of, Catalog.episodes() makes up eight «Серия N» rows —
            // that is "no track list", not an eight-track album.
            if (!/^Серия \d+$/.test(nm)) invented = false
            // Who sings it, how long, its own art: what the gateway knows per track (a YouTube Music
            // playlist mixes artists and albums), shown in the queue and under the title.
            out.push({ n: eps[i].n, title: nm, artist: player.str(eps[i].artist),
                       durSec: eps[i].durSec !== undefined ? Number(eps[i].durSec) : -1,
                       dur: player.str(eps[i].dur), still: player.str(eps[i].still), vid: player.str(eps[i].vid) })
        }
        player.tracks = invented ? [] : out
    }
    // A YouTube Music album or playlist the catalogue has no track list for (a voice-search hit, a
    // «Продолжить» card the daily shelf refresh has dropped) gets one from the gateway, which lists it
    // from InnerTube (/api/umedia/series). Catalog.requestSeries merges it into the catalogue and says
    // so with seriesReady. Once per collection, like Home's asks: a failed one leaves the next track to
    // the guess-and-check below, as before there was a list to ask for.
    property string _tracksAsked: ""
    function askTracks() {
        if (player.single || player.tracks.length > 0 || player._tracksAsked === player.sid) return
        if (player.sid.indexOf("ytm_album_") !== 0 && player.sid.indexOf("ytm_pl_") !== 0) return
        player._tracksAsked = player.sid
        DebugRelay.mark("music track list: asking for " + player.sid)
        Catalog.requestSeries(player.sid, player.season)
    }
    Connections {
        target: Catalog
        // Re-roll shuffle only when its pick fell out of the list: a catalogue bump (posters merging,
        // the daily shelf refresh) must not keep changing «Далее» under the listener.
        function onRevisionChanged() {
            if (!player.ready) return
            player.readTracks()
            if (player.shuffle && !player.hasTrack(player.shuffleNext)) player.rollShuffle()
        }
        // The list asked for above (or by Home, for a «Продолжить» card) has landed — or not.
        function onSeriesReady(id, season, seasons, notFound) {
            if (!player.ready || id !== player.sid || season !== player.season) return
            player.readTracks()
            DebugRelay.mark("music track list " + id + ": " + (player.tracks.length > 0
                            ? player.tracks.length + " tracks" : (notFound ? "none (404)" : "failed")))
        }
    }
    function hasTrack(n) {
        for (var i = 0; i < player.tracks.length; i++) if (player.tracks[i].n === n) return true
        return false
    }
    readonly property int trackIdx: {
        for (var i = 0; i < player.tracks.length; i++) if (player.tracks[i].n === player.trackNo) return i
        return -1
    }
    readonly property bool listKnown: tracks.length > 0 && trackIdx >= 0
    function titleOfTrack(n) {
        for (var i = 0; i < player.tracks.length; i++)
            if (player.tracks[i].n === n && player.tracks[i].title !== "") return player.tracks[i].title
        return "Трек " + n
    }
    readonly property string trackTitle: (trackIdx >= 0 && tracks[trackIdx].title !== "") ? tracks[trackIdx].title
                                         : single ? about.title
                                         : (str(entry.ep) !== "" ? str(entry.ep) : ("Трек " + trackNo))
    readonly property string trackArtist: (trackIdx >= 0 && tracks[trackIdx].artist !== undefined) ? tracks[trackIdx].artist : ""
    readonly property string trackStill: (trackIdx >= 0 && tracks[trackIdx].still !== undefined) ? tracks[trackIdx].still : ""
    // The two lines under the title: who / from what. A playlist's track names its own artist when the
    // gateway knows it (the playlist is then the line below); without it the line is the playlist
    // itself. A podcast's is the show.
    readonly property string line2: {
        var k = about.kind
        if (k === "playlist" || k === "radio") return trackArtist !== "" ? trackArtist : about.title
        if (k === "podcast" || k === "audiobook") return about.title
        if (trackArtist !== "") return trackArtist
        if (about.artist !== "") return about.artist
        return (about.title !== trackTitle) ? about.title : ""
    }
    readonly property string line3: {
        var k = about.kind
        if (k === "playlist" || k === "radio") return trackArtist !== "" ? "«" + about.title + "»" : about.featured
        if (k === "podcast" || k === "audiobook") return about.artist
        if (about.title !== "" && about.title !== trackTitle && (trackArtist !== "" || about.artist !== ""))
            return "«" + about.title + "»"
        return ""
    }
    readonly property string positionLabel: {
        var pos = (single || (listKnown && tracks.length === 1)) ? ""
                : listKnown ? ("трек " + (trackIdx + 1) + " из " + tracks.length)
                : endsAt > 0 ? ("трек " + trackNo + " из " + endsAt)
                : ("трек " + trackNo)
        return histYear > 0 ? (pos !== "" ? pos + " · " + histYear : String(histYear)) : pos
    }

    // ---- shuffle / repeat ------------------------------------------------------------------------
    property bool shuffle: false
    // Kids mode (stage 6, docs/27-kids-mode.md): the playlist a grown-up allowed goes round and round — never on
    // into YouTube's radio.
    property string repeatMode: KidsMode.active ? "all" : "off"   // "off" | "all" | "one"
    readonly property bool canShuffle: listKnown && tracks.length > 2
    property var played: ({})                    // n -> true: heard this session (shuffle draws from the rest)
    property var backStack: []                   // where we came from, newest last — «назад» under shuffle
    property int shuffleNext: -1                 // what shuffle picked to play next (-1: nothing left)
    function rollShuffle() {
        if (!player.shuffle || !player.canShuffle) { player.shuffleNext = -1; return }
        var pool = [], i
        for (i = 0; i < player.tracks.length; i++)
            if (player.tracks[i].n !== player.trackNo && player.played[player.tracks[i].n] !== true
                && !player.isGone(player.tracks[i].n)) pool.push(player.tracks[i].n)
        if (pool.length === 0 && player.repeatMode === "all")
            for (i = 0; i < player.tracks.length; i++)
                if (player.tracks[i].n !== player.trackNo && !player.isGone(player.tracks[i].n)) pool.push(player.tracks[i].n)
        player.shuffleNext = pool.length ? pool[Math.floor(Math.random() * pool.length)] : -1
    }
    // off → all → one → off; a lone track has nothing to "repeat all" over, so it toggles off ↔ one.
    function cycleRepeat() {
        var lone = player.single || player.tracks.length <= 1
        player.repeatMode = player.repeatMode === "off" ? (lone ? "one" : "all")
                          : player.repeatMode === "all" ? "one" : "off"
        player.rollShuffle()
        player.toast(player.repeatMode === "all" ? "Повтор: весь список"
                     : player.repeatMode === "one" ? "Повтор: этот трек" : "Повтор выключен")
    }
    function toggleShuffle() {
        player.shuffle = !player.shuffle
        player.rollShuffle()
        player.toast(player.shuffle ? "Перемешивание включено" : "Перемешивание выключено")
    }

    // ---- what plays next / before ----------------------------------------------------------------
    // A list we do not hold ends where the gateway first answered 404 for "the next track": the number
    // of its last track once learned (0 = not yet). Per collection, not per track — back on track 1,
    // «Далее» is track 2 again.
    property int endsAt: 0
    // Tracks of a list we DO hold that the gateway will never play: 404 (pulled from YouTube — yt-dlp's
    // "Video unavailable") or 403 (a region, age or Premium gate). Found by the look-ahead or by opening
    // one, and stepped over the way YouTube Music greys them out. A playlist with one pulled song used to
    // stop dead on its error screen there, and with nobody at the remote the screensaver covered it 4 s
    // later (2026-10-17, «заставка выкидывает из музыки»). Not for a list we do not hold: there a 404 is
    // where the list ends (endsAt). Per collection, like `played`.
    property var gone: ({})
    property int _skips: 0                       // tracks found unplayable since one last resolved
    function isGone(n) { return player.gone[n] === true }
    function markGone(n) {
        if (player.isGone(n)) return
        var g = Object.assign({}, player.gone)
        g[n] = true
        player.gone = g
        player._skips++
        if (player.shuffleNext === n) player.rollShuffle()
    }
    // The gateway's verdict on a track: it will never play (as opposed to "try again later" — a 503).
    function unplayable(info) {
        var st = info ? Number(info.httpStatus || 0) : 0
        return (st === 404 || st === 403) && player.str(info.videoUrl) === ""
    }
    function firstLive() {
        for (var i = 0; i < player.tracks.length; i++) if (!player.isGone(player.tracks[i].n)) return player.tracks[i].n
        return -1
    }
    readonly property var nextTarget: {
        var tr = player.tracks, i = player.trackIdx, r = player.repeatMode, j
        if (player.listKnown) {
            if (player.shuffle && player.canShuffle)
                return player.shuffleNext !== -1 ? { s: player.season, e: player.shuffleNext } : null
            for (j = i + 1; j < tr.length; j++)
                if (!player.isGone(tr[j].n) && !player.heardInRadio(tr[j])) return { s: player.season, e: tr[j].n }
            if (r === "all") for (j = 0; j < i; j++) if (!player.isGone(tr[j].n)) return { s: player.season, e: tr[j].n }
            return null
        }
        if (tr.length > 0) {   // a list is known but this track is not in it: the next one that is
            for (j = 0; j < tr.length; j++) if (tr[j].n > player.trackNo && !player.isGone(tr[j].n)) return { s: player.season, e: tr[j].n }
            if (r === "all") { var f = player.firstLive(); if (f !== -1) return { s: player.season, e: f } }
            return null
        }
        if (player.single) return null
        // No list: the next track is a guess, checked with the gateway before anything switches.
        if (player.endsAt > 0 && player.trackNo >= player.endsAt)
            return (r === "all" && player.trackNo > 1) ? { s: player.season, e: 1, guessed: true } : null
        return { s: player.season, e: player.trackNo + 1, guessed: true }
    }
    readonly property bool hasNext: nextTarget !== null || radioTarget !== null || (!KidsMode.active && (MusicQueue.upcoming.length > 0 || entry.insertedTrack === true))
    readonly property var prevTarget: {
        if (player.shuffle && player.backStack.length > 0)
            return { s: player.season, e: player.backStack[player.backStack.length - 1], back: true }
        if (player.listKnown) {
            for (var j = player.trackIdx - 1; j >= 0; j--)
                if (!player.isGone(player.tracks[j].n)) return { s: player.season, e: player.tracks[j].n }
            return null
        }
        if (!player.single && player.trackNo > 1) return { s: player.season, e: player.trackNo - 1 }
        return null
    }
    readonly property string upNext: {
        if (player.finished) return ""
        if (player.repeatMode === "one") return "этот же трек — повтор"
        if (player.nextTarget !== null) return player.titleOfTrack(player.nextTarget.e)
        return player.radioTarget !== null ? player.radioTarget.title + " · радио" : ""
    }

    // ---- radio: the music goes on when the list ends (HA backlog 7ae6c76a) ---------------------------
    // «Включи AC/DC» played Thunderstruck and stopped there. Now, as YouTube Music's autoplay does, the end
    // of a collection — the last track of an album or a playlist with repeat off, or a lone song — goes on
    // into the RADIO of the track that was playing. The gateway lists a track's radio as the playlist
    // ytm_pl_RDAMVM<videoId> (/api/umedia/series, like any playlist: the track itself first, then ~50 like
    // it), and it plays as one. It starts after its seed, steps over what this session has heard already,
    // and its own last track goes on into ITS radio — endless. YouTube Music only (the seed is a videoId);
    // repeat one / all keeps meaning "this again", and spoken word stops at its end as before. Changing the
    // collection is the host's job: playEntry(entry) (Main.qml → win.playerEntry).
    readonly property bool isRadio: sid.indexOf("ytm_pl_RDAMVM") === 0
    // The playing track's videoId: a lone song carries it in its id, a row of a list in `vid`.
    readonly property string curVid: sid.indexOf("ytm_song_") === 0 ? sid.substring(9)
                                     : ((trackIdx >= 0 && tracks[trackIdx].vid !== undefined) ? tracks[trackIdx].vid : "")
    property var heardVids: ({})                 // videoId → true: played this session — a radio never repeats it
    property var deadVids: ({})                  // videoId → true: the gateway says it will never play
    function heardInRadio(row) {
        var v = player.str(row.vid)
        return player.isRadio && v !== "" && (player.heardVids[v] === true || player.deadVids[v] === true)
    }
    readonly property bool radioOn: Settings.albumRadio && source === "ytmusic" && !spoken && repeatMode === "off" && !KidsMode.active
    // Whose radio comes next: only where nothing follows in this collection.
    readonly property string radioId: (radioOn && curVid !== "" && nextTarget === null) ? "ytm_pl_RDAMVM" + curVid : ""
    readonly property var radioRows: {
        if (player.radioId === "" || Catalog.revision < 0) return []
        var eps = Catalog.episodes(player.radioId, 1), out = []
        for (var i = 0; i < eps.length; i++) if (player.str(eps[i].vid) !== "") out.push(eps[i])   // not a placeholder
        return out
    }
    readonly property var radioTarget: {
        var rows = player.radioRows
        for (var i = 0; i < rows.length; i++) {
            var v = player.str(rows[i].vid)
            if (v === player.curVid || player.heardVids[v] === true || player.deadVids[v] === true) continue
            return { id: player.radioId, s: 1, e: rows[i].n, vid: v, title: player.str(rows[i].title) }
        }
        return null
    }
    property string _radioAsked: ""
    property bool _radioWaiting: false           // the list ran out while its radio was still on the way
    onRadioIdChanged: if (player.ready) Qt.callLater(player.askRadio)
    function askRadio() {
        if (player.radioId === "" || player.radioRows.length > 0 || player._radioAsked === player.radioId) return
        player._radioAsked = player.radioId
        DebugRelay.mark("music radio: asking for " + player.radioId)
        Catalog.requestSeries(player.radioId, 1)
    }
    onRadioTargetChanged: {
        if (player._radioWaiting && player.radioTarget !== null && player.finished) {
            player._radioWaiting = false
            player.goRadio("auto")
        }
    }
    function goRadio(how) {
        var rt = player.radioTarget
        if (rt === null) return false
        // What the radio is called wherever it shows: this player's header, the history, the album page.
        var title = player.trackTitle !== "" ? "Радио: " + player.trackTitle : "Радио"
        Catalog.rememberTitle({ id: rt.id, title: title, poster: player.cover, type: "series" })
        player.saveProgress(true)
        player._jumpHow = how
        DebugRelay.mark("music radio: " + player.sid + " → " + rt.id + " e" + rt.e + " (" + how + ")")
        player.playEntry({ id: rt.id, s: 1, e: rt.e, title: title, poster: player.cover })
        return true
    }

    // ---- opening a track ---------------------------------------------------------------------------
    property var streamInfo: ({})
    property string streamUrl: ""
    property string openToken: ""                // the resolve whose answer may start playback
    property int _seq: 0
    // Per player, as in PlayerScreen: a closed player's late answer («mopen:1») must not start the next one's.
    readonly property string _tag: Date.now().toString(36) + Math.floor(Math.random() * 1e6).toString(36)
    readonly property bool opening: openToken !== ""
    property bool ready: false
    property bool started: false                 // this track has made a sound (the position moved)
    property bool finished: false                // the collection played out — ▶ starts it again
    // "ended" before a single second sounded is a failure, not the end of a song: a link the CDN refuses
    // (a googlevideo URL is bound to the IP that resolved it — 403 from anywhere else) ends at once, and
    // treating that as "next, please" ran a whole album through in seconds. It gets the error screen.
    property bool deadEnd: false
    property int _deadRetries: 0                 // a dead end is retried once, with a fresh link, unasked
    property int resumeMs: 0
    property bool resumed: false
    function keyOf(s, e) { return player.sid + "|" + s + "|" + e }
    function refFor() { return UmediaDirect.refFor(player.sid, player.str(entry.poster), player.str(entry.ref)) }

    function openStream() {
        player.deadEnd = false
        player.openToken = "mopen:" + player._tag + ":" + (++player._seq)
        player.started = false
        DebugRelay.mark("music resolve " + player.sid + " s" + player.season + "e" + player.trackNo)
        openGuard.restart()
        Streams.resolveAsync(player.sid, entry.s || 0, entry.e || 0, entry.src !== undefined ? entry.src : "",
                             "", "", player.openToken, player.refFor())
    }
    function finishOpen(info) {
        openGuard.stop()
        player.openToken = ""
        player.deadEnd = false
        if (player.skipUnplayable(info)) return
        player.applyStream(info)
        if (player.streamUrl !== "") player._skips = 0
        console.log("Music: s" + player.season + "e" + player.trackNo, "resolved", info.source || info.httpStatus)
        // Re-asserted per track: a transport stop (the remote's media keys → VlcVideoItem::stop) lets
        // go of this player's hold. Holds are per player now (ScreenAwake.h) — a video player swapped
        // out for this one no longer takes ours with it.
        vlc.setKeepScreenOn(true)
        vlc.play()            // an empty URL lands on the error overlay and its retry, as in PlayerScreen
    }
    // The track just opened will never play (unplayable) and the list we hold goes on: step over it in
    // the direction the listener was going — backwards after ⏮ or shuffle's «назад» — instead of
    // stopping on the error screen. A run of five is not a pulled song but the source refusing the whole
    // list (a gate on all of it): then the error screen says so, and the look-ahead stops spending
    // yt-dlp runs on it (the gateway's hourly budget, and YouTube's patience with this IP).
    property string _enterHow: ""                // how the current track was reached (goTo's `how`; "" = opened)
    function skipUnplayable(info) {
        if (!player.unplayable(info) || !player.hasTrack(player.trackNo) || player._skips >= 5) return false
        player.markGone(player.trackNo)
        var how = player._enterHow
        var back = (how === "prev" || how === "back") && player.prevTarget !== null
        if (!back && player.nextTarget === null) {                    // nothing playable after it in this list…
            if (player.radioTarget === null) return false
            DebugRelay.mark("music: s" + player.season + "e" + player.trackNo + " unplayable (" + info.httpStatus + "), on to the radio")
            player.toast("«" + player.trackTitle + "» недоступен — дальше радио")
            player.goRadio(how === "auto" ? "auto" : "next")          // …but its radio is
            return true
        }
        DebugRelay.mark("music: s" + player.season + "e" + player.trackNo + " unplayable (" + info.httpStatus + "), skipped")
        player.toast("«" + player.trackTitle + "» недоступен — пропускаю")
        if (back) player.goPrev(true)
        else player.goTo(player.nextTarget, how === "auto" ? "auto" : "next")
        return true
    }
    function applyStream(info) {
        player.streamInfo = info
        player.streamUrl = player.str(info.videoUrl)
        vlc.httpUserAgent = player.str(info.userAgent)
        vlc.httpReferrer = player.str(info.referer)
        vlc.sourceHints = info.video || ({})
        vlc.setSubtitleSlaves([])
        vlc.source = player.streamUrl
    }
    Timer {
        id: openGuard
        interval: 45000       // Streams caps each leg; this is only the "never stuck on a spinner" net
        onTriggered: if (player.opening) player.finishOpen({ httpStatus: 0, retryable: true })
    }

    // The next track, resolved ahead: { key, id, s, e, token, done, info, atMs }. Usually of this collection;
    // the radio's first track (tg.id) is another one, and its key is what enterTrack computes over there.
    property var pre: null
    property var pendingJump: null               // { key, s, e, how }: switch once `pre` says it exists
    property int _preSeq: 0
    function prefetch(tg) {
        if (!tg) return
        var id = tg.id !== undefined ? tg.id : player.sid
        if (player.single && id === player.sid) return
        var k = id + "|" + tg.s + "|" + tg.e
        if (player.pre !== null && player.pre.key === k) return
        var tok = "mpre:" + player._tag + ":" + (++player._preSeq)
        player.pre = { key: k, id: id, s: tg.s, e: tg.e, token: tok, done: false, info: ({}), atMs: 0 }
        var own = id === player.sid
        Streams.resolveAsync(id, tg.s, tg.e, (own && entry.src !== undefined) ? entry.src : "", "", "", tok,
                             own ? player.refFor() : UmediaDirect.refFor(id, "", ""))
    }
    function preUsable(k) {
        var p = player.pre
        if (p === null || p.key !== k || !p.done || player.str(p.info.videoUrl) === "") return false
        return Date.now() - p.atMs < 2 * 3600 * 1000      // googlevideo links live ~6 h
    }
    Connections {
        target: Streams
        function onResolvedReady(token, result) {
            if (token === player.openToken && player.openToken !== "") { player.finishOpen(result || ({})); return }
            var p = player.pre
            if (p !== null && token === p.token) {
                player.pre = { key: p.key, id: p.id, s: p.s, e: p.e, token: p.token, done: true, info: result || ({}), atMs: Date.now() }
                player.prefetchLanded()
            }
        }
    }
    function prefetchLanded() {
        var p = player.pre
        var ok = player.str(p.info.videoUrl) !== ""
        if (p.id !== player.sid) {   // the radio's first track: one pulled from YouTube is passed over
            DebugRelay.mark("music prefetch radio " + p.id + " e" + p.e + (ok ? " ok" : (" failed " + p.info.httpStatus)))
            if (ok) player._skips = 0
            var rt = player.radioTarget
            if (!ok && player.unplayable(p.info) && rt !== null && rt.id === p.id && rt.e === p.e) {
                var dv = Object.assign({}, player.deadVids)
                dv[rt.vid] = true
                player.deadVids = dv          // radioTarget moves on; the next look-ahead tick resolves that one
            }
            return
        }
        var gone = !ok && p.info.httpStatus === 404
        DebugRelay.mark("music prefetch s" + p.s + "e" + p.e + (ok ? " ok" : (" failed " + p.info.httpStatus)))
        if (ok) player._skips = 0
        // The guessed next track of a list we do not hold is not there: the list ends with this one.
        if (gone && !player.listKnown && p.e > 1 && (player.endsAt === 0 || p.e - 1 < player.endsAt))
            player.endsAt = p.e - 1
        // A track of a list we DO hold that will never play: «Далее» and the end of this track step over
        // it (nextTarget), and the look-ahead resolves the one after on its next tick.
        if (player.unplayable(p.info) && player.hasTrack(p.e)) player.markGone(p.e)
        var j = player.pendingJump
        if (j === null || j.key !== p.key) return
        player.pendingJump = null
        if (player.isGone(p.e)) {   // the track list landed while this guess was out, and it holds the track
            if (player.nextTarget !== null) player.goTo(player.nextTarget, j.how)
            else if (j.how === "auto") player.finished = true
            return
        }
        if (gone) {
            player.toast("Это был последний трек")
            if (j.how === "auto") player.finished = true
            return
        }
        // Found — or a transient failure, which the normal open turns into the error screen with a retry.
        player._jumpHow = j.how
        player.nextEp(p.s, p.e)
    }

    // Every track change comes through here. `how`: "next" | "prev" | "back" (shuffle history) |
    // "auto" (the previous one ended) | "pick" (from the queue).
    property string _jumpHow: ""
    function goTo(tg, how) {
        if (!tg) return
        if (tg.s === player.season && tg.e === player.trackNo) { player.restartTrack(); return }
        // Only a pick can land here (the queue lists such a track, dimmed): next/prev already pass it by.
        if (player.isGone(tg.e) && player.hasTrack(tg.e)) { player.toast("«" + player.titleOfTrack(tg.e) + "» недоступен"); return }
        var k = player.keyOf(tg.s, tg.e)
        if (tg.guessed === true && !player.preUsable(k)) {
            player.pendingJump = { key: k, s: tg.s, e: tg.e, how: how }
            player.prefetch(tg)                                   // no-op while it is already in flight
            if (player.pre !== null && player.pre.key === k && player.pre.done) player.prefetchLanded()
            return
        }
        player.saveProgress(true)
        player._jumpHow = how
        player.nextEp(tg.s, tg.e)
    }
    function queuedNext() {
        if (KidsMode.active) return false
        const follow = player.nextTarget
        const resume = follow ? {id:player.sid, s:follow.s, e:follow.e, title:entry.title, poster:entry.poster}
            : player.radioTarget ? {id:player.radioTarget.id, s:1, e:player.radioTarget.e, title:player.radioTarget.title} : {}
        const next = MusicQueue.advance(resume, entry.insertedTrack === true)
        if (!next.id) return false
        player.saveProgress(true)
        player.saveQueueState()
        player.playEntry(next)
        return true
    }
    function goNext() {
        if (player.queuedNext() || entry.insertedTrack) return
        if (player.nextTarget !== null) player.goTo(player.nextTarget, "next")
        else player.goRadio("next")
    }
    // ⏮ restarts a track that has been playing a while (every player's convention); `strict` — Home
    // Assistant's «предыдущий трек» — always means the track before.
    function goPrev(strict) {
        var p = player.prevTarget
        if (p === null || (!strict && vlc.positionMs > 3000)) { player.restartTrack(); return }
        if (p.back === true) {
            var bs = player.backStack.slice()
            bs.pop()
            player.backStack = bs
            player.goTo({ s: p.s, e: p.e }, "back")
        } else player.goTo(p, "prev")
    }
    function pickTrack(n) { player.goTo({ s: player.season, e: n }, "pick") }
    function restartTrack() {
        player.finished = false
        if (vlc.status === "error" || player.deadEnd || player.streamUrl === "") { player.openStream(); return }
        if (vlc.status === "ended") { player.resumed = true; vlc.play(); return }   // reload: start from 0:00
        vlc.seek(0)
        if (!vlc.playing) vlc.resume()
    }
    // The end of the collection: ▶ plays it again from its first track.
    function playFromTop() {
        player.finished = false
        var first = player.listKnown ? player.firstLive() : -1
        if (first !== -1 && first !== player.trackNo) player.goTo({ s: player.season, e: first }, "pick")
        else if (!player.listKnown && !player.single && player.trackNo > 1) player.goTo({ s: player.season, e: 1 }, "pick")
        else player.restartTrack()
    }
    function togglePlay() {
        if ((vlc.status === "error" || player.deadEnd) && !player.opening) { player.openStream(); return }
        if (player.finished || (vlc.status === "ended" && !player.opening)) { player.playFromTop(); return }
        vlc.togglePlay()
    }
    // Kids screen time (stage 4): when the day's time is up or it is bedtime, the song playing is let finish
    // (a long one — over 5 minutes left — stops now), and then the kids Home says «На сегодня всё».
    readonly property bool kidsTimeUp: KidsMode.active && KidsMode.blocked
    onKidsTimeUpChanged: if (kidsTimeUp && vlc.durationMs - vlc.positionMs > 5 * 60000) { player.saveProgress(true); player.back() }
    function trackEnded() {
        player.saveProgress(true)
        if (player.kidsTimeUp) { player.back(); return }
        if (player.queuedNext()) return
        if (entry.insertedTrack) { player.finished = true; return }
        if (player.repeatMode === "one" || (player.repeatMode === "all" && player.nextTarget === null)) {
            player.restartTrack()
            return
        }
        if (player.nextTarget !== null) { player.goTo(player.nextTarget, "auto"); return }
        if (player.goRadio("auto")) return
        // The radio's list is still on its way (a very short last track): carry on the moment it lands.
        player._radioWaiting = player.radioId !== "" && player._radioAsked === player.radioId
        player.finished = true
        player.wake()
    }

    // Entering a track: the first open, and every change of `entry` after it.
    property string _curKey: ""
    property string _curId: ""
    property int _curTrack: 0
    // Deferred: this handler can run BEFORE the bindings on `entry` (trackNo, season, tracks…) catch up,
    // and reading them here gave the PREVIOUS track's number — the prefetch went unrecognised, and the
    // previous track's prefetched link was once played for the new one. callLater also folds a burst
    // («Далее» pressed three times) into one open of the last track.
    onEntryChanged: if (player.ready) Qt.callLater(player.enterTrack)
    function saveQueueState() {
        if (!player._curId || KidsMode.active || entry.insertedTrack) return
        MusicQueue.save(player._curId, {e:player._curTrack, s:player.season, shuffle:player.shuffle,
            repeat:player.repeatMode, played:player.played, back:player.backStack, next:player.shuffleNext})
    }
    function enterTrack() {
        var k = player.keyOf(player.season, player.trackNo)
        player._enterHow = player._jumpHow
        if (player._curId !== player.sid) {
            // Another collection: its own history. Shuffle/repeat are the listener's choice and stay —
            // and «Перемешать» on the album page asks for shuffle (entry.shuffle) with its first track.
            player.played = ({})
            player.backStack = []
            player.endsAt = 0
            player.gone = ({})
            player._skips = 0
            // …except the radio's first track, resolved ahead from the collection it follows.
            if (player.pre !== null && player.pre.id !== player.sid) player.pre = null
            player.pendingJump = null
            const saved = MusicQueue.saved(player.sid)
            if (saved.shuffle && entry.shuffle !== true && !KidsMode.active && !entry.insertedTrack) {
                player.shuffle = true; player.repeatMode = saved.repeat || "off"
                player.played = saved.played || ({}); player.backStack = saved.back || []
            }
            if (entry.shuffle === true) player.shuffle = true
        } else if (player._curTrack > 0 && player._curTrack !== player.trackNo && player._jumpHow !== "back"
                   && !player.isGone(player._curTrack)) {   // «назад» must not walk into a dead track
            var bs = player.backStack.slice()
            bs.push(player._curTrack)
            if (bs.length > 200) bs.shift()
            player.backStack = bs
        }
        player.readTracks()
        player.askTracks()
        if (player.curVid !== "") {   // heard: no radio of this session plays it again
            var hv = Object.assign({}, player.heardVids)
            hv[player.curVid] = true
            player.heardVids = hv
        }
        player._radioWaiting = false
        Qt.callLater(player.askRadio)   // the last track (or a lone song): its radio is asked for now, not at its end
        var pl = Object.assign({}, player.played)
        pl[player.trackNo] = true
        if (player.listKnown) {   // every track heard (or unplayable): shuffle starts a new round
            var all = true
            for (var i = 0; i < player.tracks.length && all; i++)
                all = pl[player.tracks[i].n] === true || player.isGone(player.tracks[i].n)
            if (all) { pl = ({}); pl[player.trackNo] = true }
        }
        player.played = pl
        player._curKey = k
        player._curId = player.sid
        player._curTrack = player.trackNo
        player.finished = false
        player.deadEnd = false
        player._deadRetries = 0
        player.resumed = false
        player.started = false
        player.lastSavedMs = -1000000
        player.cancelScrub()
        player.resumeMs = player.startPosition()
        const savedNext = MusicQueue.saved(player.sid)
        if (entry.restoreQueue && savedNext.next > 0 && player.hasTrack(savedNext.next)) player.shuffleNext = savedNext.next
        else player.rollShuffle()
        player.saveQueueState()
        player.publishNowPlaying()
        player.resetLyricsForTrack()
        if (player.lyricsOpen) player.loadLyrics(false)
        // The prefetched stream: done → play it now; still in flight → its answer IS this open.
        if (player.preUsable(k)) {
            var info = player.pre.info
            player.pre = null
            DebugRelay.mark("music track from prefetch s" + player.season + "e" + player.trackNo)
            player.finishOpen(info)
        } else if (player.pre !== null && player.pre.key === k && !player.pre.done) {
            player.openToken = player.pre.token
            player.pre = null
            openGuard.restart()
        } else {
            player.openStream()
        }
        player._jumpHow = ""
    }
    // Music starts a track at 0:00 — auto-advance into a track heard halfway last week must not land
    // mid-song. A «Продолжить» card says where it left off (posMs): that one ask is honoured. A podcast
    // or an audiobook resumes like a film.
    function startPosition() {
        if (entry.posMs !== undefined && Number(entry.posMs) > 3000) return Number(entry.posMs)
        if (!player.spoken) return 0
        var p = player.savedProgress()
        return (p && p.positionMs !== undefined) ? p.positionMs : 0
    }
    function savedProgress() {
        var latest = ProgressStore.latestForEpisode(player.sid, entry.s || 0, entry.e || 0, Settings.profileName)
        if (latest && latest.positionMs !== undefined) return latest
        return ProgressStore.get(player.sid, entry.s || 0, entry.e || 0, "umedia", Settings.profileName)
    }

    // ---- history, now-playing ------------------------------------------------------------------------
    // Saved like an episode (the album page's «Продолжить» and the history sync read it); the dub key is
    // the one PlayerScreen wrote these tracks under, so older records keep matching.
    readonly property bool noSave: entry.noSave === true
    property int lastSavedMs: -1000000
    readonly property string histType: str(t.type) !== "" ? str(t.type) : (str(entry.type) !== "" ? str(entry.type) : (single ? "movie" : "series"))
    readonly property int histYear: (t.year !== undefined && t.year > 0) ? t.year : ((entry.year !== undefined && entry.year > 0) ? entry.year : 0)
    function saveProgress(force) {
        if (player.noSave || player.opening || vlc.durationMs <= 0) return
        // Only the track the engine is playing NOW. nextEp() swaps `entry` at once, enterTrack() follows a
        // turn later (callLater above), and in between the engine still reports the previous track: vlc's
        // "not playing" right after "ended" saved the NEXT track at the previous one's end (99 % = heard,
        // «Продолжить» skipped it), and so did a second «Далее» pressed in that gap. A prefetched track
        // opens with no resolve, so the old numbers outlive enterTrack() until the new media reports a
        // position — hence `started` as well.
        if (player._curKey !== player.keyOf(player.season, player.trackNo) || !player.started) return
        if (!force && Math.abs(vlc.positionMs - player.lastSavedMs) < 2000) return
        player.lastSavedMs = vlc.positionMs
        ProgressStore.save(player.sid, entry.s || 0, entry.e || 0, vlc.positionMs, vlc.durationMs,
                           "umedia", Settings.profileName, "", 0,
                           player.collTitle, player.collCover, player.histYear, player.histType,
                           !force, player.str(player.t.imdbId))
    }
    // Android's media session: what the TV's now-playing surfaces and «поставь на паузу» address.
    function publishNowPlaying() {
        var sub = player.line2
        if (player.about.kind === "album" && player.about.title !== "" && player.about.title !== player.trackTitle)
            sub = (sub !== "" ? sub + " · " : "") + player.about.title
        vlc.setNowPlaying(player.trackTitle, sub)
    }
    // ---- synchronized lyrics (LRCLIB via gateway /api/lyrics) ------------------------------------
    readonly property bool canLyrics: !player.spoken && AudioTools.available
    property bool lyricsOpen: false
    property string lyricsStatus: ""          // "" | "loading" | "ready" | "empty" | "instrumental" | "error"
    property string lyricsError: ""
    property bool lyricsSynced: false
    property var lyricsLines: []              // [{ms, text}, ...]
    property string _lyricsKey: ""
    property int _lyricsReqSeq: 0
    property var _lyricsCache: ({})           // key -> {status, synced, lines, error}
    property bool _lyricsDurRetried: false
    readonly property int activeLyricIdx: {
        if (!lyricsOpen || !lyricsSynced || lyricsLines.length === 0) return -1
        var pos = vlc.positionMs + 250        // slight lead so the line highlights right as the vocal enters
        var lo = 0, hi = lyricsLines.length - 1, ans = -1
        while (lo <= hi) {
            var mid = (lo + hi) >> 1
            if (lyricsLines[mid].ms <= pos) { ans = mid; lo = mid + 1 }
            else hi = mid - 1
        }
        return ans
    }
    function lyricsTrackKey() {
        return player.sid + "|" + player.trackNo + "|" + player.trackTitle
    }
    function lyricsArtistQuery() {
        if (player.trackArtist !== "") return player.trackArtist
        if (player.about.artist !== "") return player.about.artist
        if (player.about.kind !== "playlist" && player.about.kind !== "radio" && player.line2 !== player.trackTitle)
            return player.line2
        return ""
    }
    function lyricsAlbumQuery() {
        return player.about.kind === "album" ? player.about.title : ""
    }
    function lyricsDurationSec() {
        if (vlc.durationMs > 0) return Math.round(vlc.durationMs / 1000)
        if (player.trackIdx >= 0 && player.tracks[player.trackIdx].durSec > 0)
            return Math.round(player.tracks[player.trackIdx].durSec)
        return 0
    }
    function resetLyricsForTrack() {
        var k = player.lyricsTrackKey()
        if (k === player._lyricsKey) return
        player._lyricsKey = k
        player._lyricsDurRetried = false
        var cached = player._lyricsCache[k]
        if (cached) {
            player.lyricsStatus = cached.status
            player.lyricsSynced = cached.synced
            player.lyricsLines = cached.lines
            player.lyricsError = cached.error || ""
        } else {
            player.lyricsStatus = ""
            player.lyricsSynced = false
            player.lyricsLines = []
            player.lyricsError = ""
        }
    }
    function loadLyrics(force) {
        if (!player.canLyrics) return
        var k = player.lyricsTrackKey()
        player._lyricsKey = k
        if (!force && player._lyricsCache[k]) {
            var c = player._lyricsCache[k]
            player.lyricsStatus = c.status
            player.lyricsSynced = c.synced
            player.lyricsLines = c.lines
            player.lyricsError = c.error || ""
            return
        }
        if (!force && player.lyricsStatus === "loading") return
        var title = player.trackTitle
        if (title === "" || /^Трек \d+$/.test(title)) {
            player.lyricsStatus = "empty"
            player.lyricsLines = []
            player.lyricsSynced = false
            return
        }
        var seq = ++player._lyricsReqSeq
        player.lyricsStatus = "loading"
        player.lyricsError = ""
        AudioTools.fetchLyrics(title, player.lyricsArtistQuery(), player.lyricsAlbumQuery(), player.lyricsDurationSec(),
                               function (ok, data, error) {
            if (seq !== player._lyricsReqSeq || k !== player.lyricsTrackKey()) return
            var entry = { status: "empty", synced: false, lines: [], error: "" }
            if (!ok || !data) {
                entry.status = "error"
                entry.error = error || "Не удалось загрузить текст"
            } else if (data.instrumental === true) {
                entry.status = "instrumental"
            } else if (data.found === true && data.lines && data.lines.length > 0) {
                entry.status = "ready"
                entry.synced = data.synced === true
                entry.lines = data.lines
            } else {
                entry.status = "empty"
            }
            if (entry.status !== "error") {
                var cache = Object.assign({}, player._lyricsCache)
                cache[k] = entry
                player._lyricsCache = cache
            }
            player.lyricsStatus = entry.status
            player.lyricsSynced = entry.synced
            player.lyricsLines = entry.lines
            player.lyricsError = entry.error
            DebugRelay.mark("lyrics " + k + ": " + entry.status + (entry.synced ? " synced(" + entry.lines.length + ")" : ""))
        })
    }
    function toggleLyrics(dir) {
        if (!player.canLyrics) { player.toast("Текст недоступен для этого источника"); return false }
        var want = (dir === undefined || dir === 0) ? !player.lyricsOpen : (dir > 0)
        if (want && player.queueOpen) player.queueOpen = false
        player.lyricsOpen = want
        if (want) {
            player.resetLyricsForTrack()
            player.loadLyrics(false)
        }
        return want
    }
    onTrackTitleChanged: {
        if (player.ready) {
            player.publishNowPlaying()
            if (player.lyricsOpen) { player.resetLyricsForTrack(); player.loadLyrics(false) }
        }
    }
    onLine2Changed: if (player.ready) player.publishNowPlaying()
    // The phone remote's now-playing card (through the gateway).
    function pushNowPlaying() {
        if (player.noSave) return
        RemoteRelay.pushState({ "title": player.nowTitle, "id": player.sid, "s": entry.s || 0, "e": entry.e || 0,
                                "positionMs": vlc.positionMs, "durationMs": vlc.durationMs, "playing": vlc.playing })
    }
    Timer { interval: 5000; running: true; repeat: true; onTriggered: { player.saveProgress(false); player.pushNowPlaying() } }

    // ---- seeking -------------------------------------------------------------------------------------
    // ←/→ on the bar PROPOSE a position (the bar and the clock show it) and it is applied once, a moment
    // after the last press or at once on OK — the same deferred seek as PlayerScreen, shorter for music.
    readonly property int seekStep: spoken ? 15000 : 5000
    property int scrubMs: -1
    readonly property bool scrubbing: scrubMs >= 0
    Timer { id: scrubTimer; interval: 1200; onTriggered: player.commitScrub() }
    function scrubBy(delta) {
        if (vlc.durationMs <= 0) { vlc.nudge(delta); return }
        var base = player.scrubbing ? player.scrubMs : vlc.positionMs
        player.scrubMs = Math.max(0, Math.min(Math.max(0, vlc.durationMs - 1500), base + delta))
        scrubTimer.restart()
        player.wake()
    }
    function commitScrub() {
        scrubTimer.stop()
        if (!player.scrubbing) return
        var target = player.scrubMs
        player.scrubMs = -1
        vlc.seek(target)
    }
    function cancelScrub() { scrubTimer.stop(); player.scrubMs = -1 }
    function jumpNow(delta) { player.cancelScrub(); vlc.nudge(delta) }
    readonly property real frac: vlc.durationMs > 0
                                 ? Math.max(0, Math.min(1, (player.scrubbing ? player.scrubMs
                                                            : (player.dragFrac >= 0 ? player.dragFrac * vlc.durationMs
                                                                                     : vlc.positionMs)) / vlc.durationMs))
                                 : 0
    property real dragFrac: -1                   // mouse drag on the bar, applied on release
    function fmt(ms) {
        var s = Math.max(0, Math.round(ms / 1000))
        var h = Math.floor(s / 3600), m = Math.floor((s % 3600) / 60), ss = s % 60
        return (h > 0 ? h + ":" + ("0" + m).slice(-2) : String(m)) + ":" + ("0" + ss).slice(-2)
    }

    // ---- remote, keys --------------------------------------------------------------------------------
    // Main.qml routes the phone remote and Home Assistant here (same verbs as PlayerScreen, plus "prev").
    function handleRemote(action, arg) {
        if (action === "playpause") { player.togglePlay(); player.wake() }
        else if (action === "seek") { player.jumpNow(arg ? parseInt(arg) : 0); player.wake() }
        else if (action === "vol") { vlc.changeVolume(arg ? parseInt(arg) : 0) }
        else if (action === "next") player.goNext()
        else if (action === "prev") player.goPrev(true)
    }
    // Трой's second batch (Main.qml voiceMedia → Haiku::mediaCommand): «что за песня», «запомни эту
    // песню», «сколько осталось» — what his card needs to draw the answer, {handled, ok, done, …}.
    function voiceExtra(cmd, ms, target, dir, rate, gen) {
        var r = { handled: true, ok: true, done: cmd }
        if (cmd === "song") {
            r.title = player.trackTitle
            r.artist = player.line2 !== player.trackTitle ? player.line2 : ""
            var c = player.coverHi !== "" ? player.coverHi : player.cover
            r.cover = c.indexOf("http") === 0 ? c : ""      // the card fetches it itself (UmpGlyph)
            return r
        }
        if (cmd === "save") {
            // A lone song is a card of its own; a track of an album or a playlist has no id of its own here,
            // so the collection goes into «Моё» — and the line says which.
            r.what = player.single ? "«" + player.trackTitle + "»"
                                   : player.kindLabel.toLowerCase() + " «" + player.collTitle + "»"
            if (Watchlist.has(player.sid)) r.already = true
            else Watchlist.toggle(player.sid, Catalog.title(player.sid))
            return r
        }
        if (cmd === "remain") {
            if (vlc.durationMs <= 0) { r.ok = false; r.ms = 0; return r }
            r.ms = Math.max(0, vlc.durationMs - vlc.positionMs)
            r.frac = vlc.positionMs / vlc.durationMs
            return r
        }
        if (cmd === "lyrics") {
            if (!player.canLyrics) {
                r.ok = false
                r.label = player.spoken ? "Для подкастов и аудиокниг текста нет" : "Тексты песен работают через шлюз"
                return r
            }
            r.on = player.toggleLyrics(dir || 0)
            return r
        }
        return { handled: false }                          // subtitles, the dub, the speed: the video player's
    }
    function isOkKey(k)   { return k === Qt.Key_Return || k === Qt.Key_Enter || k === Qt.Key_Select }
    function isBackKey(k) { return k === Qt.Key_Escape || k === Qt.Key_Back || k === Qt.Key_Backspace }
    function isNavKey(k)  { return k === Qt.Key_Up || k === Qt.Key_Down || k === Qt.Key_Left || k === Qt.Key_Right || player.isOkKey(k) }
    // The remote's own transport keys mean the same thing whatever is on screen.
    function mediaKey(k) {
        if (k === Qt.Key_MediaPlay || k === Qt.Key_Play) {
            if (!vlc.playing) player.togglePlay()   // resumes — or retries, or starts the list again
            return true
        }
        if (k === Qt.Key_MediaPause || k === Qt.Key_Pause)  { vlc.pause(); return true }
        if (k === Qt.Key_MediaTogglePlayPause)              { player.togglePlay(); return true }
        if (k === Qt.Key_MediaNext)                         { player.goNext(); return true }
        if (k === Qt.Key_MediaPrevious)                     { player.goPrev(false); return true }
        if (k === Qt.Key_AudioForward)                      { player.jumpNow(player.spoken ? 30000 : 10000); return true }
        if (k === Qt.Key_AudioRewind)                       { player.jumpNow(player.spoken ? -15000 : -10000); return true }
        if (k === Qt.Key_MediaStop || k === Qt.Key_Stop)    { player.back(); return true }
        return false
    }

    // ---- D-pad grid: one line per visual line of the screen (see tv-dpad-navigation-model) ----------
    readonly property var grid: {
        var top = [{ k: "back" }]
        if (Qt.platform.os !== "android") top.push({ k: "pip" })   // desktop only, like the video player
        var tr = [{ k: "prev" }]
        if (player.spoken) tr.push({ k: "rew" })
        tr.push({ k: "play" })
        if (player.spoken) tr.push({ k: "ff" })
        if (player.hasNext) tr.push({ k: "next" })
        if (player.canShuffle) tr.push({ k: "shuffle" })
        tr.push({ k: "repeat" })
        if (player.canLyrics) tr.push({ k: "lyrics" })
        if (player.canClip) tr.push({ k: "clip" })
        if (player.tracks.length > 1) tr.push({ k: "queue" })
        return [top, [{ k: "seek" }], tr]
    }
    readonly property bool errorShown: (vlc.status === "error" || player.deadEnd) && !player.opening && player.pendingJump === null
    readonly property bool dpadOwns: !player.queueOpen && !player.pip && !player.errorShown
    function cellAt(r, c) {
        var g = player.grid
        return (r >= 0 && r < g.length && c >= 0 && c < g[r].length) ? g[r][c] : null
    }
    function isFoc(k) {
        if (!player.dpadOwns || !player.uiVisible) return false
        var f = player.cellAt(dpad.r, dpad.c)
        return !!f && f.k === k
    }
    function findCell(k) {
        var g = player.grid
        for (var r = 0; r < g.length; r++)
            for (var c = 0; c < g[r].length; c++) if (g[r][c].k === k) return { r: r, c: c }
        return null
    }
    function focusOn(k) { var p = player.findCell(k); if (p) dpad.set(p.r, p.c) }
    // Remember WHICH control has the ring, not where it sits — «След.», «Перемешать» and «Очередь»
    // come and go with the track list.
    property string focK: "play"
    function rememberFocus() { var f = player.cellAt(dpad.r, dpad.c); if (f) player.focK = f.k }
    function reanchorFocus() {
        // The deferred call can land while the player is being torn down (music → clip, 19.10 21:49 and
        // 21:58: «findCell is not a function» in tv_debug.log): nothing to anchor then.
        if (typeof player.findCell !== "function") return
        var p = player.findCell(player.focK)
        if (p) { dpad.r = p.r; dpad.c = p.c } else player.focusOn("play")
    }
    onGridChanged: Qt.callLater(player.reanchorFocus)   // deferred: see PlayerScreen's note on the loop
    function activate(r, c) {
        var cell = player.cellAt(r, c)
        if (!cell) return
        var k = cell.k
        if (k === "back") player.back()
        else if (k === "pip") player.requestPip()
        else if (k === "seek" || k === "play") player.togglePlay()
        else if (k === "prev") player.goPrev(false)
        else if (k === "next") player.goNext()
        else if (k === "rew") player.jumpNow(-15000)
        else if (k === "ff") player.jumpNow(30000)
        else if (k === "shuffle") player.toggleShuffle()
        else if (k === "repeat") player.cycleRepeat()
        else if (k === "lyrics") player.toggleLyrics(0)
        else if (k === "queue") player.openQueue()
        else if (k === "clip") player.toClip()
    }
    Dpad {
        id: dpad
        rowsFn: (function () { return player.grid.map(function (row) { return row.length }) })
        active: player.dpadOwns
        onActivated: (r, c) => player.activate(r, c)
        onBack: player.back()
        onRChanged: player.rememberFocus()
        onCChanged: player.rememberFocus()
    }

    // ---- the queue ---------------------------------------------------------------------------------
    property bool queueOpen: false
    property int queueIdx: 0
    property string queueFilter: ""
    readonly property var visibleQueueTracks: {
        const q = queueFilter.trim().toLowerCase()
        return q ? tracks.filter(function(t) { return (t.title + " " + t.artist).toLowerCase().indexOf(q) >= 0 }) : tracks
    }
    function openQueue() {
        queueFilter = ""
        if (player.tracks.length === 0) return
        player.queueIdx = Math.max(0, player.trackIdx)
        player.queueOpen = true
        Qt.callLater(function () { qlist.positionViewAtIndex(player.queueIdx, ListView.Center) })
    }
    // Keep the ring in view as it walks the list (a 100-track playlist is ten screens long).
    onQueueIdxChanged: if (player.queueOpen) qlist.positionViewAtIndex(player.queueIdx, ListView.Contain)
    function hoverOn(k) { player.wake(); player.focusOn(k) }
    property int errIdx: 0                       // error screen focus: Повторить / Следующий / Назад
    readonly property var errButtons: player.hasNext ? ["retry", "next", "back"] : ["retry", "back"]

    Keys.onPressed: (e) => {
        if (player.queueOpen && !queueSearch.activeFocus && e.text && e.text.trim() && e.key !== Qt.Key_Return) {
            queueSearch.forceActiveFocus(); player.queueFilter += e.text; queueSearch.text = player.queueFilter; player.queueIdx = 0; e.accepted = true
        } else if (player.handleKey(e.key)) e.accepted = true
    }
    // Every key the screen understands, as one function: the remote, the keyboard and the verification
    // script (key=<name>) all go through it. Returns whether the key was used.
    function remoteKey(direction) {
        const keys = {back:Qt.Key_Back, ok:Qt.Key_Return, up:Qt.Key_Up, down:Qt.Key_Down, left:Qt.Key_Left, right:Qt.Key_Right}
        if (keys[direction] !== undefined) handleKey(keys[direction])
    }
    function handleKey(key) {
        var wasVisible = player.uiVisible
        player.wake()
        if (player.mediaKey(key)) return true
        // +/- is the app's own volume (as in PlayerScreen); the TV's volume keys stay the system's.
        if (key === Qt.Key_Plus || key === Qt.Key_Equal) { vlc.changeVolume(5); return true }
        if (key === Qt.Key_Minus) { vlc.changeVolume(-5); return true }
        if (player.errorShown) {
            var nb = player.errButtons.length
            if (key === Qt.Key_Left) { player.errIdx = Math.max(0, player.errIdx - 1); return true }
            else if (key === Qt.Key_Right) { player.errIdx = Math.min(nb - 1, player.errIdx + 1); return true }
            else if (player.isOkKey(key)) { player.errAct(player.errButtons[Math.min(player.errIdx, nb - 1)]); return true }
            else if (player.isBackKey(key)) { player.back(); return true }
            return false
        }
        if (player.queueOpen) {
            if (key === Qt.Key_Search || (key === Qt.Key_Up && player.queueIdx <= 0)) { queueSearch.forceActiveFocus(); Qt.inputMethod.show(); return true }
            var n = player.visibleQueueTracks.length
            if (key === Qt.Key_Down) { player.queueIdx = Math.min(n - 1, player.queueIdx + 1); return true }
            else if (key === Qt.Key_Up) { player.queueIdx = Math.max(0, player.queueIdx - 1); return true }
            else if (key === Qt.Key_PageDown) { player.queueIdx = Math.min(n - 1, player.queueIdx + 8); return true }
            else if (key === Qt.Key_PageUp) { player.queueIdx = Math.max(0, player.queueIdx - 8); return true }
            else if (player.isOkKey(key)) {
                if (player.visibleQueueTracks[player.queueIdx]) player.pickTrack(player.visibleQueueTracks[player.queueIdx].n)
                return true
            } else if (player.isBackKey(key) || key === Qt.Key_Left) { player.queueOpen = false; return true }
            else if (key === Qt.Key_Right) return true
            return false
        }
        if (player.scrubbing) {
            if (player.isOkKey(key))   { player.commitScrub(); return true }
            if (player.isBackKey(key)) { player.cancelScrub(); return true }
        }
        if (key === Qt.Key_L && player.canLyrics) { player.toggleLyrics(0); return true }
        if (player.lyricsOpen && !player.lyricsSynced && (key === Qt.Key_PageDown || key === Qt.Key_PageUp)) {
            var delta = (key === Qt.Key_PageDown ? 1 : -1) * Math.round(lyricsList.height * 0.65)
            lyricsList.contentY = Math.max(0, Math.min(Math.max(0, lyricsList.contentHeight - lyricsList.height), lyricsList.contentY + delta))
            return true
        }
        if (player.isBackKey(key)) {
            if (player.lyricsOpen) { player.lyricsOpen = false; return true }
            player.back(); return true
        }
        // While the controls have faded, the first press only brings them back.
        if (!wasVisible && player.isNavKey(key)) return true
        var cur = player.cellAt(dpad.r, dpad.c)
        if ((player.scrubbing || (cur && cur.k === "seek")) && (key === Qt.Key_Left || key === Qt.Key_Right)) {
            player.scrubBy(key === Qt.Key_Right ? player.seekStep : -player.seekStep)
            return true
        }
        // Down from the bar lands on ▶, the line's centre of gravity — not on its first button.
        if (cur && cur.k === "seek" && key === Qt.Key_Down) { player.focusOn("play"); return true }
        if (key === Qt.Key_Space) { player.togglePlay(); return true }
        return dpad.handle(key)
    }
    function errAct(what) {
        if (what === "retry") player.openStream()
        else if (what === "next") player.goNext()
        else player.back()
    }

    // ---- UMP_PLAY_SCRIPT (verification hook, main.cpp) -------------------------------------------
    // Opened straight into the player (UMP_SCREEN=player UMP_TITLE=… UMP_EPISODE=s:e) with no
    // UMP_PLAY_URL, the music player runs the same "T:action;T:action" script PlayerScreen runs for a
    // raw URL — T in ms after the first track starts sounding — through the very functions the remote
    // reaches, logging every step with the player's state. grab=<file> saves this screen as it is.
    property var _script: []
    property double _scriptT0: 0
    readonly property string _scriptSrc: (typeof initPlayScript !== "undefined" && typeof initScreen !== "undefined"
                                          && initScreen === "player"
                                          && (typeof initPlayUrl === "undefined" || initPlayUrl === ""))
                                         ? String(initPlayScript) : ""
    function scriptLog(s) { DebugRelay.mark("MSCRIPT " + s); console.log("MSCRIPT " + s) }
    function scriptState() {
        return player.sid + " e" + player.trackNo + " «" + player.trackTitle + "» " + vlc.positionMs + "/" + vlc.durationMs
               + " " + vlc.status + (vlc.playing ? " playing" : " paused") + " eng=" + vlc.engineName
               + " next=" + (player.nextTarget !== null ? player.nextTarget.e : "-")
               + " pre=" + (player.pre !== null ? (player.pre.e + (player.pre.done ? ":done" : ":pending")) : "-")
               + " radio=" + (player.radioTarget !== null ? player.radioTarget.e + "/" + player.radioRows.length : (player.radioId !== "" ? "asked" : "-"))
               + " ui=" + player.uiVisible + " foc=" + player.focK + (player.queueOpen ? " queue@" + player.queueIdx : "")
    }
    function startScript() {
        if (player._scriptT0 > 0 || player._scriptSrc === "") return
        var steps = [], parts = player._scriptSrc.split(";")
        for (var i = 0; i < parts.length; i++) {
            var c = parts[i].indexOf(":")
            if (c <= 0) continue
            var t = parseInt(parts[i].substring(0, c))
            if (!isNaN(t)) steps.push({ t: t, a: parts[i].substring(c + 1).trim() })
        }
        steps.sort(function (x, y) { return x.t - y.t })
        player._script = steps
        player._scriptT0 = Date.now()
        player.scriptLog("start, " + steps.length + " steps")
    }
    readonly property var _keyNames: ({ up: Qt.Key_Up, down: Qt.Key_Down, left: Qt.Key_Left, right: Qt.Key_Right,
                                        ok: Qt.Key_Select, back: Qt.Key_Back, space: Qt.Key_Space,
                                        next: Qt.Key_MediaNext, prev: Qt.Key_MediaPrevious,
                                        playpause: Qt.Key_MediaTogglePlayPause })
    function runScriptAction(a) {
        var eq = a.indexOf("="), name = eq > 0 ? a.substring(0, eq) : a, arg = eq > 0 ? a.substring(eq + 1) : ""
        player.scriptLog(a + " | " + player.scriptState())
        if (name === "next") player.goNext()
        else if (name === "prev") player.goPrev(false)
        else if (name === "prevtrack") player.goPrev(true)
        else if (name === "toggle") player.togglePlay()
        else if (name === "seek") vlc.seek(parseInt(arg))
        else if (name === "end") vlc.seek(Math.max(0, vlc.durationMs - (parseInt(arg) || 4000)))   // run into the end
        else if (name === "queue") player.openQueue()
        else if (name === "lyrics") player.toggleLyrics(0)
        else if (name === "shuffle") player.toggleShuffle()
        else if (name === "repeat") player.cycleRepeat()
        else if (name === "hide") player.uiVisible = false
        else if (name === "pip") player.requestPip()
        else if (name === "key") { var k = player._keyNames[arg]; if (k !== undefined) player.handleKey(k) }
        else if (name === "grab") player.grabToImage(function (r) { r.saveToFile(arg); player.scriptLog("grabbed " + arg) })
        else if (name === "quit") Qt.quit()
    }
    Timer {
        interval: 100; repeat: true
        running: player._scriptT0 > 0 && player._script.length > 0
        onTriggered: {
            var el = Date.now() - player._scriptT0, rest = player._script
            while (rest.length > 0 && rest[0].t <= el) player.runScriptAction(rest.shift().a)
            player._script = rest   // reassigned: an in-place shift() does not notify `running`
        }
    }

    // ---- chrome: fades after a while of listening, back on any input ---------------------------------
    property bool uiVisible: true
    function wake() { if (player.pip) return; player.uiVisible = true; idleTimer.restart() }
    Timer {
        id: idleTimer
        interval: 9000
        onTriggered: if (vlc.playing && !player.queueOpen && !player.scrubbing && !player.errorShown) player.uiVisible = false
    }
    // Busy: resolving, waiting for the next track to be confirmed, or opened but not sounding yet.
    // Shown only past a short grace, so a prefetched track switches without a flicker.
    readonly property bool busy: (player.opening || player.pendingJump !== null || (!player.started && !player.finished
                                  && vlc.status !== "error" && vlc.status !== "ended")) && !player.pip
    property bool busyShown: false
    onBusyChanged: { if (busy) busyTimer.restart(); else { busyTimer.stop(); player.busyShown = false } }
    Timer { id: busyTimer; interval: 450; onTriggered: player.busyShown = player.busy }

    property string toastText: ""
    function toast(s) { player.toastText = s; toastTimer.restart() }
    Timer { id: toastTimer; interval: 2200; onTriggered: player.toastText = "" }
    property bool volShown: false
    Timer { id: volTimer; interval: 1300; onTriggered: player.volShown = false }

    // ---- the engine ----------------------------------------------------------------------------------
    // The same item the video player uses; there is no picture to show, so it is not drawn — and this
    // screen is opaque, so on the TV nothing of the video layer below the window can show through.
    VlcVideoItem {
        id: vlc
        actionStartedAt: Number(player.entry.continueStartMs || 0)
        width: 2; height: 2
        visible: false
        // Sound only: on the TV, ExoPlayer took "no video track" for a failure and handed every song to
        // libVLC ~5 s in (a restart of the sound each track, and libVLC's slow stop froze the UI ~3.4 s
        // when the player closed). audioOnly makes the first sound count as the first frame.
        audioOnly: true
        onDurationMsChanged: player.publishNowPlaying()
        onInterrupted: player.saveProgress(true)    // the app went to the background mid-song
        onVolumeChanged: if (player.started) { player.volShown = true; volTimer.restart() }
    }
    Connections {
        target: vlc
        function onDurationMsChanged() {
            if (player.lyricsOpen && player.lyricsStatus === "empty" && !player._lyricsDurRetried && vlc.durationMs > 0) {
                player._lyricsDurRetried = true
                player.loadLyrics(true)
            }
            if (player.resumed || vlc.durationMs <= 0) return
            player.resumed = true
            var d = vlc.durationMs, r = player.resumeMs
            if (r > 3000 && r < d - 3000 && !(player.spoken && ProgressStore.watchedAt(r, d, -1))) vlc.seek(r)
        }
        function onPositionMsChanged() {
            if (!player.started && vlc.positionMs > 0 && !player.opening) {
                player.started = true
                player.startScript()   // UMP_PLAY_SCRIPT's clock (no-op otherwise)
            }
            // As soon as this one sounds, resolve what plays next (yt-dlp is slow; the switch then isn't). Was
            // 6 s in: «Далее» pressed in those first seconds — the owner skimming a radio — found no link and
            // waited a whole yt-dlp run, 3–5 s a track (tv_debug.log 20.10, HA 5302f16c). The run is the one
            // that track needs anyway; a skip to it while in flight takes over its answer (enterTrack). Not
            // past a run of unplayable tracks (skipUnplayable): the end of this one finds out in one open instead.
            if (vlc.positionMs >= 1000 && !player.opening && player._skips < 5) {
                if (player.nextTarget !== null) player.prefetch(player.nextTarget)
                else if (player.radioTarget !== null) player.prefetch(player.radioTarget)   // its radio's first track
            }
        }
        function onStatusChanged() {
            if (vlc.status === "paused") player.wake()   // a pause from the TV's media session or a voice
            if (player.opening) return               // the previous track's news while the next resolves
            var st = vlc.status
            if ((st !== "ended" && st !== "error") || vlc.source === "") return
            if (!player.started) {
                // Seen on the desktop with both engines: the CDN refused one open of a link that played
                // fine a minute later — libVLC 4 reports it as "ended", libVLC 3 as "error". One quiet
                // retry with a freshly resolved link before the error screen.
                if (player._deadRetries < 1) {
                    player._deadRetries++
                    console.log("Music: s" + player.season + "e" + player.trackNo, st, "before playing — retrying once")
                    player.openStream()
                    return
                }
                if (st === "error") return               // the engine's own error: the screen shows it
                player.deadEnd = true
                DebugRelay.mark("music: s" + player.season + "e" + player.trackNo + " ended without playing")
                console.log("Music: s" + player.season + "e" + player.trackNo, "ended without playing — error screen")
                return
            }
            if (st === "ended") player.trackEnded()
        }
        function onPlayingChanged() {
            if (vlc.playing) idleTimer.restart()
            else {
                // A pause brings the controls back; the gap between two tracks (ended → the next one
                // opening) must not, or every new song would light the ambient screen up again.
                if (vlc.status === "paused") player.wake()
                if (player.ready) player.saveProgress(true)
            }
            player.pushNowPlaying()
        }
    }

    Component.onCompleted: {
        vlc.setKeepScreenOn(true)          // before play(), as in PlayerScreen
        vlc.audioDelayMs = 0               // the A/V sync offset means nothing without a picture
        // The TV's engine gets ready while the first track resolves (~3 s), not on its open: the first
        // song after an app start took 1.9 s from link to sound, the next ones 0.5-0.9 s (docs/24).
        vlc.warmUp()
        player.ready = true
        player.enterTrack()
        player.focusOn("play")
        player.wake()
    }
    Component.onDestruction: {
        player.saveQueueState()
        DebugRelay.mark("music player closing")
        var t0 = Date.now()
        player.saveProgress(true)
        if (!player.noSave) RemoteRelay.pushState({})
        vlc.stop()
        vlc.setKeepScreenOn(false)
        // How long the close held the UI (tv_debug.log): ExoPlayer's stop is a fraction of a second,
        // libVLC 3's synchronous one took ~2 s on the TV.
        DebugRelay.mark("music player closed in " + (Date.now() - t0) + " ms (engine " + vlc.engineName + ")")
        console.log("Music: player closed in", Date.now() - t0, "ms, engine", vlc.engineName)
    }

    // =================================================================================================
    //  Full screen
    // =================================================================================================
    Item {
        id: full
        anchors.fill: parent
        visible: !player.pip
        clip: true      // the drifting backdrop is drawn larger than the stage: not past it on a wider window

        // ---- the backdrop: the cover's own colours ----
        // Flattened into one small texture (the owner, 19.10.2026: «интерфейс музыкального плеера лагает» —
        // the ring lagged behind the D-pad here and nowhere else). Drawn as it was, every frame of a focus
        // animation blended the screen four times over plus a 2500 px rotated picture, at the TV's 2× surface;
        // now that is one textured quad, and the layer itself is re-rendered only when the drift moves (4 Hz)
        // or the cover changes — at 640×360, which costs nothing. Everything in it is a soft blur anyway.
        Item {
            id: backdrop
            anchors.fill: parent
            layer.enabled: true
            layer.textureSize: Qt.size(640, 360)
            layer.smooth: true
            Rectangle {
                anchors.fill: parent
                gradient: Gradient {
                    GradientStop { position: 0.0; color: player.g0 }
                    GradientStop { position: 1.0; color: player.g1 }
                }
            }
            // Decoded at 28×28 on purpose: stretched over the screen, the GPU's bilinear filter turns it
            // into a soft blur of the artwork's colours — no shader, one textured quad. It drifts with the
            // song's own clock, so it moves only while music plays and only on the 4 Hz position ticks the
            // screen redraws for anyway (no animation keeping the TV's GPU awake).
            Image {
                id: ambient
                anchors.centerIn: parent
                width: Math.max(parent.width, parent.height) * 1.3
                height: width
                source: player.cover
                sourceSize: Qt.size(28, 28)
                fillMode: Image.PreserveAspectCrop
                smooth: true
                asynchronous: true
                rotation: Math.sin(vlc.positionMs / 11000) * 4
                scale: 1.06 + 0.05 * Math.sin(vlc.positionMs / 17000)
                opacity: status === Image.Ready ? 1 : 0
                Behavior on opacity { NumberAnimation { duration: 700 } }
            }
            // Darkening, so the type reads on any cover: heavier at the top and bottom edges…
            Rectangle {
                anchors.fill: parent
                gradient: Gradient {
                    GradientStop { position: 0.0;  color: Qt.rgba(0.031, 0.035, 0.055, 0.80) }
                    GradientStop { position: 0.30; color: Qt.rgba(0.031, 0.035, 0.055, 0.56) }
                    GradientStop { position: 0.70; color: Qt.rgba(0.031, 0.035, 0.055, 0.60) }
                    GradientStop { position: 1.0;  color: Qt.rgba(0.031, 0.035, 0.055, 0.92) }
                }
            }
            // …and a little under the text column on the right.
            Rectangle {
                anchors.fill: parent
                gradient: Gradient {
                    orientation: Gradient.Horizontal
                    GradientStop { position: 0.0;  color: Qt.rgba(0.031, 0.035, 0.055, 0.30) }
                    GradientStop { position: 0.42; color: Qt.rgba(0.031, 0.035, 0.055, 0.0) }
                    GradientStop { position: 1.0;  color: Qt.rgba(0.031, 0.035, 0.055, 0.42) }
                }
            }
            // The film grain, inside the layer (perf-audit-2026-11-03 P10): drawn over the stage on its own it
            // was one more full-screen blend on every frame the screen redraws (each focus move, the 4 Hz
            // position ticks); here it is re-rendered only with the layer. Laid out at the layer's 640×360
            // and scaled up to cover it, so one grain pixel is one texel — at the stage's 1920×1080 the 3×3
            // pixels of each texel would average the grain away; it reaches the panel as a slightly softer,
            // coarser grain at the same 5 %.
            Image {
                readonly property real k: backdrop.width > 0 ? backdrop.width / backdrop.layer.textureSize.width : 1
                width: backdrop.width / k; height: backdrop.height / k
                scale: k; transformOrigin: Item.TopLeft
                source: "qrc:/assets/noise.png"; fillMode: Image.Tile; opacity: 0.05
            }
        }

        // Mouse: movement wakes the chrome. NoButton — it never takes a click from the controls above it.
        MouseArea {
            anchors.fill: parent
            hoverEnabled: true
            acceptedButtons: Qt.NoButton
            cursorShape: player.uiVisible ? Qt.ArrowCursor : Qt.BlankCursor
            onPositionChanged: player.wake()
        }

        // ---- top bar ----
        Item {
            id: topBar
            x: 56; y: 34
            width: parent.width - 112; height: 60
            opacity: player.uiVisible ? 1 : 0
            visible: opacity > 0
            Behavior on opacity { NumberAnimation { duration: 280 } }
            Row {
                spacing: 18
                anchors.verticalCenter: parent.verticalCenter
                RoundBtn {
                    icon: "arrowLeft"; size: 56; iconScale: 0.43
                    focused: player.isFoc("back")
                    onHovered: player.hoverOn("back")
                    onClicked: player.back()
                }
                Column {
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 2
                    Text {
                        text: "СЕЙЧАС ИГРАЕТ"
                        color: Theme.text3; font.family: Theme.font; font.weight: 800; font.pixelSize: 13
                        font.letterSpacing: 1.6
                    }
                    Text {
                        width: Math.min(implicitWidth, 980)
                        text: player.collTitle
                        color: Theme.text1; font.family: Theme.font; font.weight: 700; font.pixelSize: 20
                        elide: Text.ElideRight
                    }
                }
            }
            Row {
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                spacing: 12
                RoundBtn {
                    visible: Qt.platform.os !== "android"
                    anchors.verticalCenter: parent.verticalCenter
                    icon: "pip"; size: 48; iconScale: 0.44
                    focused: player.isFoc("pip")
                    onHovered: player.hoverOn("pip")
                    onClicked: player.requestPip()
                }
                Rectangle {
                    anchors.verticalCenter: parent.verticalCenter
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
                            text: player.sourceName
                            color: Theme.text1; font.family: Theme.font; font.weight: 700; font.pixelSize: 15
                        }
                    }
                }
            }
        }

        // ---- the cover ----
        Item {
            id: coverBox
            readonly property int r: player.lyricsOpen ? 22 : 28
            width: player.lyricsOpen ? 390 : 620
            height: width
            x: player.lyricsOpen ? 76 : 150
            y: player.lyricsOpen ? 128 : Math.round((parent.height - height) / 2) + 18
            // Soft shadow from stacked translucent rounded rects (no blur effect in the build) — rendered once
            // into a half-size texture: eight 700 px blends on every frame were part of the D-pad lag.
            Item {
                anchors.centerIn: parent
                anchors.verticalCenterOffset: 22
                width: coverBox.width + 8 * 12
                height: width
                layer.enabled: true
                layer.textureSize: Qt.size(width / 2, height / 2)
                layer.smooth: true
                Repeater {
                    model: 8
                    delegate: Rectangle {
                        required property int index
                        anchors.centerIn: parent
                        width: coverBox.width + (index + 1) * 12
                        height: width
                        radius: coverBox.r + (index + 1) * 6
                        color: Qt.rgba(0, 0, 0, 0.065)
                    }
                }
            }
            // Placeholder: while the artwork loads, or when the collection has none.
            Rectangle {
                anchors.fill: parent
                radius: coverBox.r
                visible: coverImg.status !== Image.Ready
                gradient: Gradient {
                    GradientStop { position: 0.0; color: Qt.lighter(player.g0, 1.25) }
                    GradientStop { position: 1.0; color: player.g1 }
                }
                Glyph { anchors.centerIn: parent; name: "music"; size: 170; stroke: 1.4; color: Qt.rgba(1, 1, 1, 0.42) }
            }
            // The artwork, twice. The rounded copy is a Shape filled with the picture (fillItem); the
            // plain one underneath is inset by a third of the radius, so it stays hidden behind the
            // rounded corners when the Shape draws — and is the square fallback if a GPU path cannot
            // texture-fill a Shape (the Shape is transparent then, never a blank card).
            Image {
                id: coverImg
                anchors.fill: parent
                anchors.margins: Math.ceil(coverBox.r * 0.31)
                source: player.coverHi
                sourceSize: Qt.size(720, 720)
                fillMode: Image.PreserveAspectCrop
                asynchronous: true
                smooth: true
                mipmap: true
                onStatusChanged: if (status === Image.Error && player.coverHi !== player.cover) player.coverHiFailed = true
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
            MouseArea {
                anchors.fill: parent
                cursorShape: Qt.PointingHandCursor
                onClicked: { player.wake(); player.togglePlay() }
            }
        }

        // ---- the track, the progress, the transport ----
        Column {
            id: info
            x: player.lyricsOpen ? 76 : (coverBox.x + coverBox.width + 104)
            width: player.lyricsOpen ? 520 : (parent.width - x - 150)
            y: player.lyricsOpen ? (coverBox.y + coverBox.height + 26)
                                 : Math.round(coverBox.y + (coverBox.height - height) / 2)
            spacing: 0

            Row {
                visible: !player.lyricsOpen
                spacing: 14
                Rectangle {
                    height: 32; width: kindTxt.implicitWidth + 26; radius: 16
                    color: Theme.alpha(Theme.accent, 0.16)
                    border.color: Theme.alpha(Theme.accent, 0.45)
                    Text {
                        id: kindTxt
                        anchors.centerIn: parent
                        text: player.kindLabel.toUpperCase()
                        color: Theme.accent; font.family: Theme.font; font.weight: 800; font.pixelSize: 14
                        font.letterSpacing: 1.4
                    }
                }
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: player.positionLabel
                    color: Theme.text3; font.family: Theme.font; font.weight: 600; font.pixelSize: 18
                }
            }
            Item { width: 1; height: player.lyricsOpen ? 0 : 24 }
            Text {
                width: parent.width
                text: player.trackTitle
                color: "#ffffff"
                font.family: Theme.font; font.weight: 800; font.pixelSize: player.lyricsOpen ? 34 : 62
                // Manrope's own line box is ~1.37 em — far too airy for a two-line headline.
                lineHeightMode: Text.FixedHeight
                lineHeight: player.lyricsOpen ? 40 : 70
                wrapMode: Text.Wrap
                maximumLineCount: 2
                elide: Text.ElideRight
            }
            Item { width: 1; height: player.lyricsOpen ? 8 : 14 }
            Text {
                width: parent.width
                visible: text !== ""
                text: player.line2
                color: Theme.text2; font.family: Theme.font; font.weight: 600; font.pixelSize: player.lyricsOpen ? 21 : 30
                elide: Text.ElideRight
            }
            Item { width: 1; height: (!player.lyricsOpen && player.line3 !== "") ? 8 : 0 }
            Text {
                width: parent.width
                visible: !player.lyricsOpen && text !== ""
                text: player.line3
                color: Theme.text3; font.family: Theme.font; font.weight: 500; font.pixelSize: 21
                elide: Text.ElideRight
            }
            Item { width: 1; height: player.lyricsOpen ? 24 : 58 }

            // progress: focusable as its own line; ←/→ propose a position, OK applies it
            Item {
                id: seekBar
                width: parent.width
                height: 34
                readonly property bool foc: player.isFoc("seek")
                readonly property bool hot: foc || player.scrubbing || player.dragFrac >= 0
                Rectangle {
                    id: barTrack
                    anchors.verticalCenter: parent.verticalCenter
                    width: parent.width
                    height: seekBar.hot ? 12 : 8
                    radius: height / 2
                    color: seekBar.hot ? Qt.rgba(1, 1, 1, 0.30) : Qt.rgba(1, 1, 1, 0.18)
                    Behavior on height { NumberAnimation { duration: 140 } }
                    Rectangle {
                        width: Math.max(parent.height, parent.width * player.frac)
                        height: parent.height; radius: parent.radius
                        color: Theme.accent
                        visible: player.frac > 0
                    }
                    // where playback really is while a jump is only proposed
                    Rectangle {
                        visible: player.scrubbing && vlc.durationMs > 0
                        width: 3; height: parent.height; radius: 2; color: Qt.rgba(1, 1, 1, 0.85)
                        x: Math.max(0, barTrack.width * (vlc.positionMs / Math.max(1, vlc.durationMs)) - 1.5)
                    }
                }
                Rectangle {
                    id: knob
                    width: seekBar.hot ? 30 : 20
                    height: width; radius: width / 2
                    color: "#ffffff"
                    anchors.verticalCenter: parent.verticalCenter
                    x: barTrack.width * player.frac - width / 2
                    border.color: seekBar.hot ? Theme.accent : Theme.alpha(Theme.accent, 0.5)
                    border.width: seekBar.hot ? 5 : 4
                    visible: vlc.durationMs > 0
                    Behavior on width { NumberAnimation { duration: 140 } }
                }
                // the proposal, riding above the knob
                Rectangle {
                    visible: player.scrubbing
                    height: 34; radius: 17
                    width: deltaTxt.implicitWidth + 28
                    y: -44
                    x: Math.max(0, Math.min(barTrack.width - width, knob.x + knob.width / 2 - width / 2))
                    color: Qt.rgba(0.03, 0.035, 0.055, 0.9)
                    border.color: Theme.alpha(Theme.accent, 0.65); border.width: 2
                    Text {
                        id: deltaTxt
                        anchors.centerIn: parent
                        text: player.fmt(player.scrubMs) + "   ОК — перейти"
                        color: Theme.text1; font.family: Theme.font; font.weight: 700; font.pixelSize: 15
                    }
                }
                MouseArea {
                    anchors.fill: parent
                    anchors.topMargin: -10; anchors.bottomMargin: -10
                    cursorShape: Qt.PointingHandCursor
                    hoverEnabled: true
                    onEntered: player.hoverOn("seek")
                    function fracAt(x) { return Math.max(0, Math.min(1, x / width)) }
                    onPressed: (m) => { player.cancelScrub(); player.dragFrac = fracAt(m.x) }
                    onPositionChanged: (m) => { if (pressed) player.dragFrac = fracAt(m.x) }
                    onReleased: (m) => { var f = fracAt(m.x); player.dragFrac = -1; vlc.seekFraction(f) }
                    onCanceled: player.dragFrac = -1
                }
            }
            Item { width: 1; height: 8 }
            Item {
                width: parent.width; height: 26
                Text {
                    text: player.fmt(player.scrubbing ? player.scrubMs
                                     : player.dragFrac >= 0 ? player.dragFrac * vlc.durationMs : vlc.positionMs)
                    color: (player.scrubbing || player.dragFrac >= 0) ? Theme.accent : Theme.text2
                    font.family: Theme.font; font.weight: 700; font.pixelSize: 20
                    font.features: { "tnum": 1 }
                }
                Text {
                    anchors.right: parent.right
                    text: vlc.durationMs > 0 ? player.fmt(vlc.durationMs) : "—:—"
                    color: Theme.text3; font.family: Theme.font; font.weight: 700; font.pixelSize: 20
                    font.features: { "tnum": 1 }
                }
            }
            Item { width: 1; height: player.lyricsOpen ? 18 : 34 }

            // transport. Faded, never hidden: a Column keeps no room for an invisible child, so hiding
            // it re-centred the whole column — title and bar jumped every time the chrome faded.
            Item {
                width: parent.width
                height: player.lyricsOpen ? 86 : 112
                opacity: player.uiVisible ? 1 : 0
                Behavior on opacity { NumberAnimation { duration: 280 } }
                Row {
                    id: transport
                    anchors.left: parent.left
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: player.lyricsOpen ? 10 : 18
                    RoundBtn {
                        anchors.verticalCenter: parent.verticalCenter
                        icon: "trackPrev"; size: player.lyricsOpen ? 56 : 76; iconScale: 0.36
                        focused: player.isFoc("prev")
                        onHovered: player.hoverOn("prev")
                        onClicked: { player.focusOn("prev"); player.goPrev(false) }
                    }
                    RoundBtn {
                        visible: player.spoken
                        anchors.verticalCenter: parent.verticalCenter
                        icon: "rewind10"; size: 66; iconScale: 0.40
                        focused: player.isFoc("rew")
                        onHovered: player.hoverOn("rew")
                        onClicked: { player.focusOn("rew"); player.jumpNow(-15000) }
                    }
                    Item {
                        id: playBtn
                        anchors.verticalCenter: parent.verticalCenter
                        width: player.lyricsOpen ? 74 : 106; height: width
                        readonly property bool foc: player.isFoc("play")
                        scale: foc ? 1.07 : 1.0
                        Behavior on scale { NumberAnimation { duration: 160; easing.type: Easing.OutCubic } }
                        // Focus is the white ring OUTSIDE the disc; the accent disc itself is "the" button.
                        Rectangle {
                            anchors.centerIn: parent
                            width: parent.width + 14; height: width; radius: width / 2
                            color: "transparent"
                            border.color: "#ffffff"; border.width: 3
                            visible: playBtn.foc
                        }
                        Rectangle { anchors.fill: parent; radius: width / 2; color: Theme.accent }
                        Glyph {
                            visible: !player.busyShown
                            anchors.centerIn: parent
                            anchors.horizontalCenterOffset: vlc.playing ? 0 : 2
                            name: vlc.playing ? "pause" : "play"
                            size: player.lyricsOpen ? 30 : 44
                            color: Theme.accentInk
                        }
                        Shape {
                            id: spinner
                            visible: player.busyShown
                            anchors.centerIn: parent
                            width: player.lyricsOpen ? 38 : 52; height: width
                            preferredRendererType: Shape.CurveRenderer
                            ShapePath {
                                strokeColor: Theme.accentInk; strokeWidth: 5; fillColor: "transparent"
                                capStyle: ShapePath.RoundCap
                                PathAngleArc { centerX: spinner.width / 2; centerY: spinner.height / 2; radiusX: spinner.width * 0.4; radiusY: spinner.height * 0.4; startAngle: -90; sweepAngle: 250 }
                            }
                            RotationAnimator on rotation {
                                from: 0; to: 360; duration: 900; loops: Animation.Infinite
                                running: spinner.visible
                            }
                        }
                        MouseArea {
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onEntered: player.hoverOn("play")
                            onClicked: { player.focusOn("play"); player.togglePlay() }
                        }
                    }
                    RoundBtn {
                        visible: player.spoken
                        anchors.verticalCenter: parent.verticalCenter
                        icon: "forward10"; size: 66; iconScale: 0.40
                        focused: player.isFoc("ff")
                        onHovered: player.hoverOn("ff")
                        onClicked: { player.focusOn("ff"); player.jumpNow(30000) }
                    }
                    RoundBtn {
                        anchors.verticalCenter: parent.verticalCenter
                        icon: "trackNext"; size: player.lyricsOpen ? 56 : 76; iconScale: 0.36
                        dim: !player.hasNext
                        focused: player.isFoc("next")
                        onHovered: if (player.hasNext) player.hoverOn("next")
                        onClicked: if (player.hasNext) { player.focusOn("next"); player.goNext() }
                    }
                }
                Row {
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: player.lyricsOpen ? 8 : 10
                    ToggleBtn {
                        visible: player.canShuffle
                        anchors.verticalCenter: parent.verticalCenter
                        btnSize: player.lyricsOpen ? 50 : 60
                        icon: "shuffle"
                        active: player.shuffle
                        focused: player.isFoc("shuffle")
                        onHovered: player.hoverOn("shuffle")
                        onClicked: { player.focusOn("shuffle"); player.toggleShuffle() }
                    }
                    ToggleBtn {
                        anchors.verticalCenter: parent.verticalCenter
                        btnSize: player.lyricsOpen ? 50 : 60
                        icon: player.repeatMode === "one" ? "repeatOne" : "repeat"
                        badge: player.repeatMode === "one" ? "1" : ""
                        active: player.repeatMode !== "off"
                        focused: player.isFoc("repeat")
                        onHovered: player.hoverOn("repeat")
                        onClicked: { player.focusOn("repeat"); player.cycleRepeat() }
                    }
                    ToggleBtn {
                        visible: player.canLyrics
                        anchors.verticalCenter: parent.verticalCenter
                        btnSize: player.lyricsOpen ? 50 : 60
                        icon: "lyrics"
                        active: player.lyricsOpen
                        focused: player.isFoc("lyrics")
                        onHovered: player.hoverOn("lyrics")
                        onClicked: { player.focusOn("lyrics"); player.toggleLyrics(0) }
                    }
                    PillBtn {
                        visible: player.canClip
                        anchors.verticalCenter: parent.verticalCenter
                        compact: player.lyricsOpen
                        icon: "video"
                        label: "Клип"
                        sub: player.swapping ? "Ищем…" : "Видео"
                        focused: player.isFoc("clip")
                        onHovered: player.hoverOn("clip")
                        onClicked: { player.focusOn("clip"); player.toClip() }
                    }
                    PillBtn {
                        visible: player.tracks.length > 1
                        anchors.verticalCenter: parent.verticalCenter
                        compact: player.lyricsOpen
                        icon: "listMusic"
                        label: "Очередь"
                        sub: player.tracks.length + " " + player.tracksWord(player.tracks.length)
                        active: player.queueOpen
                        focused: player.isFoc("queue")
                        onHovered: player.hoverOn("queue")
                        onClicked: { player.focusOn("queue"); player.openQueue() }
                    }
                }
            }
            Item { width: 1; height: player.lyricsOpen ? 16 : 30 }
            // what comes next, or that the list is over
            Row {
                spacing: 14
                height: 28
                opacity: (player.uiVisible && (player.upNext !== "" || player.finished)) ? 1 : 0
                Behavior on opacity { NumberAnimation { duration: 280 } }
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: player.finished ? (player.about.kind === "radio" ? "РАДИО ЗАКОНЧИЛОСЬ"
                                             : player.about.kind === "playlist" ? "ПЛЕЙЛИСТ ЗАКОНЧИЛСЯ"
                                             : player.single ? "ТРЕК ЗАКОНЧИЛСЯ" : "АЛЬБОМ ЗАКОНЧИЛСЯ")
                                          : "ДАЛЕЕ"
                    color: Theme.accent; font.family: Theme.font; font.weight: 800; font.pixelSize: 14
                    font.letterSpacing: 1.4
                }
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    width: Math.min(implicitWidth, info.width - 180)
                    text: player.finished ? "▶ — слушать сначала" : player.upNext
                    color: Theme.text2; font.family: Theme.font; font.weight: 600; font.pixelSize: 19
                    elide: Text.ElideRight
                }
            }
        }

        // ---- toast + volume ----
        Rectangle {
            visible: player.toastText !== ""
            anchors.horizontalCenter: parent.horizontalCenter
            y: 118
            height: 50; width: toastTxt.implicitWidth + 44; radius: 25
            color: Qt.rgba(0.03, 0.035, 0.055, 0.9)
            border.color: Qt.rgba(1, 1, 1, 0.14)
            Text {
                id: toastTxt
                anchors.centerIn: parent
                text: player.toastText
                color: Theme.text1; font.family: Theme.font; font.weight: 700; font.pixelSize: 17
            }
        }
        Rectangle {
            visible: player.volShown
            anchors.horizontalCenter: parent.horizontalCenter
            y: player.toastText !== "" ? 182 : 118
            width: 300; height: 54; radius: 27
            color: Qt.rgba(0.03, 0.035, 0.055, 0.9)
            border.color: Qt.rgba(1, 1, 1, 0.14)
            Row {
                anchors.centerIn: parent
                spacing: 14
                Glyph { name: "volume"; size: 22; color: Theme.text1; anchors.verticalCenter: parent.verticalCenter }
                Rectangle {
                    width: 170; height: 8; radius: 4
                    anchors.verticalCenter: parent.verticalCenter
                    color: Qt.rgba(1, 1, 1, 0.18)
                    Rectangle {
                        width: parent.width * Math.min(1, vlc.volume / 100); height: parent.height; radius: 4
                        color: vlc.volume > 100 ? Theme.error : Theme.accent
                    }
                }
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    width: 46
                    text: vlc.volume + "%"
                    color: Theme.text1; font.family: Theme.font; font.weight: 700; font.pixelSize: 16
                }
            }
        }

        // While the chrome has faded, a click only brings it back.
        MouseArea {
            anchors.fill: parent
            visible: !player.uiVisible
            onClicked: player.wake()
        }

        // ---- synchronized karaoke lyrics panel (Apple Music Sing-style right pane) ----
        Item {
            id: lyricsPanel
            x: 652
            y: 112
            width: parent.width - x - 76
            height: parent.height - y - 52
            opacity: player.lyricsOpen ? 1 : 0
            visible: opacity > 0.01
            Behavior on opacity { NumberAnimation { duration: Theme.motionMs(240) } }

            // Subtle header pill (fades in ambient mode so only the glowing lyrics stay on screen).
            Row {
                id: lyricsHead
                spacing: 12
                opacity: player.uiVisible ? 1 : 0
                Behavior on opacity { NumberAnimation { duration: Theme.motionMs(260) } }
                Rectangle {
                    height: 30; width: lyricsBadgeTxt.implicitWidth + 24; radius: 15
                    color: player.lyricsSynced ? Theme.alpha(Theme.accent, 0.18) : Qt.rgba(1, 1, 1, 0.08)
                    border.color: player.lyricsSynced ? Theme.alpha(Theme.accent, 0.45) : Qt.rgba(1, 1, 1, 0.14)
                    Text {
                        id: lyricsBadgeTxt
                        anchors.centerIn: parent
                        text: player.lyricsSynced ? "КАРАОКЕ · СИНХРОННЫЙ ТЕКСТ" : "ТЕКСТ ПЕСНИ"
                        color: player.lyricsSynced ? Theme.accent : Theme.text2
                        font.family: Theme.font; font.weight: 800; font.pixelSize: 13
                        font.letterSpacing: 1.3
                    }
                }
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    visible: player.lyricsStatus === "ready" && player.lyricsSynced && Qt.platform.os !== "android"
                    text: "Клик по строке — перейти"
                    color: Theme.text3; font.family: Theme.font; font.weight: 600; font.pixelSize: 14
                }
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    visible: player.lyricsStatus === "ready" && !player.lyricsSynced
                    text: "PgUp / PgDn — прокрутка"
                    color: Theme.text3; font.family: Theme.font; font.weight: 600; font.pixelSize: 14
                }
            }

            // Loading / instrumental / empty / error placeholder states.
            Column {
                anchors.centerIn: parent
                spacing: 16
                visible: player.lyricsStatus !== "ready"
                Glyph {
                    anchors.horizontalCenter: parent.horizontalCenter
                    name: player.lyricsStatus === "error" ? "alert" : "lyrics"
                    size: 64
                    color: player.lyricsStatus === "error" ? Theme.error : Theme.alpha("#ffffff", 0.35)
                }
                Text {
                    anchors.horizontalCenter: parent.horizontalCenter
                    text: player.lyricsStatus === "loading" ? "Ищем текст песни…"
                        : player.lyricsStatus === "instrumental" ? "Инструментальная композиция"
                        : player.lyricsStatus === "error" ? (player.lyricsError || "Не удалось загрузить текст")
                        : "Текст для этого трека не найден"
                    color: Theme.text2; font.family: Theme.font; font.weight: 700; font.pixelSize: 28
                }
                Text {
                    anchors.horizontalCenter: parent.horizontalCenter
                    visible: player.lyricsStatus === "error"
                    text: "Нажмите, чтобы повторить"
                    color: Theme.accent; font.family: Theme.font; font.weight: 700; font.pixelSize: 18
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onClicked: player.loadLyrics(true)
                    }
                }
            }

            // Intro breathing dots before the first lyric enters (font-independent, Apple Music Sing style).
            Row {
                visible: player.lyricsStatus === "ready" && player.lyricsSynced
                         && player.activeLyricIdx < 0 && player.lyricsLines.length > 0
                         && player.lyricsLines[0].ms > 2500
                x: 24; y: 128
                spacing: 14
                Repeater {
                    model: 3
                    Rectangle {
                        required property int index
                        width: 14; height: 14; radius: 7
                        color: Theme.accent
                        opacity: 0.40 + 0.60 * Math.max(0, Math.sin(vlc.positionMs / 360 - index * 0.85))
                    }
                }
            }

            ListView {
                id: lyricsList
                anchors.top: lyricsHead.bottom; anchors.topMargin: 18
                anchors.left: parent.left; anchors.right: parent.right
                anchors.bottom: parent.bottom
                visible: player.lyricsStatus === "ready" && player.lyricsLines.length > 0
                clip: true
                spacing: player.lyricsSynced ? 22 : 16
                model: player.lyricsLines
                boundsBehavior: Flickable.StopAtBounds
                currentIndex: player.lyricsSynced ? Math.max(0, player.activeLyricIdx) : 0
                highlightRangeMode: player.lyricsSynced ? ListView.StrictlyEnforceRange : ListView.NoHighlightRange
                preferredHighlightBegin: Math.round(height * 0.32)
                preferredHighlightEnd: Math.round(height * 0.44)
                highlightMoveDuration: Theme.motionMs(360)
                header: Item { width: 1; height: player.lyricsSynced ? Math.round(lyricsList.height * 0.30) : 16 }
                footer: Item { width: 1; height: player.lyricsSynced ? Math.round(lyricsList.height * 0.45) : 64 }

                delegate: Item {
                    id: lRow
                    required property var modelData
                    required property int index
                    readonly property bool isCur: player.lyricsSynced && index === player.activeLyricIdx
                    readonly property bool isPast: player.lyricsSynced && player.activeLyricIdx >= 0 && index < player.activeLyricIdx
                    readonly property int dist: player.lyricsSynced && player.activeLyricIdx >= 0
                                                ? Math.abs(index - player.activeLyricIdx) : index
                    readonly property bool isBreak: String(modelData.text || "") === ""
                    width: lyricsList.width
                    height: isBreak ? 42 : Math.max(48, lyricTxt.implicitHeight + (isCur ? 18 : 8))

                    Rectangle {
                        visible: lRow.isCur && !lRow.isBreak
                        x: 0; width: 6; radius: 3
                        anchors.top: lyricTxt.top; anchors.bottom: lyricTxt.bottom
                        anchors.topMargin: 6; anchors.bottomMargin: 6
                        color: Theme.accent
                    }

                    Row {
                        visible: lRow.isBreak
                        x: 24
                        anchors.verticalCenter: parent.verticalCenter
                        spacing: 12
                        opacity: !player.lyricsSynced ? 0.50
                                 : lRow.isCur ? 1.0
                                 : lRow.isPast ? (lRow.dist === 1 ? 0.30 : 0.16)
                                 : (lRow.dist === 1 ? 0.55 : 0.28)
                        Behavior on opacity { NumberAnimation { duration: Theme.motionMs(240) } }
                        Repeater {
                            model: 3
                            Rectangle {
                                required property int index
                                width: lRow.isCur ? 13 : 9; height: width; radius: width / 2
                                color: Theme.accent
                                opacity: lRow.isCur
                                         ? (0.40 + 0.60 * Math.max(0, Math.sin(vlc.positionMs / 360 - index * 0.85)))
                                         : 0.75
                            }
                        }
                    }

                    Text {
                        id: lyricTxt
                        visible: !lRow.isBreak
                        x: 24
                        width: parent.width - 40
                        anchors.verticalCenter: parent.verticalCenter
                        text: String(lRow.modelData.text || "")
                        wrapMode: Text.WordWrap
                        font.family: Theme.font
                        font.pixelSize: !player.lyricsSynced ? 30
                                        : lRow.isCur ? 44
                                        : lRow.dist === 1 ? 34
                                        : 30
                        font.weight: (!player.lyricsSynced || lRow.isCur) ? 800
                                     : lRow.dist === 1 ? 700 : 600
                        lineHeight: 1.18
                        color: lRow.isCur ? "#ffffff" : Theme.text1
                        opacity: !player.lyricsSynced ? 0.86
                                 : lRow.isCur ? 1.0
                                 : lRow.isPast ? (lRow.dist === 1 ? 0.30 : lRow.dist === 2 ? 0.20 : 0.13)
                                 : (lRow.dist === 1 ? 0.58 : lRow.dist === 2 ? 0.36 : 0.20)
                        Behavior on opacity { NumberAnimation { duration: Theme.motionMs(240) } }
                    }

                    MouseArea {
                        anchors.fill: parent
                        enabled: player.lyricsSynced && lRow.modelData.ms >= 0
                        cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                        onClicked: {
                            player.wake()
                            if (lRow.modelData.ms >= 0) vlc.seek(lRow.modelData.ms)
                        }
                    }
                }
            }
        }

        // ---- the queue ----
        Item {
            id: queueLayer
            anchors.fill: parent
            visible: player.queueOpen || queuePanel.x < parent.width
            Rectangle {
                anchors.fill: parent
                color: Qt.rgba(0.02, 0.02, 0.04, 0.5)
                opacity: player.queueOpen ? 1 : 0
                Behavior on opacity { NumberAnimation { duration: 220 } }
                MouseArea { anchors.fill: parent; enabled: player.queueOpen; onClicked: player.queueOpen = false }
            }
            Rectangle {
                id: queuePanel
                width: 720
                height: parent.height
                x: player.queueOpen ? parent.width - width : parent.width
                Behavior on x { NumberAnimation { duration: 260; easing.type: Easing.OutCubic } }
                color: "#0c0e15"            // opaque: the 62 px title behind it showed through 3 % alpha
                border.color: Qt.rgba(1, 1, 1, 0.08)
                MouseArea { anchors.fill: parent }            // keep clicks off the stage underneath
                Column {
                    id: qHead
                    x: 44; y: 44
                    width: parent.width - 88
                    spacing: 8
                    Row {
                        spacing: 14
                        Glyph { name: "listMusic"; size: 28; color: Theme.accent; anchors.verticalCenter: parent.verticalCenter }
                        Text {
                            anchors.verticalCenter: parent.verticalCenter
                            text: "Очередь"
                            color: Theme.text1; font.family: Theme.font; font.weight: 800; font.pixelSize: 32
                        }
                    }
                    TextInput {
                        id: queueSearch
                        width: parent.width; height: 45; color: Theme.text1; font.family: Theme.font; font.pixelSize: 22
                        Accessible.name: "Найти трек или исполнителя"; Accessible.searchEdit: true
                        text: player.queueFilter
                        onTextEdited: { player.queueFilter = text; player.queueIdx = 0 }
                        onAccepted: { Qt.inputMethod.hide(); player.forceActiveFocus() }
                        Keys.onDownPressed: { Qt.inputMethod.hide(); player.forceActiveFocus() }
                        Text { visible: !queueSearch.text; text: "Найти трек или исполнителя"; color: Theme.text3; font: queueSearch.font }
                    }
                    Text {
                        visible: !KidsMode.active && MusicQueue.upcoming.length > 0
                        text: visible ? "Следующим · " + (MusicQueue.upcoming[0].track || MusicQueue.upcoming[0].title) : ""
                        color: Theme.accent; font.family: Theme.font; font.pixelSize: 18
                    }
                    Text {
                        width: parent.width
                        text: player.collTitle + " · " + player.tracks.length + " " + player.tracksWord(player.tracks.length)
                              + (player.shuffle ? " · перемешано" : "")
                        color: Theme.text3; font.family: Theme.font; font.weight: 600; font.pixelSize: 18
                        elide: Text.ElideRight
                    }
                }
                ListView {
                    id: qlist
                    anchors.top: qHead.bottom; anchors.topMargin: 26
                    anchors.bottom: parent.bottom; anchors.bottomMargin: 32
                    x: 28
                    width: parent.width - 56
                    clip: true
                    spacing: 6
                    model: player.visibleQueueTracks
                    boundsBehavior: Flickable.StopAtBounds
                    delegate: Rectangle {
                        id: qRow
                        required property var modelData
                        required property int index
                        readonly property bool cur: modelData.n === player.trackNo
                        readonly property bool foc: player.queueOpen && index === player.queueIdx
                        readonly property bool dead: !cur && player.isGone(modelData.n)   // skipped: will not play
                        width: qlist.width
                        height: 74
                        radius: 16
                        color: foc ? Theme.alpha(Theme.accent, 0.16) : (cur ? Qt.rgba(1, 1, 1, 0.06) : "transparent")
                        border.color: foc ? "#ffffff" : "transparent"
                        border.width: foc ? 3 : 0
                        Item {
                            id: qNum
                            x: 18; width: 44; height: parent.height
                            opacity: qRow.dead ? 0.45 : 1
                            Text {
                                visible: !qRow.cur
                                anchors.centerIn: parent
                                text: qRow.index + 1
                                color: Theme.text3; font.family: Theme.font; font.weight: 700; font.pixelSize: 19
                            }
                            Glyph {
                                visible: qRow.cur
                                anchors.centerIn: parent
                                name: "audioLines"; size: 24
                                color: Theme.accent
                                opacity: vlc.playing ? 1 : 0.5
                            }
                        }
                        Column {
                            anchors.left: qNum.right; anchors.leftMargin: 14
                            anchors.right: parent.right; anchors.rightMargin: qRow.cur ? 120 : qRow.dead ? 140 : 22
                            anchors.verticalCenter: parent.verticalCenter
                            opacity: qRow.dead ? 0.45 : 1
                            spacing: 2
                            Text {
                                width: parent.width
                                text: qRow.modelData.title !== "" ? qRow.modelData.title : ("Трек " + qRow.modelData.n)
                                color: qRow.cur ? Theme.accent : Theme.text1
                                font.family: Theme.font; font.weight: qRow.cur ? 800 : 600; font.pixelSize: 21
                                elide: Text.ElideRight
                            }
                            Text {   // «artist • 3:52», as on the album page
                                readonly property string sub: {
                                    var m = qRow.modelData, p = []
                                    if (m.artist !== undefined && m.artist !== "") p.push(m.artist)
                                    var d = m.durSec > 0 ? MM.clock(m.durSec) : player.str(m.dur)
                                    if (d !== "") p.push(d)
                                    return p.join(" • ")
                                }
                                visible: sub !== ""
                                width: parent.width
                                text: sub
                                color: Theme.text3; font.family: Theme.font; font.weight: 600; font.pixelSize: 15
                                elide: Text.ElideRight
                            }
                        }
                        Text {
                            visible: qRow.cur || qRow.dead
                            anchors.right: parent.right; anchors.rightMargin: 22
                            anchors.verticalCenter: parent.verticalCenter
                            text: qRow.dead ? "недоступен" : vlc.playing ? "играет" : "пауза"
                            color: Theme.text3; font.family: Theme.font; font.weight: 700; font.pixelSize: 15
                        }
                        MouseArea {
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onEntered: player.queueIdx = qRow.index
                            onClicked: { player.queueIdx = qRow.index; player.pickTrack(qRow.modelData.n) }
                        }
                    }
                }
            }
        }

        // ---- error ----
        Rectangle {
            anchors.fill: parent
            visible: player.errorShown
            color: Qt.rgba(0.031, 0.035, 0.055, 0.9)
            MouseArea { anchors.fill: parent }
            Column {
                anchors.centerIn: parent
                spacing: 0
                Rectangle {
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: 84; height: 84; radius: 26
                    color: Theme.alpha(Theme.error, 0.14); border.color: Theme.alpha(Theme.error, 0.3)
                    Glyph { name: "alert"; size: 40; color: Theme.error; anchors.centerIn: parent }
                }
                Item { width: 1; height: 28 }
                Text {
                    anchors.horizontalCenter: parent.horizontalCenter
                    text: player.streamUrl !== "" ? "Трек не воспроизводится"
                          : (player.streamInfo.retryable ? "Источник временно недоступен" : "Трек недоступен")
                    color: Theme.text1; font.family: Theme.font; font.weight: 800; font.pixelSize: 32
                }
                Item { width: 1; height: 12 }
                Text {
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: 720
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.WordWrap
                    text: UmediaDirect.active && player.streamUrl === ""
                          ? "Музыка играет через ПК, а он сейчас не отвечает — проверьте, что компьютер включён"
                          : player.streamUrl !== ""
                          ? "Ссылка получена, но поток не открылся — проверьте интернет и доступ к источнику"
                          : player.streamInfo.retryable
                          ? "Источник сейчас перегружен или временно ограничивает доступ — повторите через минуту"
                          : (player.sourceName + " не отдал этот трек — он удалён или недоступен в вашем регионе")
                    color: Theme.text2; font.family: Theme.font; font.weight: 500; font.pixelSize: 19
                }
                Item { width: 1; height: 40 }
                Row {
                    anchors.horizontalCenter: parent.horizontalCenter
                    spacing: 16
                    Btn { variant: "primary"; icon: "rotateCcw"; text: "Повторить"
                          focused: player.errButtons[player.errIdx] === "retry"
                          onClicked: player.errAct("retry") }
                    Btn { visible: player.hasNext; variant: "secondary"; icon: "skipForward"; text: "Следующий трек"
                          focused: player.errButtons[player.errIdx] === "next"
                          onClicked: player.errAct("next") }
                    Btn { variant: "secondary"; text: "Назад"
                          focused: player.errButtons[player.errIdx] === "back"
                          onClicked: player.errAct("back") }
                }
            }
        }
    }
    onErrorShownChanged: if (errorShown) player.errIdx = 0

    // =================================================================================================
    //  Mini player (desktop PiP): Main.qml draws the frame and the expand/close buttons over it.
    // =================================================================================================
    Item {
        anchors.fill: parent
        visible: player.pip
        Rectangle { anchors.fill: parent; color: Theme.bgRaised }
        Image {
            anchors.fill: parent
            source: player.cover
            sourceSize: Qt.size(28, 28)
            fillMode: Image.PreserveAspectCrop
            smooth: true
            asynchronous: true
        }
        Rectangle { anchors.fill: parent; color: Qt.rgba(0.031, 0.035, 0.055, 0.62) }
        Image {
            id: miniCover
            x: 20
            anchors.verticalCenter: parent.verticalCenter
            anchors.verticalCenterOffset: -4
            width: Math.max(40, parent.height - 64); height: width
            source: player.cover
            sourceSize: Qt.size(320, 320)
            fillMode: Image.PreserveAspectCrop
            asynchronous: true
            smooth: true
            mipmap: true
        }
        Column {
            anchors.left: miniCover.right; anchors.leftMargin: 20
            anchors.right: parent.right; anchors.rightMargin: 20
            anchors.verticalCenter: miniCover.verticalCenter
            spacing: 6
            Text {
                text: vlc.playing ? "СЕЙЧАС ИГРАЕТ" : (player.busy ? "ЗАГРУЗКА…" : "ПАУЗА")
                color: Theme.accent; font.family: Theme.font; font.weight: 800; font.pixelSize: 12
                font.letterSpacing: 1.4
            }
            Text {
                width: parent.width
                text: player.trackTitle
                color: "#ffffff"; font.family: Theme.font; font.weight: 800; font.pixelSize: 22
                wrapMode: Text.Wrap; maximumLineCount: 2; elide: Text.ElideRight
            }
            Text {
                width: parent.width
                visible: text !== ""
                text: player.line2
                color: Theme.text2; font.family: Theme.font; font.weight: 600; font.pixelSize: 15
                elide: Text.ElideRight
            }
        }
        Rectangle {
            anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
            height: 5
            color: Qt.rgba(1, 1, 1, 0.14)
            Rectangle { width: parent.width * player.frac; height: parent.height; color: Theme.accent }
        }
    }

    function tracksWord(n) { return MM.tracksWord(n) }

    // ---- inline controls (white ring = focus, accent = on; see tv-dpad-navigation-model) -------------
    component RoundBtn: Item {
        id: rb
        property string icon: ""
        property int size: 72
        property real iconScale: 0.4
        property bool focused: false
        property bool dim: false
        signal clicked()
        signal hovered()
        width: size; height: size
        opacity: dim ? 0.32 : 1.0
        scale: focused ? 1.1 : 1.0
        Behavior on scale { NumberAnimation { duration: 160; easing.type: Easing.OutCubic } }
        Rectangle {
            anchors.fill: parent
            radius: width / 2
            color: rb.focused ? Theme.alpha(Theme.accent, 0.22) : Qt.rgba(1, 1, 1, 0.08)
            border.color: rb.focused ? "#ffffff" : Qt.rgba(1, 1, 1, 0.14)
            border.width: rb.focused ? 3 : 1
        }
        Glyph { anchors.centerIn: parent; name: rb.icon; size: Math.round(rb.size * rb.iconScale); color: "#ffffff" }
        MouseArea {
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: rb.dim ? Qt.ArrowCursor : Qt.PointingHandCursor
            onEntered: rb.hovered()
            onClicked: rb.clicked()
        }
    }
    component ToggleBtn: Item {
        id: tb
        property string icon: ""
        property string badge: ""                 // «1» for repeat-one: the glyph's own tick is too small at TV size
        property int btnSize: 64
        property bool active: false
        property bool focused: false
        signal clicked()
        signal hovered()
        width: btnSize; height: btnSize
        scale: focused ? 1.1 : 1.0
        Behavior on scale { NumberAnimation { duration: 160; easing.type: Easing.OutCubic } }
        Rectangle {
            anchors.fill: parent
            radius: width / 2
            color: tb.focused ? Theme.alpha(Theme.accent, 0.22) : (tb.active ? Theme.alpha(Theme.accent, 0.13) : Qt.rgba(1, 1, 1, 0.06))
            border.color: tb.focused ? "#ffffff" : (tb.active ? Theme.alpha(Theme.accent, 0.55) : Qt.rgba(1, 1, 1, 0.12))
            border.width: tb.focused ? 3 : 1
        }
        Glyph { anchors.centerIn: parent; name: tb.icon; size: Math.round(tb.btnSize * 0.42); color: tb.active ? Theme.accent : Theme.text2 }
        Rectangle {
            visible: tb.badge !== ""
            width: 22; height: 22; radius: 11
            x: parent.width - width + 2; y: -2
            color: Theme.accent
            border.color: Theme.bgBase; border.width: 2
            Text {
                anchors.centerIn: parent
                text: tb.badge
                color: Theme.accentInk; font.family: Theme.font; font.weight: 800; font.pixelSize: 12
            }
        }
        MouseArea {
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onEntered: tb.hovered()
            onClicked: tb.clicked()
        }
    }
    component PillBtn: Item {
        id: pb
        property string icon: ""
        property string label: ""
        property string sub: ""
        property bool compact: false
        property bool active: false
        property bool focused: false
        signal clicked()
        signal hovered()
        width: compact ? 50 : (pbRow.implicitWidth + 36); height: compact ? 50 : 60
        scale: focused ? 1.07 : 1.0
        Behavior on scale { NumberAnimation { duration: 160; easing.type: Easing.OutCubic } }
        Rectangle {
            anchors.fill: parent
            radius: height / 2
            color: pb.focused ? Theme.alpha(Theme.accent, 0.22) : (pb.active ? Theme.alpha(Theme.accent, 0.13) : Qt.rgba(1, 1, 1, 0.06))
            border.color: pb.focused ? "#ffffff" : (pb.active ? Theme.accent : Qt.rgba(1, 1, 1, 0.12))
            border.width: pb.focused ? 3 : 1
        }
        Row {
            id: pbRow
            anchors.centerIn: parent
            spacing: pb.compact ? 0 : 10
            Glyph { name: pb.icon; size: pb.compact ? 22 : 24; color: pb.active ? Theme.accent : Theme.text1; anchors.verticalCenter: parent.verticalCenter }
            Column {
                visible: !pb.compact
                anchors.verticalCenter: parent.verticalCenter
                spacing: 1
                Text { text: pb.label; color: Theme.text1; font.family: Theme.font; font.weight: 700; font.pixelSize: 16 }
                Text { text: pb.sub; color: Theme.text3; font.family: Theme.font; font.weight: 600; font.pixelSize: 13 }
            }
        }
        MouseArea {
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onEntered: pb.hovered()
            onClicked: pb.clicked()
        }
    }
}
