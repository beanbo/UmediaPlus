import QtQuick
import QtCore as Core
import "screens/YouTubePages.js" as YtPages
import App
// No `import Qt.labs.platform` here (03.11.2026, startup): see `tray` below.

Window {
    id: win
    visible: true
    // Borderless true fullscreen on Windows (the user wants no window frame); F11 toggles back to a
    // framed maximized window. The 1920×1080 stage below scales to fit and centers — letterbox/pillarbox
    // bars only when the screen isn't 16:9. Headless grabs force Maximized so the offscreen capture is
    // deterministic (FullScreen on a locked/headless session can't acquire a display surface).
    readonly property var probeSize: typeof grabPath !== "undefined" && grabPath && typeof testViewport !== "undefined"
                                  && /^[1-9]\d{2,3}x[1-9]\d{2,3}$/.test(testViewport) ? testViewport.split("x") : []
    visibility: probeSize.length ? Window.Windowed : (typeof grabPath !== "undefined" && grabPath !== "") ? Window.Maximized
              : (win.fullscreen ? Window.FullScreen : Window.Maximized)
    width: probeSize.length ? Number(probeSize[0]) : 1280
    height: probeSize.length ? Number(probeSize[1]) : 720
    // Video-plane mode needs a see-through window: the TV composites our UI over its own video layer.
    // Everywhere else the window stays opaque black.
    readonly property bool videoPlane: (typeof platformVideoPlane !== "undefined") && platformVideoPlane
    color: (win.videoPlane && (win.screen === "player" && !win.pip)) ? "transparent" : "#000000"
    // On Android this flag makes Qt call SurfaceView.setZOrderMediaOverlay(true) on its own surface,
    // lifting the whole UI ABOVE the video layer. Without it the player chrome renders underneath the
    // video and is simply invisible.
    flags: win.videoPlane ? (Qt.Window | Qt.WindowStaysOnTopHint) : Qt.Window
    title: "UmediaPlus"

    // UMP_PLAY_URL (main.cpp) — test hook: straight into the player on a raw URL, with its own CDN
    // headers/hints/start, bypassing the gateway resolve and with progress saving OFF (entry.noSave).
    readonly property bool debugPlay: typeof initPlayUrl !== "undefined" && initPlayUrl !== ""
    function debugPlayEntry() {
        var hints = ({})
        if (typeof initPlayHints !== "undefined" && initPlayHints !== "") {
            try { hints = JSON.parse(initPlayHints) } catch (e) { console.log("UMP_PLAY_HINTS is not JSON:", e) }
        }
        var start = (typeof initPlayStartMs !== "undefined" && initPlayStartMs !== "") ? parseInt(initPlayStartMs) : 0
        return { id: "ump-play-url", s: 0, e: 0, url: initPlayUrl, debugPlay: true, noSave: true,
                 title: "UMP_PLAY_URL", type: "movie",
                 ua: (typeof initPlayUa !== "undefined") ? initPlayUa : "",
                 ref: (typeof initPlayRef !== "undefined") ? initPlayRef : "",
                 hints: hints, startMs: isNaN(start) ? 0 : start,
                 script: (typeof initPlayScript !== "undefined") ? initPlayScript : "" }
    }
    // UMP_PLAY_REOPEN_MS: a scripted "back" out of the test player opens the same URL again that much
    // later, running UMP_PLAY_SCRIPT2 — leaving and re-entering the player (the shared video layer
    // parked, then claimed again by a fresh player item) as one deterministic run. Once.
    property bool debugReopened: false
    readonly property int debugReopenMs: (typeof initPlayReopenMs !== "undefined" && initPlayReopenMs !== "")
                                         ? parseInt(initPlayReopenMs) : 0
    Timer {
        id: debugReopenTimer
        interval: Math.max(100, win.debugReopenMs)
        onTriggered: {
            var e = win.debugPlayEntry()
            e.script = (typeof initPlayScript2 !== "undefined") ? initPlayScript2 : ""
            DebugRelay.mark("SCRIPT reopen")
            win.pip = false
            win.playerEntry = e
            win.screen = "player"
        }
    }
    // UMP_SCREEN=pip is a verification hook: browse Home with the mini-player parked in the corner.
    property string screen: win.debugPlay ? "player"
                          : (typeof initScreen !== "undefined" && initScreen !== "" && initScreen !== "pip") ? initScreen : "home"
    // Default to a title that actually exists in the active catalog (gateway projection or bundled) so
    // the always-instantiated TitleScreen doesn't bind to a missing id ("breakingbad" isn't in the
    // umedia projection) and spew "undefined" warnings at startup.
    property string titleId: (typeof initTitle !== "undefined" && initTitle !== "") ? initTitle : Catalog.featuredId()
    // When launched straight into the player (UMP_SCREEN=player UMP_TITLE=<id>), open on that title.
    // UMP_EPISODE="<s>:<e>" opens a specific episode of it instead of the title as a whole.
    function initEp(which) {
        if (typeof initEpisode === "undefined" || initEpisode === "") return 0
        var p = String(initEpisode).split(":")
        var v = parseInt(p[which], 10)
        return isNaN(v) ? 0 : v
    }
    property var playerEntry: win.debugPlay ? win.debugPlayEntry()
                            : (typeof initScreen !== "undefined" && initScreen === "player"
                               && typeof initTitle !== "undefined" && initTitle !== "")
                              ? ({ id: initTitle, s: initEp(0), e: initEp(1) })
                              : (typeof initScreen !== "undefined" && initScreen === "pip")
                              ? ({ id: Catalog.featuredId(), s: 0, e: 0 })
                              : ({ id: "breakingbad", s: 1, e: 1 })
    property string playerReturn: "title"   // screen to return to when the player closes (set on openPlayer)
    // The stream of a video about to be played is asked for BEFORE its player screen is built (04.11.2026, the
    // screens performance work). Building PlayerScreen holds the GUI thread for a while — the TV's stall sampler
    // caught 0.5–0.8 s of it at a film's open (Loader::setActive → incubate → bindings) — and the resolve only
    // started from its Component.onCompleted, so the two ran one after the other. Now the request is on the wire
    // while the screen is built, and PlayerScreen.openStream takes it over under the same token instead of
    // asking again. The token names this process and counts (player-token-race: a counter of one player
    // instance let a closed player's late answer play in the next one).
    // Only what openStream would resolve at once anyway: a video (the music player has its own path), not one
    // played by its URL (a channel, the saver's piece from the HDD, the test hook), not the 3D flat or the
    // screensaver, and not in kids mode (the player may answer a full row with a break instead).
    property var earlyOpen: null   // {token, sid, s, e, src, at, result, claimed}
    property int _earlySeq: 0
    readonly property string _earlyTag: Date.now().toString(36) + Math.floor(Math.random() * 1e6).toString(36)
    function openStreamEarly(e) {
        win.earlyOpen = null
        if (!e || e.id === undefined || (e.url !== undefined && e.url !== "") || e.kv3d === true || e.ambient === true
                || e.debugPlay === true || KidsMode.active || win.isAudioEntry(e)) return
        var sid = String(e.id)
        var eo = { token: "early:" + win._earlyTag + ":" + (++win._earlySeq), sid: sid, s: e.s || 0, e: e.e || 0,
                   src: Settings.sourceFor(sid,Catalog.title(sid).offers || [],String(e.src || "")), at: Date.now(), result: null, claimed: false }
        win.earlyOpen = eo
        DebugRelay.mark("resolve-start " + sid + " s" + eo.s + "e" + eo.e + " (before the player is built)")
        var catPoster = (Catalog.title(sid).poster !== undefined) ? String(Catalog.title(sid).poster) : ""
        Streams.resolveAsync(sid, eo.s, eo.e, eo.src, "", "", eo.token,
                             UmediaDirect.refFor(sid, (e.poster !== undefined && e.poster !== "") ? e.poster : catPoster,
                                                 e.ref || Catalog.title(sid).ref || ""))
    }
    Connections {
        target: Streams
        function onResolvedReady(token, result) {   // an answer before the player took it over: it is kept for it
            var eo = win.earlyOpen
            if (eo && token === eo.token && !eo.claimed) eo.result = result || ({})
        }
    }
    // The player screen exists while it is shown or parked in PiP — `playerOn`, kept by hand rather than bound so
    // that the early request above goes out before the Loader starts building (a binding could run first).
    readonly property bool playerWanted: win.screen === "player" || win.pip
    property bool playerOn: false
    onPlayerWantedChanged: {
        if (!win.playerWanted || win.playerOn) { win.playerOn = win.playerWanted; return }
        win.openStreamEarly(win.playerEntry)
        // …and the screen is built in slices (Incubation.drive), not inside the OK or the answer that opened it: the
        // TV froze 0.5–0.8 s building it (stall sampler S6/S7, 04.11.2026), the remote and the frames waiting. Its
        // stream is on the wire meanwhile; whichever comes second starts the picture (PlayerScreen.takeEarlyOpen).
        // Only with a stream asked for early — the music player, the screensaver's piece, a channel, the 3D flat and
        // kids mode are built at once as before.
        win.playerOpenAt = Date.now()
        playerLoader.asynchronous = win.earlyOpen !== null
        win.playerOn = true
        if (playerLoader.asynchronous) Incubation.drive(playerLoader)
        // What building the player screen cost the GUI thread (telemetry «player built in N ms», 04.11.2026).
        if (!playerLoader.asynchronous)
            DebugRelay.mark("player built in " + (Date.now() - win.playerOpenAt) + " ms (" + (win.audioPlayer ? "music" : "video") + ")")
    }
    property double playerOpenAt: 0
    // Which player draws the entry: an AUDIO title — YouTube Music, Subsonic, the PC's music folder,
    // podcasts, audiobooks (Poster.qml's isAudio, plus audiobookshelf as the gateway's HomeFeed counts
    // it) — gets the music player (cover, track, queue); everything else the video player. Keyed on the
    // ENTRY being played, not on titleId: with the desktop mini-player up the user browses other pages
    // while the album plays on, and keying on the page swapped the running player for the wrong one.
    readonly property var audioSources: ["ytmusic", "subsonic", "music", "podcast", "audiobookshelf"]
    function isAudioEntry(e) {
        if (!e || e.id === undefined || e.debugPlay === true || (e.url !== undefined && e.url !== "")) return false
        var id = String(e.id)
        var t = Catalog.title(id)
        var src = (t && t.source !== undefined && t.source !== null) ? String(t.source).toLowerCase() : ""
        // A collection the catalogue no longer holds (the YouTube Music shelf is replaced daily, a
        // «Продолжить» card outlives it): the id's prefix names its source, as the gateway's ownerOf does.
        if (src === "") {
            if (id.indexOf("ytm_") === 0) src = "ytmusic"
            else if (id.indexOf("subsonic_") === 0) src = "subsonic"
            else if (id.indexOf("music_") === 0) src = "music"
            else if (id.indexOf("podcast_") === 0) src = "podcast"
            else if (id.indexOf("abs_") === 0) src = "audiobookshelf"
        }
        return win.audioSources.indexOf(src) >= 0
    }
    readonly property bool audioPlayer: Catalog.revision >= 0 && win.isAudioEntry(win.playerEntry)
    // …and which PAGE a title gets: an album, a playlist, a podcast has its track list (MusicAlbumScreen,
    // after Metrolist) instead of the film/series page with «Смотреть» and seasons.
    readonly property bool audioTitle: Catalog.revision >= 0 && win.isAudioEntry({ id: win.titleId })
    // Back from the music player to the album page: the ring on the track that was playing — of THIS
    // album (after the radio took over, playerEntry is the radio and its track numbers are not the page's).
    function landOnAlbum() { if (win.screen === "title" && win.audioTitle && String(win.playerEntry.id) === win.titleId) win.page(albumLoader).landOn(win.playerEntry.e || 0) }
    // Every screen but Home is created the first time it is needed and kept from then on (03.11.2026, startup):
    // all of them used to be built at start-up before the first frame — on the TV ~3.7 s between Home's creation
    // and «home-ready», for pages the viewer may not open at all that day (and KidsHome sorted the whole catalog
    // at every start, kids mode or not). Each such Loader has `used` (latched by its own condition or by this
    // function) and is synchronous when asked: page() hands back the screen at once, finishing a background
    // creation (prewarm, below) if one is under way.
    function page(loader) {
        loader.asynchronous = false
        loader.used = true
        return loader.item
    }
    property bool pip: (typeof initScreen !== "undefined" && initScreen === "pip")   // mini-player parked in a corner, still playing
    // (An experiment that paused poster loading during playback lived here; it did not move the
    // frame rate — the real cause was software decoding — and it blanked artwork on return, so it
    // is gone. Lesson kept: `onScreenChanged` on Window never fires, `screen` is QWindow's own.)
    property bool searchOpen: (typeof initSearch !== "undefined" && initSearch === "1")
    // A title opened FROM search: its Back returns to the search results (ring on that card) instead
    // of dropping the user on Home. Cleared by every other way into a title page.
    property bool titleFromSearch: false
    // ---- YouTube (docs/25-youtube.md) -------------------------------------------------------------------
    // Channels and playlists stay on the YouTube stack. A video opens the player directly, and Back
    // restores the list it came from.
    property string ytReturn: "home"
    function openYouTube(item, from) {
        if (!item || !item.id) return
        if (item.kind !== "channel" && item.kind !== "playlist" && item.kind !== "search") {
            win.playYouTube(item, from === "youtube" ? "youtube" : "home", from === "search")
            return
        }
        var yt = win.page(ytLoader)
        if (from !== "youtube") { yt.reset(); win.ytReturn = from }
        win.searchOpen = false
        yt.open(item)
        win.screen = "youtube"
    }
    function closeYouTube() {
        win.screen = "home"
        if (win.ytReturn === "search" && !win.pip) win.openSearch("restore")
    }
    // «Желаемое» (WantedScreen): the titles no source carries and their downloads onto the HDD. Opened from
    // the «Моё» shelf or from a title page whose download is under way; Back returns there.
    property string wantedReturn: "home"
    function openWanted(id, from) {
        win.searchOpen = false
        win.wantedReturn = from
        win.page(wantedLoader).openFor(id)
        win.screen = "wanted"
    }
    // A download reached the gateway's catalog: pull it now, so the title turns playable on this screen
    // without waiting for the half-hour staleness check (Catalog.reloadNow waits for the player to close).
    Connections {
        target: Wanted
        function onLibraryUpdated() { Catalog.reloadNow() }
    }
    // Kids mode, stage 6 (docs/27-kids-mode.md): a video of a channel a grown-up allowed — straight into the player
    // (youtube: true: no clip radio, no «Музыка»); its end, or Back, returns to the kids Home.
    function playKidsVideo(item) {
        var ref = "ytv_" + item.id, title = String(item.title || ""), poster = String(item.poster || "")
        Catalog.rememberTitle({ id: ref, title: title, poster: poster, type: "movie", source: "YouTube" })
        win.searchOpen = false
        win.pip = false
        win.playerReturn = "home"
        win.playerEntry = { id: ref, s: 0, e: 0, title: title, poster: poster, type: "movie", youtube: true }
        win.titleId = ref
        win.screen = "player"
    }
    // …and a song playlist they allowed: the music player from its first song, the list on repeat (no radio).
    function playKidsSongs(item) {
        var ref = String(item.ref), title = String(item.title || ""), poster = String(item.poster || "")
        Catalog.rememberTitle({ id: ref, title: title, poster: poster, type: "series" })
        win.searchOpen = false
        win.pip = false
        win.playerReturn = "home"
        win.playerEntry = { id: ref, s: 1, e: 1, title: title, poster: poster }
        win.titleId = ref
        win.screen = "player"
    }
    function openKidsList(pin) {
        win.searchOpen = false
        win.screen = "kidslist"
        win.page(kidsListLoader).open(pin)
    }
    function openKidsSettings() {
        win.searchOpen = false
        win.screen = "kidssettings"
        win.page(kidsSettingsLoader).open()
    }
    property var playlistPlayback: null
    property int playlistGeneration: 0
    property bool playlistLoading: false
    function nextPlaylistVideo() {
        var queue = playlistPlayback
        if (!queue || playlistLoading || win.screen !== "player" || !win.playerEntry.youtubePlaylist) return
        for (var i = queue.at + 1; i < queue.items.length; ++i) {
            if (queue.items[i].kind !== "video") continue
            queue.at = i
            var pl = playerLoader.item
            if (pl && typeof pl.saveProgress === "function") pl.saveProgress(true)
            win.playYouTube(queue.items[i], win.playerReturn, false, true)
            return
        }
        if (!queue.next) return
        playlistLoading = true
        var token = playlistGeneration, cursor = queue.next
        YouTube.get("playlist", {id:queue.id, next:cursor}, function(ok, data) {
            if (token !== win.playlistGeneration || win.playlistPlayback !== queue) return
            win.playlistLoading = false
            if (!ok) {
                if (playerLoader.item) playerLoader.item.toast("Следующий ролик не загрузился · нажмите «Следующий» для повтора")
                return
            }
            queue.completed.push(cursor)
            queue.items = YtPages.appendItems(queue.items, YtPages.itemsOf(data), true)
            queue.next = YtPages.nextCursor(data.next, queue.completed)
            if (!queue.next && queue.at + 1 >= queue.items.length) {
                if (playerLoader.item) playerLoader.item.playlistExhausted = true
                return
            }
            win.nextPlaylistVideo()
        })
    }
    function playYouTube(item, returnScreen, fromSearch, fromQueue) {
        if (!item || !item.id) return
        if (!fromQueue) {
            ++playlistGeneration; playlistLoading = false
            playlistPlayback = item.playlistContext || null
        }
        var ref = "ytv_" + item.id, title = String(item.title || ""), poster = String(item.poster || "")
        Catalog.rememberTitle({ id: ref, title: title, poster: poster, type: "movie", source: "YouTube" })
        win.searchOpen = false
        win.pip = false
        win.playerReturn = returnScreen
        // youtube: true — any video, not a music clip (PlayerScreen may tell the two apart)
        var e = { id: ref, s: 0, e: 0, title: title, poster: poster, type: "movie", youtube: true,
                  youtubePlaylist: !!playlistPlayback,
                  playlistHasNext: !!playlistPlayback && (playlistPlayback.at + 1 < playlistPlayback.items.length || !!playlistPlayback.next),
                  youtubeFromSearch: fromSearch === true, channel: item.channel || "",
                  channelId: item.channelId || "", channelThumb: item.channelThumb || "" }
        var at = win.youTubeResumeMs(ref, item)
        if (at > 0) e.posMs = at
        win.playerEntry = e
        win.titleId = ref
        win.screen = "player"
    }
    function playTrailer(item) {
        if (!item || !item.id) return
        ++playlistGeneration; playlistLoading = false
        playlistPlayback = null
        var ref = "ytv_" + item.id, title = String(item.title || "Трейлер"), poster = String(item.poster || "")
        Catalog.rememberTitle({ id: ref, title: title, poster: poster, type: "movie", source: "YouTube" })
        win.searchOpen = false
        win.pip = false
        win.playerReturn = "title"
        // noSave + trailer: never pollutes «Продолжить» or overwrites win.titleId, so Back / end returns to the show.
        win.playerEntry = { id: ref, s: 0, e: 0, title: title, poster: poster, type: "movie",
                            youtube: true, noSave: true, trailer: true, channel: item.channel || "",
                            trailerFallbacks: item.fallbacks || [] }
        win.screen = "player"
    }
    // Where a YouTube video goes on from (the owner, 10.11.2026: «не восстанавливается позиция… в обычном YouTube и
    // даже в SmartTube это работает»). The account's red bar (item.watched, percent of item.duration — whatever
    // device it was watched on, this TV included) against this TV's own exact position: a bar that differs from
    // it by more than 3 % of the video was moved elsewhere since (the phone), and wins. 0 = PlayerScreen's own
    // resume (the saved position) or the top. A video watched to the end starts over.
    function youTubeResumeMs(ref, item) {
        var pct = Number(item.watched || 0), durMs = Number(item.duration || 0) * 1000
        if (!(pct >= 3 && pct <= 92) || durMs < 120000) return 0
        var acc = Math.round(durMs * pct / 100)
        var p = ProgressStore.latestForEpisode(ref, 0, 0, Settings.profileName)
        if (p && p.positionMs !== undefined && Math.abs(p.positionMs - acc) <= durMs * 0.03) return 0
        return Math.max(3001, acc - 5000)
    }
    // Every way into search goes through here — Home's pill, the remote's Search key, Ctrl+F, Home's
    // desktop type-to-search, UMP_SEARCH_OPEN_MS — so all of them get the same open ("fresh": clean
    // query, keyboard docked with the ring on its first letter on the TV) or "restore" (Back from a
    // title opened from the results).
    function openSearch(mode) {
        if (mode !== "restore") win.titleFromSearch = false
        win.page(searchLoader).open(mode)
        win.searchOpen = true
    }
    // On-screen keyboard/remote hints removed by request. The first-run "use it
    // like a remote" nudge no longer auto-shows; UMP_NUDGE=1 can still force it
    // for screenshots/verification.
    property bool nudge: (typeof initNudge !== "undefined" && initNudge === "1")
    function dismissNudge() { win.nudge = false; appSettings.nudgeSeen = true }

    // Borderless fullscreen (default on) ↔ framed maximized window. Persisted; F11 / Settings toggle it.
    // win.fullscreen stays a live binding off appSettings; toggling flips the SOURCE so the binding
    // chain (appSettings → win.fullscreen → visibility) is never severed.
    property bool fullscreen: appSettings.fullscreen
    function toggleFullscreen() { appSettings.fullscreen = !appSettings.fullscreen }

    Core.Settings { id: appSettings; property bool nudgeSeen: false; property bool fullscreen: true }

    // Window-level shortcut: fires regardless of which screen has focus, and F11 is not a text key so
    // it never clashes with the search box.
    Shortcut { sequences: ["F11"]; onActivated: win.toggleFullscreen() }
    // Desktop search shortcut (Ctrl+F). Not over the player, and not while search is already open
    // (there the field already has the keys).
    Shortcut {
        sequences: [StandardKey.Find]
        enabled: win.screen !== "player" && !win.searchOpen && !win.nudge
        onActivated: win.openSearch("fresh")
    }
    // UMP_SEARCH_OPEN_MS=<ms>: start on Home and open search after that long through the very path the
    // Home pill uses — the hook UMP_SEARCH=1 never exercised (it opens the overlay at creation).
    Timer {
        readonly property real ms: (typeof initSearchOpenMs !== "undefined" && initSearchOpenMs !== "")
                                  ? parseInt(initSearchOpenMs) : -1
        interval: Math.max(0, isNaN(ms) ? 0 : ms)
        running: !isNaN(ms) && ms >= 0
        repeat: false
        onTriggered: homeScreen.openSearch()
    }

    // Close-to-tray: clicking the window's X hides it to a system-tray icon instead
    // of quitting, so the app keeps running in the background (the gateway /
    // TorrServer it talks to are independent processes and are left untouched).
    // Reopen from the tray; "Выход" really quits. main.cpp sets
    // setQuitOnLastWindowClosed(false) so hiding the only window doesn't exit.
    onClosing: (close) => {
        if (typeof grabPath !== "undefined" && grabPath !== "") return  // headless: allow normal close
        // Android (TV): no tray exists — refusing the close + hide() leaves a zombie process whose next
        // activity launch shows a dead white screen. Let the close through; the app exits cleanly.
        if (Qt.platform.os === "android") return
        close.accepted = false
        win.hide()
        if (win.tray) win.tray.showMessage("UmediaPlus", "Свёрнуто в трей. Открыть — из значка в трее.")
    }

    function showFromTray() { win.show(); win.raise(); win.requestActivate() }

    // The desktop's tray icon (Qt Labs Platform), made from a string at start-up — the PC only. Not a
    // declaration (03.11.2026, startup): androiddeployqt's import scanner reads every .qml under client-qt, and
    // one `import Qt.labs.platform` made the TV load Qt Labs Platform, Qt Widgets and Qt Quick Templates at each
    // start — for an icon it never shows (and the log's «No native SystemTrayIcon implementation available»).
    // A string is not scanned; the PC finds the module in its Qt as before.
    property var tray: null
    function makeTray() {
        win.tray = Qt.createQmlObject(
            'import QtQuick; import Qt.labs.platform as Labs\n'
            + 'Labs.SystemTrayIcon {\n'
            + '    id: t\n'
            + '    signal showRequested()\n'
            + '    visible: true; icon.source: "qrc:/assets/appicon.png"; tooltip: "UmediaPlus"\n'
            + '    onActivated: (reason) => { if (reason === Labs.SystemTrayIcon.Trigger || reason === Labs.SystemTrayIcon.DoubleClick) t.showRequested() }\n'
            + '    menu: Labs.Menu {\n'
            + '        Labs.MenuItem { text: "Открыть"; onTriggered: t.showRequested() }\n'
            + '        Labs.MenuItem { separator: true }\n'
            + '        Labs.MenuItem { text: "Выход"; onTriggered: Qt.quit() }\n'
            + '    }\n'
            + '}', win, "tray")
        win.tray.showRequested.connect(win.showFromTray)
    }

    // I1 — phone web-remote: drain the gateway command queue and route to the live player. Started once;
    // self-skips when no gateway is configured. (The server side, /api/remote*, shipped with #29.)
    // The deep-link ask is deferred: on a cold start the launch intent exists long before the catalog
    // is loaded, and opening a title against an empty catalog lands on a blank page.
    Component.onCompleted: {
        win.playerOn = win.playerWanted   // launched straight into the player (UMP_SCREEN=player, UMP_PLAY_URL)
        RemoteRelay.start()
        deepLinkDefer.start()
        if (Qt.platform.os !== "android") win.makeTray()
        // UMP_SCREEN=wanted (verification hook): «Желаемое» on launch, UMP_TITLE in its panel.
        if (win.screen === "wanted") win.page(wantedLoader).openFor(typeof initTitle !== "undefined" ? initTitle : "")
        // UMP_SCREEN=kidslist (verification hook): «Что можно детям» on launch, its PIN first.
        if (win.screen === "kidslist") win.page(kidsListLoader).open()
        // UMP_SCREEN=kidssettings: «Настройки детского режима» on launch, its PIN first.
        if (win.screen === "kidssettings") win.page(kidsSettingsLoader).open()
        // UMP_SCREEN=youtube UMP_TITLE=<UC…> (verification hook): that channel's page on launch.
        if (win.screen === "youtube" && typeof initTitle !== "undefined" && initTitle !== "")
            win.openYouTube({ kind: "channel", id: String(initTitle) }, "home")
        Haiku.setMediaHandler(function (cmd, ms, target, dir, rate, gen) { return win.voiceMedia(cmd, ms, target, dir, rate, gen) })
        Haiku.setKidsHandler(function (cmd, query, spkId, spkName, spkP, ear) {
            return win.voiceKids(cmd, query, spkId, spkName, spkP, ear)
        })
        Haiku.setKids(KidsMode.active)
    }

    // Kids mode by voice (Haiku::kidsCommand, VoiceKids.h; docs/27-kids-mode.md stage 5). Entering is anyone's;
    // leaving takes a grown-up's voice Трой Ear is sure of — KidsMode.exitByVoice decides, not this function; a
    // title comes from the kids catalog only (in kids mode Catalog holds nothing else), or — stage 6 — from the
    // song playlists and YouTube channels a grown-up allowed. Returns what his card shows: {handled, k, var,
    // line, say} — the lock closing (in), opening (out) or staying shut (no), the clapperboard for a title, the
    // note for songs; say is spoken too. handled: false sends the phrase on to the agents as before.
    // «Попросить у взрослых» (2026-10-30): a title off the kids list that answers better is asked for (kidsAsk).
    function voiceKids(cmd, query, spkId, spkName, spkP, ear) {
        function lock(v, line, say) { return { handled: true, k: "lock", "var": v, line: line, say: say || "", ok: v !== "no" } }
        if (cmd === "on" || cmd === "cartoons") {
            // No kids profile yet: its PIN is chosen on the screen first. «Включи мультики» then means what it
            // meant before kids mode existed — the agents'.
            if (!KidsMode.configured)
                return cmd === "on" ? lock("no", "Детский режим не настроен",
                                           "Детский режим ещё не настроен. Включите его кнопкой профиля вверху справа.")
                                    : { handled: false }
            if (!KidsMode.active) {
                KidsMode.enter()
                return lock("in", cmd === "on" ? "Детский режим" : "Мультики!")
            }
            // Already in: «включи мультики» is the kids Home — a cartoon playing stays.
            if (cmd === "cartoons" && win.screen !== "player") { win.searchOpen = false; win.screen = "home" }
            return lock("in", cmd === "on" ? "Детский режим уже включён" : "Мультики!")
        }
        if (cmd === "off") {
            if (!KidsMode.active) return lock("out", "Детский режим и так выключен")
            var why = KidsMode.exitByVoice(spkId, spkName, spkP, ear)
            if (why === "") return lock("out", "Детский режим выключен")
            return lock("no", "Выключают взрослые", KidsMode.voiceRefusal(why, spkName))
        }
        if ((cmd === "play" || cmd === "songs") && KidsMode.active && KidsMode.blocked)
            return lock("no", KidsMode.timeState === "bed" ? "Пора спать" : KidsMode.timeState === "break" ? "Перерыв"
                                                                          : "На сегодня всё",
                        KidsMode.timeState === "bed" ? "Пора спать. Мультики будут завтра!"
                        : KidsMode.timeState === "break" ? "Сейчас перерыв. Мультики будут " + KidsMode.breakLeftText + "!"
                                                         : "Мультики на сегодня закончились. Завтра будут снова!")
        // «Трой, включи песенки»: the first playlist a grown-up allowed.
        if (cmd === "songs" && KidsMode.active) {
            var sl = KidsMode.songs
            if (sl.length === 0)
                return { handled: true, k: "music", line: "Песенок пока нет", ok: false,
                         say: "Песенок пока нет. Их добавляют взрослые." }
            win.playKidsSongs(sl[0])
            return { handled: true, k: "music", line: "«" + String(sl[0].title) + "»", ok: true }
        }
        if (cmd === "play" && KidsMode.active) {
            // The best fit (VoiceKids::titleScore) among the kids titles, then the allowed song playlists, the
            // channels by name and their videos (a video only by its whole name or its beginning: their titles are
            // long). A tie stays with what came first, or — two titles — goes to the shorter («Шрек», not «Шрек 2»).
            var best = null, bestScore = 0
            function consider(kind, item, s, title) {
                if (s > bestScore || (s > 0 && s === bestScore && kind === "title" && best.kind === "title"
                                      && title.length < best.title.length)) {
                    best = { kind: kind, item: item, title: title }; bestScore = s
                }
            }
            var all = Catalog.byType("movie").concat(Catalog.byType("series"))
            for (var i = 0; i < all.length; i++)
                consider("title", all[i], Math.max(KidsMode.titleScore(query, String(all[i].title || "")),
                                                   KidsMode.titleScore(query, String(all[i].origTitle || ""))),
                         String(all[i].title))
            var songs = KidsMode.songs
            for (var j = 0; j < songs.length; j++)
                consider("songs", songs[j], KidsMode.titleScore(query, String(songs[j].title || "")), String(songs[j].title))
            var chans = KidsMode.channels
            for (var c = 0; c < chans.length; c++) {
                var vids = chans[c].items || []
                if (vids.length === 0) continue
                consider("channel", chans[c], KidsMode.titleScore(query, String(chans[c].title || "")), String(chans[c].title))
                for (var v = 0; v < vids.length; v++) {
                    var vs = KidsMode.titleScore(query, String(vids[v].title || ""))
                    if (vs >= 2) consider("video", vids[v], vs, String(vids[v].title))
                }
            }
            // A title off the kids list (KidsMode.askable — names only) that answers better than anything of the
            // child's: Трой asks the grown-ups. A tie stays with the child's own.
            var asked = null, askedScore = 0
            var able = KidsMode.askable
            for (var a = 0; a < able.length; a++) {
                var sc = Math.max(KidsMode.titleScore(query, String(able[a].title || "")),
                                  KidsMode.titleScore(query, String(able[a].orig || "")))
                if (sc > askedScore || (sc > 0 && sc === askedScore && String(able[a].title).length < String(asked.title).length)) {
                    asked = able[a]; askedScore = sc
                }
            }
            if (asked !== null && askedScore > bestScore) return win.kidsAsk(asked)
            if (best === null) return { handled: false }   // nothing of the child's: the agents (they cannot open others here)
            if (best.kind === "songs") {
                win.playKidsSongs(best.item)
                return { handled: true, k: "music", line: "«" + best.title + "»", ok: true }
            }
            if (best.kind === "channel" || best.kind === "video") {
                win.playKidsVideo(best.kind === "channel" ? best.item.items[0] : best.item)
                return { handled: true, k: "film", line: "«" + best.title + "»", ok: true }
            }
            win.kidsPlayTitle(String(best.item.id))
            return { handled: true, k: "film", line: "«" + best.title + "»", ok: true }
        }
        return { handled: false }
    }
    // A kids title's page for a moment, then its main button (kidsPlayLater): «Трой, включи Блуи», «Можно!» → «Смотреть».
    function startKidsPlayback(entry, from) {
        win.searchOpen = false
        win.titleFromSearch = false
        win.pip = false
        if (from !== "player") win.playerReturn = from
        win.playerEntry = entry
        win.titleId = entry.id
        win.screen = "player"
    }
    function offerKidsPlayback(entry,from) {
        var preview=win.page(kidsPreviewLoader)
        preview.open(entry,from)
    }
    function kidsPlayTitle(id) {
        win.searchOpen = false; win.pip = false; win.titleFromSearch = false
        win.screen = "title"; win.titleId = id
        kidsPlayLater.tid = id
        kidsPlayLater.restart()
    }
    // «Трой, включи Шрека» for a title off the kids list, {id, title, verdict} of KidsMode.askable. He asks the grown-ups
    // (their phone, «Просьбы» in the kids settings) and says so — out loud: the child may not read. A title they said no
    // to, or «не сегодня» today, or one asked already, is answered at once and nobody is asked again.
    function kidsAsk(t) {
        var name = "«" + String(t.title) + "»"
        function card(k, v, line, say, ok) { return { handled: true, k: k, "var": v, line: line, say: say, ok: ok } }
        if (t.verdict === "deny")
            return card("lock", "no", name + " — нельзя", "Взрослые сказали, что " + name + " пока нельзя. Давай выберем другой мультик!", false)
        var st = KidsMode.askState(String(t.id))
        if (st === "later")
            return card("lock", "no", name + " — не сегодня", "Взрослые сказали, что " + name + " сегодня не смотрим. Спроси завтра!", false)
        if (st === "open")
            return card("bell", "", "Ждём ответа взрослых", "Я уже спросил про " + name + ". Ждём, что скажут взрослые!", true)
        var open = 0
        for (var i = 0; i < KidsMode.asks.length; i++) if (KidsMode.asks[i].state === "open") open++
        if (open >= 5)
            return card("bell", "", "Ждём ответа взрослых", "Я уже много спросил у взрослых. Давай подождём, что они скажут!", false)
        KidsMode.ask(String(t.id))
        return card("bell", "", "Спрашиваю взрослых", "Спрошу у взрослых про " + name + ". Как ответят — скажу!", true)
    }
    // «Трой, включи Блуи»: its page for a moment, then the main button — the episode to go on with, or the film.
    Timer {
        id: kidsPlayLater
        property string tid: ""
        interval: 1200
        onTriggered: if (KidsMode.active && win.screen === "title" && win.titleId === tid) { var kt = win.page(kidsTitleLoader); kt.refresh(); kt.playMain() }
    }
    // A title refused in kids mode (Home Assistant's script found one outside the kids list): its script presses
    // «OK» 3 s later to start the page it opened — on the kids Home that would start whatever card has the focus.
    property double kidsRefusedAt: 0
    Timer { id: deepLinkDefer; interval: 1200; repeat: false; onTriggered: TvHome.deliverPendingLink() }

    // «Трой, пауза» and the player's other voice commands (Haiku::mediaCommand, VoiceMedia.h): done here with
    // no agent and no voice — his card shows a glyph instead. The remote's own transport keys do the same
    // (mediaKey), and no chrome comes up: the card is the answer. Returns what was done for the card,
    // {handled, ok, done, music, ms}; handled:false without a player — the phrase then goes to the agents,
    // which know about the rest of the house («стоп» to the vacuum…). The second batch — subtitles, the dub,
    // the speed, the sleep timer, «сколько осталось», «что за песня», «запомни» — is the players' own
    // voiceExtra(cmd, ms, target, dir, rate).
    property var lastVoiceSeek: null
    function voiceMedia(cmd, ms, target, dir, rate, gen, followUp) {
        var p = playerLoader.item
        if (cmd === "autoSkip") {
            if (playerLoader.active && p && !win.ambientOn && typeof p.voiceExtra === "function") {
                var ax = p.voiceExtra(cmd, ms || 0, target || "", dir || 0, rate || 0)
                if (ax && ax.handled) { ax.music = p.isMusicPlayer === true; return ax }
            }
            if (win.screen === "title" && !win.audioTitle && !KidsMode.active && win.titleId !== "") {
                var tt = Catalog.title(win.titleId) || {}
                if (tt.type === "series") {
                    var nextOn = dir > 0 ? true : dir < 0 ? false : !Settings.skipIntroFor(win.titleId)
                    Settings.setShowSkipIntro(win.titleId, nextOn)
                    return { handled: true, ok: true, done: "autoSkip", on: nextOn, label: String(tt.title || "") }
                }
            }
            return { handled: true, ok: false, done: "autoSkip", label: "Откройте сериал, чтобы настроить автоперемотку" }
        }
        if (cmd === "sponsor") {
            if (!playerLoader.active || !p || win.ambientOn || p.isClip !== true)
                return { handled: true, label: "Откройте ролик YouTube в UmediaPlus" }
            if (p.opening || p.nowDurationMs <= 0)
                return { handled: true, label: "Видео ещё загружается" }
            const entry = p.entry
            const requestedMs = p.nowPositionMs
            YouTube.sponsorSegments(String(entry.id).slice(4), function (ok, segments, error) {
                if (!Haiku.isCurrentCommand(gen) || !playerLoader.active || playerLoader.item !== p
                        || win.ambientOn || p.entry !== entry || p.opening) {
                    Haiku.sponsorSkipResult(gen, false, "Видео сменилось")
                    return
                }
                const result = ok ? p.skipSponsor(segments, requestedMs) : { ok: false, line: error }
                Haiku.sponsorSkipResult(gen, result.ok, result.line)
            })
            return { handled: true, pending: true }
        }
        // No active film/music player (e.g. screensaver closed the player, or on Home):
        // an explicit «Трой, продолжи / продолжим / продолжай» resumes the last watch in the active profile.
        if (!(playerLoader.active && p) || win.ambientOn) {
            if (cmd === "resume" && followUp !== true && !win.troyResultVisible) {
                var next = win.voiceResumeTarget()
                if (next) {
                    if (KidsMode.active) {
                        if (KidsMode.blocked) return { handled: false }
                        var wasAmbientK = win.ambientOn
                        Launcher.poke()
                        win.saverForced = false
                        if (wasAmbientK) win.stopAmbient(false, "voice-resume")
                        var kidsOpen = function () { win.offerKidsPlayback({ id: next.id, s: next.s || 0, e: next.e || 0 }, "home") }
                        if (wasAmbientK) Qt.callLater(kidsOpen)
                        else kidsOpen()
                    } else {
                        var wasAmbient = win.ambientOn
                        Launcher.poke()
                        win.saverForced = false
                        if (wasAmbient) win.stopAmbient(false, "voice-resume")
                        if (wasAmbient) Qt.callLater(function () { win.openSaverNext(next) })
                        else win.openSaverNext(next)
                    }
                    return { handled: true, ok: true, done: "resume", music: false, ms: 0 }
                }
            }
            return { handled: false }
        }
        var music = p.isMusicPlayer === true
        var playing = p.nowPlaying === true
        if (cmd === "onward") cmd = playing ? "next" : "resume"   // a bare «дальше»
        if (cmd === "halt") { if (!playing) return { handled: false }; cmd = "pause" }   // «стоп», «хватит»
        var r = { handled: true, ok: true, done: cmd, music: music, ms: 0 }
        if (cmd === "pause") p.mediaKey(Qt.Key_MediaPause)
        else if (cmd === "resume") p.mediaKey(Qt.Key_MediaPlay)
        else if (cmd === "next") { if (p.hasNext || p.hasNextMovie === true || p.clipRadio === true) p.goNext(); else r.ok = false }
        else if (cmd === "prev") {
            if (music) { if (p.prevTarget === null) r.done = "restart"; p.goPrev(true) }   // none before: this one again
            else {
                // The video player knows no previous episode; within the season it is simply e − 1.
                var e = win.playerEntry || {}
                if ((e.e || 0) > 1) { p.saveProgress(true); p.nextEp(e.s || 1, e.e - 1) }
                else r.ok = false
            }
        }
        else if (cmd === "seek") {
            lastVoiceSeek = {key:JSON.stringify([win.playerEntry.id,win.playerEntry.s||0,win.playerEntry.e||0]), pos:p.nowPositionMs, at:DebugRelay.clockMs()}
            p.jumpNow(ms); r.ms = ms
        } else if (cmd === "undoSeek") {
            const saved = lastVoiceSeek
            if (!saved || DebugRelay.clockMs() - saved.at > 60000 || saved.key !== JSON.stringify([win.playerEntry.id,win.playerEntry.s||0,win.playerEntry.e||0]))
                return {handled:true,ok:false,done:"undoSeek",label:"Недавней перемотки нет"}
            lastVoiceSeek = null
            r.done = "seek"; r.ms = saved.pos - p.nowPositionMs; p.jumpNow(r.ms)
        }
        else if (cmd === "restart") {
            if (music) p.restartTrack()
            else { p.mediaKey(Qt.Key_MediaPrevious); if (!playing) p.mediaKey(Qt.Key_MediaPlay) }
        }
        else if (cmd === "skip") {
            if (music) { r.done = "next"; if (p.hasNext) p.goNext(); else r.ok = false }
            else if (p.skipKind !== "" && target !== "credits") p.skipIntro()   // the title sequence or the recap
            else if (p.hasNext && (target === "credits" || (p.remainingMs >= 0 && p.remainingMs < 8 * 60000))) {
                r.done = "next"; p.goNext()                                     // the credits: on to the next one
            }
            else r.ok = false
        }
        else if (cmd === "close") { win.pip = false; win.leavePlayer() }
        else if (typeof p.voiceExtra === "function") {
            var x = p.voiceExtra(cmd, ms || 0, target || "", dir || 0, rate || 0)
            if (!x || !x.handled) return { handled: false }
            x.music = music
            return x
        }
        else return { handled: false }
        return r
    }

    // A tile in the TV launcher's "continue watching" row was clicked (umediaplus://title/<id>?s=&e=).
    // With an episode it goes straight into playback — that is the whole point of the row, and making
    // the viewer press play again on the title page would defeat it. Without one (a film, or a link
    // with no episode) it opens the title page and lets them choose. Home Assistant's "resume"
    // (remote queue) comes the same way.
    // «Клип ↔ Музыка» — the players' swap pill, like YouTube Music's Song/Video switch: the same song as its
    // clip in the video player, or the clip's song in the music player, from about the same second (a clip's
    // intro may shift it a little). One gateway search (the voice's own: searchClip / searchMusic, req
    // "ui:swap" — no troy_music for HA); Back still goes where the first player would have gone.
    property int swapPosMs: 0
    property bool swapBusy: false
    function swapToClip(query, posMs) {
        if (win.swapBusy || String(query).trim() === "") return
        win.swapBusy = true
        win.swapPosMs = posMs > 3000 ? posMs : 0
        RemoteRelay.searchClip({ req: "ui:swap", query: String(query) })
    }
    Connections {
        target: Settings
        function onUseGatewayChanged() { AudioTools.refresh() }
        function onServerIpChanged() { AudioTools.refresh() }
    }
    function swapToSong(query, posMs) {
        if (win.swapBusy || String(query).trim() === "") return
        win.swapBusy = true
        win.swapPosMs = posMs > 3000 ? posMs : 0
        RemoteRelay.searchMusic({ req: "ui:swap", query: String(query), kind: "" })
    }
    function openRecognizedSong(info) {
        if (!info) return
        var ref = String(info.ytMusicRef || "")
        if (ref !== "") {
            var title = String(info.ytMusicTitle || "")
            if (title === "") {
                var a = String(info.artist || ""), t = String(info.title || "")
                title = a !== "" && t !== "" ? (a + " — " + t) : (t || a)
            }
            var poster = String(info.ytMusicPoster || info.cover || "")
            Catalog.rememberTitle({ id: ref, title: title, poster: poster, type: "movie", source: "ytmusic" })
            var back = win.playerReturn
            win.pip = false
            win.playerEntry = { id: ref, s: 1, e: 1, title: title, poster: poster, type: "movie", posMs: 0 }
            win.titleId = ref
            win.playerReturn = back
            win.screen = "player"
            return
        }
        var q = String(info.query || ((info.artist || "") + " " + (info.title || ""))).trim()
        if (q !== "") win.swapToSong(q, 0)
    }
    function swapFailed(text) {
        win.swapBusy = false
        var p = playerLoader.item
        if (p && typeof p.toast === "function") p.toast(text)
    }
    // Back, «Трой, закрой» and stop all return to the source list. A series returns to its episode
    // list, and Kids mode keeps its own title pages.
    function leavePlayer() {
        var p = playerLoader.item
        var e = win.playerEntry || {}
        var backAt = p && p.backPressedMs > 0 && DebugRelay.clockMs() - p.backPressedMs < 2000 ? p.backPressedMs : 0
        if (backAt) Qt.callLater(function() {
            if (win.screen === "home" && !win.searchOpen) DebugRelay.backToFocus(homeScreen,backAt)
        })
        var ret = win.playerReturn
        var film = !!p && p.isSeries === false && p.isMusicPlayer !== true && p.ambient !== true
        if (ret === "title" && film && !e.trailer && !KidsMode.active && !win.audioTitle && String(e.id) === win.titleId) {
            win.screen = "home"
            const restore = win.titleFromSearch && !win.pip
            win.titleFromSearch = false
            if (restore) win.openSearch("restore")
            return
        }
        win.screen = ret
        if (e.youtubeFromSearch === true && !win.pip) win.openSearch("restore")
    }
    function openEpisode(id, season, episode, playMovie, returnTo) {
        if (KidsMode.active && (episode>0 || playMovie)) { win.offerKidsPlayback({id:id,s:season,e:episode},"home"); return }
        win.searchOpen = false
        win.titleFromSearch = false
        win.pip = false
        if (episode > 0 || playMovie) {
            // Carry the display metadata, not just the ids. The tiles in that row are built
            // from watch history, and history routinely holds shows the CATALOG does not — a
            // umedia series opened from search, say. PlayerScreen resolves its title/poster
            // catalog-first with the entry as the only fallback, so an id-only entry would open
            // the player with a blank header and hand the media session an untitled stream.
            var e = { id: id, s: season, e: episode }
            var p = ProgressStore.latestForEpisode(id, season, episode, Settings.profileName)
            if (p && p.title !== undefined && p.title !== "") {
                e.title = p.title
                if (p.poster !== undefined) e.poster = p.poster
                if (p.year !== undefined) e.year = p.year
                if (p.type !== undefined) e.type = p.type
            }
            // …and the tconst, which the player writes back with every save (the gateway's episode
            // overlay and direct mode's TMDB lookups key on it for a show opened by a umedia ref).
            if (p && p.imdbId !== undefined && p.imdbId !== "") e.imdbId = p.imdbId
            win.playerReturn = returnTo || "title"
            win.playerEntry = e
            win.titleId = id
            win.screen = "player"
        } else {
            // screen BEFORE titleId — assigning tid runs TitleScreen's blocking resolve, and with
            // the old order the app sat on the previous screen looking dead until it finished.
            win.screen = "title"
            win.titleId = id
        }
    }
    Connections {
        target: TvHome
        function onOpenTitle(id, season, episode) { win.openEpisode(id, season, episode) }
        function onHomeKey() { win.goHome() }
    }
    // The remote's «Домой» (UmpKeys / the keys service, the owner 06.11.2026: «чтобы она открывала главную страницу, а не
    // главный экран ТВ»): Home on its «Главная» tab, whatever is on screen. A film closes as on Back (its position
    // saved); music — and whatever already plays in the corner — goes on in the corner (PiP); the screensavers go.
    function goHome(tab) {
        var p = playerLoader.item
        var music = playerLoader.active && !!p && p.isMusicPlayer === true && !win.ambientOn
        DebugRelay.mark("remote: " + (tab ? "open tab " + tab : "Домой → Home") + " (screen " + win.screen + (music ? ", the music goes on in the corner" : "") + ")")
        Launcher.poke()
        if (win.ambientOn) win.stopAmbient(false, "home")
        win.saverForced = false
        win.searchOpen = false
        win.titleFromSearch = false
        win.pip = music || (win.pip && playerLoader.active)   // a mini-player already in the corner stays there
        win.screen = "home"
        homeScreen.goHomeTab(tab)
    }

    // ---- the launcher: screensaver, Трой's eyes ------------------------------------------------
    // A film playing on screen (not paused): no screensaver over it.
    readonly property bool filmRunning: win.screen === "player" && playerLoader.item !== null
                                        && playerLoader.item !== undefined && playerLoader.item.nowPlaying === true
                                        && !win.ambientOn   // the video screensaver is the saver, not a film
    // …and of those, a picture on screen — a film, a series, a clip — not the music player: Трой's pictures for his
    // answers (APK 75) never cover it.
    readonly property bool videoRunning: filmRunning && playerLoader.item.isMusicPlayer !== true
    onVideoRunningChanged: Haiku.setVideoPlaying(videoRunning)
    // The video screensaver playing, its sound in the room: Ear wants more from the name over it (Haiku.setSaverPlaying).
    readonly property bool saverSounding: win.ambientOn && playerLoader.item !== null && playerLoader.item !== undefined
                                          && playerLoader.item.nowPlaying === true
    onSaverSoundingChanged: Haiku.setSaverPlaying(saverSounding)

    // ---- the video screensaver (APK 63) ----------------------------------------------------------------
    // Calm footage — a train from the cab, a fireplace, a reef — instead of the photographs once nobody has
    // touched anything for saverMinutes: the ordinary video player in its `ambient` mode (PlayerScreen), so
    // the TV's one video plane and ExoPlayer stay in the hands of the code that already owns them. Only from
    // a screen with no player on it (a paused film or music in PiP keeps the photographs); any key, or a
    // remote command that needs the screen, pokes the Launcher, and that ends it (talking to Трой does not —
    // quietCommand below). A stream that fails sends the photographs back
    // for half an hour. «screensaver {video:false}» from the remote turns it off for good (and true on).
    Core.Settings { id: saverSettings; category: "launcher"; property bool saverVideo: true
                    property int playerIdleMinutes: 10; property int musicIdleMinutes: 60 }   // closeIdlePlayer
    readonly property bool ambientOn: win.screen === "player" && win.playerEntry !== null && win.playerEntry !== undefined
                                      && win.playerEntry.ambient === true
    property string ambientReturn: "home"
    readonly property bool saverDue: (Launcher.idle && win.playbackSettled
                                      && !(playerLoader.item && playerLoader.item.verificationOpen === true)) || win.saverForced
    property bool ambientBlocked: false                 // a stream failed: the photographs for 30 min
    Timer { id: ambientUnblock; interval: 30 * 60 * 1000; onTriggered: win.ambientBlocked = false }
    readonly property bool ambientPossible: saverSettings.saverVideo && !win.ambientBlocked && win.screen !== "player"
                                            && !win.pip && !playerLoader.active
    // Deferred: switching screens from inside the change of a binding the switch feeds (ambientPossible reads
    // win.screen) is a binding loop, and it let a restart record «player» as the screen to return to.
    onSaverDueChanged: if (saverDue) Qt.callLater(win.startAmbient)
    onAmbientPossibleChanged: if (ambientPossible && saverDue) Qt.callLater(win.startAmbient)   // the next ride, the 30 min over
    function startAmbient() {
        if (win.ambientOn || !win.ambientPossible || !win.saverDue) return
        win.ambientReturn = win.screen
        win.searchOpen = false
        win.playerReturn = win.screen
        win.playerEntry = win.ambientEntry()
        win.screen = "player"
    }
    function ambientEntry(offline, retryLocal) {
        if (offline || !Streams.gateway() || UmediaDirect.active || !Wanted.reachable) {
            var local = String(StandbyClip.local())
            if (local) {
                win.ambientAt = Date.now()
                return {id:"standby_local",url:local,ambient:true,offlineSaver:true,noSave:true,
                        title:"Домашняя заставка",s:0,e:0,startMs:0,credit:"",saverNext:win.saverNext()}
            }
        }
        var v = saver.pickVideo(retryLocal === true)
        DebugRelay.mark("ambient: " + v.id + " (" + v.theme + ") from " + Math.round(v.posMs / 60000) + " min"
                        + (v.url ? " of its piece on the HDD" : ""))
        win.ambientAt = Date.now()
        var e = { id: "ytv_" + v.id, s: 0, e: 0, title: v.title, theme: v.theme, ambient: true, noSave: true,
                  startMs: v.posMs, credit: v.title + "  ·  " + v.by + ", YouTube", saverNext: win.saverNext() }   // startMs: exact, never «watched → from the top»
        if (v.url) { e.url=v.url; e.localRemainingMs=Math.max(0,v.lengthMs-v.posMs) }   // a piece in the HDD library: PlayerScreen plays the URL as it is, nothing to resolve
        return e
    }
    // A ride is over. The HDD's pieces last minutes, not hours: the next one comes in the same player (as
    // «поменяй заставку» does), not by closing it and opening another — that flashed the page underneath.
    // A piece that would not play hands over to the streams instead of the photographs.
    function ambientNext(failed) {
        if (!win.ambientOn) return
        if (win.playerEntry && win.playerEntry.offlineSaver) {
            if (failed || !win.saverDue) { win.stopAmbient(failed, "local standby"); return }
            // A new entry restarts the local loop through the normal player.
            win.playerEntry = Object.assign({},win.ambientEntry(),{loop:Date.now()})
            return
        }
        var fromDisk = !!(win.playerEntry && win.playerEntry.url)
        var broken = failed || (Date.now() - win.ambientAt < 60000 && (!fromDisk || win.playerEntry.localRemainingMs>65000))   // «ended» in its first minute: it never played
        if (broken && !fromDisk) { win.playerEntry = win.ambientEntry(true); return }
        if (broken) saver.libraryFailed(String(win.playerEntry.id).replace(/^ytv_/, ""), win.playerEntry.url)
        else if (!win.saverDue) { win.stopAmbient(false, "ended"); return }
        DebugRelay.mark("ambient: " + (broken ? "the piece failed" : "ended") + ", the next ride")
        win.playerEntry = win.ambientEntry(false,broken && fromDisk)
    }
    property double ambientAt: 0
    // «Продолжить смотреть» on both savers (APK 65, the owner 20.10.2026): Home's first continue card — films and
    // series only, music never gets there. OK on the remote while a saver shows opens it, like OK on that card;
    // the Launcher eats the key (saverKey), the poke right after it ends the saver, then the player opens.
    function saverNext() {
        var l = homeScreen.continueList
        return (l && l.length > 0 && l[0] && l[0].id) ? Object.assign({}, l[0]) : null
    }
    // Newest resumable watch from real history in the active profile (skips placeholder catalog items and finished movies).
    function voiceResumeTarget() {
        var rec = ProgressStore.recentPerTitle(1, Settings.profileName)
        if (!rec.length) return null
        if (homeScreen._continueStale) homeScreen._catchUpContinue()
        var l = homeScreen.continueList
        if (!l || !l.length) return null
        for (var i = 0; i < l.length; i++) {
            var c = l[i]
            if (!c || !c.id) continue
            var isSeries = c.type === "series" || (c.s || 0) > 0
            if (!isSeries && ProgressStore.isWatched({ positionMs: c.posMs || 0, durationMs: c.durMs || 0, progress: c.progress || 0 }))
                continue
            return Object.assign({}, c)
        }
        return null
    }
    function openSaverNext(c) {
        DebugRelay.mark("saver: OK — continue " + c.id + " s" + (c.s || 0) + "e" + (c.e || 0))
        win.saverForced = false
        win.searchOpen = false
        win.titleFromSearch = false
        win.pip = false
        win.playerReturn = "home"
        win.playerEntry = c
        win.screen = "player"
        win.titleId = c.id
    }
    // ---- «Трой, покажи квартиру»: the flat in 3D (APK 80) ---------------------------------------------------
    // The PC draws it (tools/troy_3d: Chrome on the GPU, a camera director, H.264 → HLS in the gateway's
    // /show/kv3d/) and sends `kv3d {op: "open", url, title, req}`; the ordinary video player plays the live
    // stream in its kv3d mode (PlayerScreen). A film or music it covers comes back when the 3D closes.
    // Answered to HA with troy_show {req, ok, phase: "3d" | "3d-closed"} — script.kvartira_3d waits for it.
    readonly property bool kv3dOn: win.screen === "player" && win.playerEntry !== null && win.playerEntry !== undefined
                                   && win.playerEntry.kv3d === true
    property var kv3dPrev: null
    function handle3d(a) {
        var req = String(a.req || "")
        if (String(a.op || "open") === "close") {
            if (win.kv3dOn && (!a.scene || win.playerEntry.scene === a.scene)) win.close3d()
            Haiku.fireEvent("troy_show", { req: req, ok: true, phase: "3d-closed" })
            return
        }
        var url = String(a.url || "")
        if (url === "") { Haiku.fireEvent("troy_show", { req: req, ok: false, phase: "error", error: "no url" }); return }
        if (url.indexOf("http://") !== 0 && url.indexOf("https://") !== 0)
            url = "http://" + Settings.serverIp + ":8770/" + url.replace(/^\/+/, "")
        DebugRelay.mark("kv3d open " + url)
        if (!win.kv3dOn) {
            // a film or music on screen (or shrunk to PiP): it comes back when the 3D closes. The video saver is
            // already gone by now — `kv3d` is no quiet command, onCommand woke the TV before getting here.
            var p = playerLoader.item
            win.kv3dPrev = (playerLoader.active && p && !win.ambientOn)
                         ? { entry: win.playerEntry, ret: win.playerReturn } : null
            if (!win.kv3dPrev) win.playerReturn = win.screen === "player" ? win.ambientReturn : win.screen
        }
        if (showLoader.item && showLoader.item.opened) showLoader.item.handle({ kind: "close" })
        win.searchOpen = false
        win.pip = false
        // the same player shows the Earth too (APK 82, «Трой, покажи Землю»: Google Earth from the same PC service) —
        // its own title and remote hint come with the command
        if (!(win.kv3dOn && String(win.playerEntry.url) === url))
            win.playerEntry = { id: "kv3d", url: url, title: String(a.title || "Квартира 3D"), hint: String(a.hint || ""),
                                scene: String(a.scene || ""), noSave: true, kv3d: true }
        win.screen = "player"
        Haiku.fireEvent("troy_show", { req: req, ok: true, phase: "3d" })
    }
    function close3d() {
        var prev = win.kv3dPrev
        win.kv3dPrev = null
        DebugRelay.mark("kv3d close" + (prev ? ", back to " + String(prev.entry.id) : ""))
        if (prev && prev.entry) { win.playerReturn = prev.ret; win.playerEntry = prev.entry; win.screen = "player" }
        else win.screen = win.playerReturn
    }
    function stopAmbient(failed, why) {
        if (!win.ambientOn) return
        // A ride that «ends» within its first minute never played (a link that would not open or seek): the
        // next pick would do the same — a yt-dlp run a second. Taken as a failure.
        if (why === "ended" && Date.now() - win.ambientAt < 60000) failed = true
        if (failed) { win.ambientBlocked = true; ambientUnblock.restart() }
        DebugRelay.mark("ambient: off, " + (why || "") + (failed ? " (failed: photographs for 30 min)" : ""))
        win.screen = win.ambientReturn
        win.playerEntry = ({})
        saver.wantTheme = ""
    }
    Connections {
        target: Launcher
        function onIdleChanged() {
            if (Launcher.idle) win.idleFrom = Date.now() - Launcher.saverMinutes * 60000   // the last poke
            if (!Launcher.idle && !win.saverForced) win.stopAmbient(false, "poked")
        }
        function onTouched() { win.wakeFromSaver() }
        function onSaverKey(key) {
            if (key !== Qt.Key_Return && key !== Qt.Key_Enter && key !== Qt.Key_Select) return
            if (playerLoader.active && !win.ambientOn) return   // a paused film or music under the photographs: only wake
            var c = win.saverNext()
            if (c) Qt.callLater(function () { win.openSaverNext(c) })
        }
    }

    // ---- a player nobody uses closes for the video screensaver (the owner, 06.11.2026: «если 10 минут нет
    // никакой активности, полностью выходить из плеера и включать видеозаставку») ----
    // A film or a clip that stands (paused, ended, an error screen) still gets the photographs at saverMinutes;
    // at playerIdleMinutes of the same idle clock it closes as on Back (its place saved, «Продолжить смотреть»
    // keeps it) and, the player gone, ambientPossible opens the video saver (or the photographs stay, now with
    // no player under them, when it is off or failing). Music that stands: after musicIdleMinutes. Talking to
    // Трой counts as someone being around (lastNudge); a kids-mode break, the 3D flat and the forced saver
    // are left as they are. QSettings «launcher/playerIdleMinutes», «launcher/musicIdleMinutes».
    readonly property var idlePlayer: (playerLoader.active && playerLoader.item && !win.ambientOn && !win.kv3dOn
                                       && playerLoader.item.nowPlaying !== true && playerLoader.item.kidsBreak !== true)
                                      ? playerLoader.item : null
    property double idleFrom: 0        // the last poke, as far as Launcher.idle tells
    property double lastNudge: 0       // the last word to Трой (Launcher.nudge does not restart the idle clock over a saver)
    property double playerStoodAt: 0   // playback stopped (in PiP that does not poke the Launcher)
    onIdlePlayerChanged: if (win.idlePlayer) win.playerStoodAt = Date.now()
    function nudgeLauncher() { win.lastNudge = Date.now(); Launcher.nudge() }
    Timer {
        interval: 15000; repeat: true
        running: win.idlePlayer !== null && Launcher.idle && !win.saverForced
        onTriggered: win.closeIdlePlayer()
    }
    function closeIdlePlayer() {
        var p = win.idlePlayer
        if (!p || p.verificationOpen === true || !Launcher.idle || win.saverForced) return
        var music = p.isMusicPlayer === true
        var limit = Math.max(1, music ? saverSettings.musicIdleMinutes : saverSettings.playerIdleMinutes) * 60000
        var idleMs = Date.now() - Math.max(win.idleFrom, win.lastNudge, win.playerStoodAt)
        if (idleMs < limit) return
        DebugRelay.mark("idle " + Math.round(idleMs / 60000) + " min: closing the " + (music ? "music " : "") + "player ("
                        + String(p.nowTitle || "") + (win.pip ? ", PiP" : "") + ") for the video saver")
        win.searchOpen = false
        if (win.pip && win.screen !== "player") win.pip = false   // the corner card goes, the page stays
        else p.back()                                             // as Back: the place saved, the screen returns
    }

    // ---- the screensaver on command: «Трой, открой / поменяй заставку» (the remote's `screensaver`) --------
    // It used to only mark the launcher idle, and the saver waits for playback to settle — so with music
    // playing nothing happened while HA said «Включаю заставку» (20.10 09:29). Now (the owner, 20.10):
    //   music (full screen or PiP) keeps playing under the photographs, with its card in the corner;
    //   a film or a clip is closed (its place is saved as on Back) and the saver opens over the page;
    //   otherwise the calm video, or the photographs if it is off or failing.
    // The forced saver ignores the pokes playback makes at every track change; only a key, a voice command or
    // another remote command ends it. {next: true} — another video / the next photograph («поменяй заставку»).
    // Every call answers HA with a troy_saver event: {req, ok, kind: video|photo, title, music, closed, error}.
    property bool saverForced: false
    function wakeFromSaver() {
        if (!win.saverForced) return
        win.saverForced = false
        win.stopAmbient(false, "poked")
    }
    function forceSaver(arg) {
        var a = (arg && typeof arg === "object") ? arg : {}
        var p = playerLoader.item
        var music = playerLoader.active && p && p.isMusicPlayer === true
        var closed = ""
        if (playerLoader.active && p && !music && !win.ambientOn) {
            closed = String(p.nowTitle || "")
            DebugRelay.mark("saver: closing the player for it (" + closed + ")")
            win.pip = false
            win.screen = win.playerReturn
        }
        // {theme: "fire"} — «включи заставку с камином»: that theme now and for every ride until the saver closes
        // (Screensaver.wantTheme); "" or "any" lets the draw go again. A theme is a video: another ride at once.
        var theme = a.theme === undefined ? null : String(a.theme)
        var badTheme = theme !== null && theme !== "" && theme !== "any" && !saver.themeAllowed(theme)
        if (theme !== null && !badTheme) saver.wantTheme = (theme === "any" ? "" : theme)
        var next = a.next === true || (theme !== null && !badTheme)
        if (next && win.ambientOn) {                      // another ride, in the same player
            win.saverForced = true
            win.playerEntry = win.ambientEntry()
        } else if (next && saver.active) {
            win.saverForced = true
            saver.next()
        } else {
            var wasOn = saver.active || win.ambientOn
            win.saverForced = true
            Launcher.showSaverNow()
            // Reopened (Трой's «поменяй заставку» woke it first): a photograph would come back the same one.
            if (next && !wasOn) Qt.callLater(function () { if (saver.active) saver.next() })
        }
        DebugRelay.mark("saver: forced" + (next ? ", next" : "") + (music ? ", over music" : ""))
        saverAnswer.req = String(a.req || "")
        saverAnswer.closed = closed
        saverAnswer.badTheme = badTheme ? theme : ""
        saverAnswer.restart()
    }
    // What actually came up, a moment later (the video starts in a deferred call, the player closes first).
    Timer {
        id: saverAnswer
        property string req: ""
        property string closed: ""
        property string badTheme: ""
        interval: 600
        onTriggered: {
            var p = playerLoader.item
            var music = !!(p && p.isMusicPlayer === true)
            var ans = { req: req, ok: win.ambientOn || saver.active }
            if (win.ambientOn) {
                ans.kind = "video"; ans.title = String(win.playerEntry.title || "")
                ans.theme = String(win.playerEntry.theme || "")
                ans.themeName = String((saver.themes[ans.theme] || {}).name || "")
            }
            // A theme the saver does not have (or not for a child): what came up is the ordinary draw
            if (badTheme !== "") { ans.unknownTheme = badTheme; ans.themes = Object.keys(saver.themes).filter(saver.themeAllowed) }
            else if (saver.active) { ans.kind = "photo"; saver.wantTheme = "" }   // the photographs have no themes
            else ans.error = "Заставка не открылась."
            if (music) ans.music = String(p.nowTitle || "")
            if (closed !== "") ans.closed = closed
            Haiku.fireEvent("troy_saver", ans)
        }
    }
    // …and a gap between two tracks or episodes is not playback stopping: nowPlaying drops for a moment
    // there, and with nobody touching the remote (Launcher.idle) the saver flashed on and off at every
    // track change of an album. It waits until nothing has played for a few seconds.
    //
    // Playing counts as someone being around: when it stops, the idle clock (saverMinutes) starts over.
    // Nobody touches the remote during an album, so Launcher.idle had long been true by then, and the
    // saver dropped over the music player 4 s after any stop — a pulled track's error screen, the end
    // of a playlist — before anyone could see what had happened («заставка выкидывает из музыки»).
    // Poked here, while playbackSettled is still false, so the saver cannot flash in between.
    property bool playbackSettled: true
    onFilmRunningChanged: {
        if (filmRunning) { playbackGap.stop(); playbackSettled = false }
        else { Launcher.poke(); playbackGap.restart() }
        Haiku.setPlayerPlaying(filmRunning)   // Трой Ear (CTX): an unknown voice over a film needs more
    }
    Timer { id: playbackGap; interval: 4000; onTriggered: win.playbackSettled = true }
    // What is on screen, in words — sent along with the picture when Трой is asked about the screen.
    function screenContext() {
        function mmss(ms) { var t = Math.max(0, Math.floor((ms || 0) / 1000)); var m = Math.floor(t / 60); return m + ":" + ("0" + (t % 60)).slice(-2) }
        var parts = []
        if (saver.active) parts.push("на экране заставка UmediaPlus: фотография дня с Wikimedia Commons и часы")
        if (win.ambientOn) parts.push("на экране заставка UmediaPlus: спокойное видео «" + String(win.playerEntry.title || "") + "» без звука и часы")
        if (win.searchOpen) parts.push("открыт поиск UmediaPlus")
        if (win.kv3dOn)
            parts.push("на экране 3D-модель квартиры (Трой 3D): камера показывает то, что просили, — комнату, вещь или трубы")
        else if (win.screen === "player" && playerLoader.item && !win.ambientOn) {
            var pl = playerLoader.item
            var e = win.playerEntry || {}
            if (pl.isMusicPlayer === true)   // «трек — исполнитель», not «1 сезон, 3 серия»
                parts.push("в UmediaPlus играет музыка: «" + (pl.nowTitle || "") + "»"
                           + ", " + mmss(pl.nowPositionMs) + " из " + mmss(pl.nowDurationMs)
                           + (pl.nowPlaying ? "" : ", на паузе"))
            else
            parts.push("в UmediaPlus идёт «" + (pl.nowTitle || "") + "»"
                       + ((e.s || 0) > 0 ? ", " + e.s + " сезон, " + e.e + " серия" : "")
                       + ", " + mmss(pl.nowPositionMs) + " из " + mmss(pl.nowDurationMs)
                       + (pl.nowPlaying ? "" : ", на паузе"))
        } else if (win.screen === "title") {
            var t = Catalog.title(win.titleId)
            if (win.audioTitle)
                parts.push("страница " + (String(win.titleId).indexOf("ytm_pl_") === 0 ? "плейлиста" : "альбома")
                           + " «" + (t.title || "") + "» в UmediaPlus")
            else
            parts.push("страница " + (t.type === "series" ? "сериала" : "фильма") + " «" + (t.title || "") + "» в UmediaPlus")
        } else if (win.screen === "youtube") {
            var yt = win.page(ytLoader).topPage
            var ytKind = yt.kind === "channel" ? "канала" : yt.kind === "playlist" ? "плейлиста" : "видео"
            parts.push("страница " + ytKind + " YouTube «" + (yt.title || "") + "» в UmediaPlus")
        } else if (win.screen === "settings") {
            parts.push("настройки UmediaPlus")
        } else if (win.screen === "wanted") {
            parts.push("список «Желаемое» UmediaPlus: фильмы и сериалы, которых нет ни в Umedia, ни на HDD, и их загрузка на HDD")
        } else if (win.screen === "home" && KidsMode.active) {
            parts.push("детский режим UmediaPlus: главный экран с мультиками")
        } else if (win.screen === "home") {
            var labels = { home: "главная", movies: "фильмы", series: "сериалы", my: "моё", music: "музыка", youtube: "YouTube", apps: "приложения" }
            parts.push("главный экран UmediaPlus, раздел «" + (labels[homeScreen.section] || homeScreen.section) + "»")
        }
        return parts.join("; ")
    }
    // Трой's card itself is native (UmpTroy.java, driven by Haiku) — above Qt.
    // A picture, forecast or 3D view requested during Live gets the screen until it closes.
    readonly property bool troyResultVisible: win.kv3dOn || !!(showLoader.item && showLoader.item.opened)
                                              || !!(weatherLoader.item && weatherLoader.item.opened)
    onTroyResultVisibleChanged: Haiku.setLiveResultVisible(troyResultVisible)
    // Talking to him does not end the screensaver (the owner, 21.10.2026: «тебе не надо выходить с заставки, когда
    // ты с нами общаешься»): his card, glyph or spoken answer shows over it. Only what needs the screen — a title,
    // music, an app, a chart, the phone's D-pad — comes back here from HA as a remote command, and that wakes it.
    // Kids mode (docs/27-kids-mode.md): KidsMode swapped profileName in the settings — re-notify the
    // Settings singleton's readers and trade the catalog for this viewer's. Entering also closes what
    // the grown-up had open: a film would otherwise keep playing under the kids profile.
    // Kids screen time (stage 4): a film playing in kids mode is what counts — not the video screensaver,
    // not a paused film, not the shelves.
    readonly property bool kidsWatching: KidsMode.active && win.screen === "player" && !win.ambientOn
                                         && playerLoader.item !== null && playerLoader.item.nowPlaying === true
    onKidsWatchingChanged: KidsMode.setWatching(kidsWatching)
    // «Что смотрели» (the grown-ups' report): what the ticks name — the title as the player shows it, and the episode.
    readonly property var kidsWhat: KidsMode.active && win.screen === "player" && playerLoader.item !== null
                                    && playerLoader.item !== undefined && playerLoader.item.entry !== undefined
        ? ({ id: String(playerLoader.item.entry.id || ""), name: String(playerLoader.item.tTitle || ""),
             poster: String(playerLoader.item.tPoster || ""), s: playerLoader.item.entry.s || 0, e: playerLoader.item.entry.e || 0 })
        : ({})
    onKidsWhatChanged: KidsMode.setWatchingWhat(kidsWhat)
    // «Сам включается»: the schedule's window opening leaves the TV to whoever uses it — the remote within the
    // launcher's idle minutes, a film or music playing (the video screensaver is nobody).
    Binding {
        target: KidsMode; property: "inUse"
        value: !Launcher.idle || (playerLoader.item !== null && playerLoader.item !== undefined
                                  && playerLoader.item.nowPlaying === true && !win.ambientOn)
    }
    // No title page while nothing may start (bedtime, the day's time up, a break): whichever way it came back — the
    // player's Back after «Перерыв!» returns to where the film was opened — the kids Home, where the reason stands.
    // (A derived property: `onScreenChanged` on the Window never fires, see above.)
    readonly property bool kidsTitleBlocked: KidsMode.active && KidsMode.blocked && win.screen === "title"
    onKidsTitleBlockedChanged: if (kidsTitleBlocked) Qt.callLater(function () { if (win.kidsTitleBlocked) win.screen = "home" })
    Connections {
        target: KidsMode
        // The day's time is up (or it is bedtime): back to the kids Home, where «На сегодня всё» stands.
        // The player leaves by itself (PlayerScreen.kidsTimeCheck), possibly after finishing an episode.
        function onTimeChanged() {
            if (!KidsMode.active || !KidsMode.blocked) return
            win.searchOpen = false
            if (win.screen === "title") win.screen = "home"
        }
        function onActiveChanged() {
            Settings.reread()
            Catalog.switchProfile()
            Haiku.setKids(KidsMode.active)
            if (KidsMode.active) {
                win.searchOpen = false
                win.pip = false
                win.screen = "home"
                Qt.callLater(function () { win.page(kidsHomeLoader).reset() })   // after the catalog swap has drawn the kids shelves
            }
        }
    }
    Connections {
        target: Haiku
        function onCommandHeard(command) { win.nudgeLauncher() }
        // Claude's pictures for his answer (APK 75): the request goes to the PC through the remote queue, and
        // the queue is polled faster while the PC sends the shapes back (`art` below).
        function onArtAsk(a) { RemoteRelay.enqueue("artask", a) }
        function onArtActiveChanged() { RemoteRelay.setFast(Haiku.artActive) }
        // «Трой, погода на неделю / на месяц» (APK 83): the weather screen — it needs the screen, so the saver goes
        function onWeatherScreen(d) {
            Launcher.poke()
            win.wakeFromSaver()
            win.page(weatherLoader).show(d)
        }
    }
    // Remote commands that need no screen: Трой's own (voice set-up, a glyph, a spoken line, a snapshot), the
    // probes, and transport — a pause or the next song under the photographs. Anything else wakes the saver.
    function playRemoteTitle(arg, fromHistory, current) {
        const id=String(arg.id || "")
        if (!id) return
        const title=Catalog.title(id) || {}
        if ((!fromHistory || KidsMode.active) && (title.id===undefined || title.available===false)) {
            if (KidsMode.active) win.kidsRefusedAt=Date.now()
            return
        }
        let episode=Number(arg.e || 0), season=episode ? Number(arg.s || 1) : 0
        if (!fromHistory && !episode && title.type==="series") {
            const saved=homeScreen.continueCandidates.find(function(row){return row.id===id && row.e>0})
            season=saved ? saved.s || 1 : 1
            episode=saved ? saved.e : 1
        }
        if (KidsMode.active) {
            win.offerKidsPlayback({id:id,s:season,e:episode},"home")
            return
        }
        if (current && String(current.entry.id)===id && Number(current.entry.s || 0)===season &&
                Number(current.entry.e || 0)===episode && current.nowDurationMs>0) {
            if (!current.nowPlaying) current.handleRemote("playpause",0)
            Qt.callLater(current.pushNowPlaying)
            return
        }
        if (current) current.saveProgress(true)
        win.openEpisode(id,season,episode,true,fromHistory ? "title" : "home")
    }

    function quietCommand(action, arg) {
        if (action === "photos") return !!arg && arg.op === "close"
        if (action === "music") {
            var c = String((arg && typeof arg === "object" ? arg.cmd : "") || "")
            return c !== "play" && c !== "likes" && c !== "playlist" && c !== "clip" && c !== "video"
        }
        return ["noop", "screensaver", "haiku", "screen", "troydemo", "troyglyph", "troysay", "troyenroll",
                "micprobe", "micwatch", "micstop", "remember", "apps", "sysprobe", "showask", "art", "artask",
                "kv3dask", "kv3dres", "kv3dkey",
                "stop", "playpause", "seek", "vol", "next", "autoSkip"].indexOf(action) >= 0
    }

    Connections {
        target: RemoteRelay
        function onCommand(action, arg) {
            // Older TVs ignore this envelope. Housekeeping must never wake a saver or start a player.
            if (action === "noop" && arg && arg.house_notice) { homeNotices.receive(arg); return }
            if (win.quietCommand(action, arg)) { if (action !== "noop" && action !== "screensaver") win.nudgeLauncher() }
            else { Launcher.poke(); win.wakeFromSaver() }
            var p = playerLoader.item
            var hasPlayer = playerLoader.active && p && !win.ambientOn   // the video saver is nobody's player
            RemoteRelay.beforeTransport(hasPlayer ? p.nowPositionMs : -1)
            // Haiku.uiDone below: while Трой's agent works on a voice command, a player command arriving here is
            // Claude doing it through Home Assistant — his card shows the glyph at once and his spoken «Готово,
            // … на паузе» is skipped. Anything else (the phone remote) it ignores.
            if (action === "stop") { if (hasPlayer) { Haiku.uiDone("close", 0, true); win.pip = false; win.leavePlayer() } }
            else if ((action === "playTitle" || action === "resume") && arg && typeof arg === "object" && arg.id) {
                win.playRemoteTitle(arg, action === "resume", hasPlayer ? p : null)
            } else if (action === "pause" || action === "resume") {
                if (hasPlayer && ((action === "pause") === p.nowPlaying)) p.handleRemote("playpause",0)
                if (hasPlayer && typeof p.pushNowPlaying === "function") Qt.callLater(p.pushNowPlaying)
            }
            else if (action === "play") {                      // #18 cast-a-title: open its page on the TV
                // Kids mode: only a title of the kids catalog on screen — the gateway refuses the rest at
                // playback, but its page (poster, description) is not a child's either.
                if (KidsMode.active && Catalog.title(String(arg)).id === undefined) { win.kidsRefusedAt = Date.now(); return }
                // screen first, THEN titleId — the tid change blocks on the umedia resolve (see onOpenTitle).
                // Close search too: left open, it stays on top of the page and keeps the D-pad.
                win.searchOpen = false
                win.pip = false; win.titleFromSearch = false; win.screen = "title"; win.titleId = String(arg)
            } else if (action === "remember") {                // card of a title the catalog lacks, sent before its "play"
                // A umedia series found outside the catalog and the history (Home Assistant voice search)
                // would otherwise open as a blank page: no name, no episodes, «Смотреть» playing it as a film.
                // Not in kids mode: a title outside the kids catalog is not to be shown to a child at all.
                if (arg && typeof arg === "object" && !KidsMode.active) Catalog.rememberTitle(arg)
            } else if (action === "key") {                     // #38 phone D-pad → on-screen navigation
                if (KidsMode.active && String(arg) === "ok" && Date.now() - win.kidsRefusedAt < 6000) return
                if (kidsPreviewLoader.item && kidsPreviewLoader.item.opened) kidsPreviewLoader.item.remoteKey(String(arg))
                else if (weatherLoader.item && weatherLoader.item.opened) weatherLoader.item.remoteKey(String(arg))   // the weather screen is on top
                else if (showLoader.item && showLoader.item.opened) showLoader.item.remoteKey(String(arg))      // a chart / PDF / code is on top
                else if (win.kv3dOn && p) p.kv3dRemoteKey(String(arg))
                else if (hasPlayer) {
                    if (String(arg) === "ok" && !p.askToFinish && !p.kidsBreak && !p.queueOpen && !p.movieKeyFocus && !p.recognizePopShown) p.handleRemote("playpause", 0)
                    else p.remoteKey(String(arg))
                }
                else if (win.screen === "home" && KidsMode.active) win.page(kidsHomeLoader).remoteKey(String(arg))
                else if (win.screen === "title" && KidsMode.active) win.page(kidsTitleLoader).remoteKey(String(arg))
                else if (win.screen === "home") homeScreen.remoteKey(String(arg))
                else if (win.screen === "title" && win.audioTitle) win.page(albumLoader).remoteKey(String(arg))
                else if (win.screen === "title" && typeof win.page(titleLoader).remoteKey === "function") titleLoader.item.remoteKey(String(arg))
                else if (win.screen === "youtube") win.page(ytLoader).remoteKey(String(arg))
                else if (win.screen === "kidslist") win.page(kidsListLoader).remoteKey(String(arg))
                else if (win.screen === "kidssettings") win.page(kidsSettingsLoader).remoteKey(String(arg))
                else if (win.screen === "wanted") win.page(wantedLoader).remoteKey(String(arg))
            }
            // Microphone probe (MicProbe.h): can the app hear the room through the TV's microphones?
            else if (action === "micprobe") MicProbe.survey(arg)
            else if (action === "micwatch") MicProbe.watch(arg)
            else if (action === "micstop") MicProbe.stop()
            // Voice assistant (Haiku.h): the HA token from the PC, on/off, wake word, {status:true}.
            else if (action === "haiku") Haiku.configure(arg)
            // «Трой, что на экране?» — the picture goes to HA (troy_screen event), HA asks Claude.
            // {mode} overrides the choice ("window" also catches native views such as Трой's card).
            else if (action === "screen")
                Haiku.captureScreen(String(arg && arg.req ? arg.req : ""), win.screenContext(),
                                    arg && arg.mode ? String(arg.mode)
                                    : (win.videoPlane && win.screen === "player" && !win.pip) ? "video" : "")
            // Трой's card through its whole cycle, spoken for real: {heard, answer} optional;
            // {light: "on"|"off"} — the bulb alone (no light is touched); {weather: true} — the weather card;
            // {glyph: {k, var, n, deg, v, u, lvl, ok}, line} — one glyph; {scene: {command, answer}} — what
            // that agent answer would become (a silent scene, or spoken). Nothing in the house is touched.
            else if (action === "troydemo")
                Haiku.demo(arg && typeof arg === "object" ? arg : {})
            // The house tells something by itself (HA automations): the vacuum done or stuck, a leak, the
            // airing over, the doorbell — {glyph, line, hold, sticky, key, at, ttl} or {clear: key}.
            else if (action === "troyglyph")
                Haiku.house(arg && typeof arg === "object" ? arg : {})
            // The PC says something out loud by itself — tools/troy_show: «Инструкцию к … не нашёл» —
            // {text, at, ttl}: like troyglyph, it waits for a conversation to end and is dropped when old.
            else if (action === "troysay") {
                var say = { say: String(arg && typeof arg === "object" ? (arg.text || "") : (arg || "")) }
                if (arg && arg.at) say.at = arg.at
                if (arg && arg.ttl) say.ttl = arg.ttl
                if (say.say !== "") Haiku.house(say)
            }
            // Трой Ear: record a voice on the PC ({op: "start"} by default, {op: "cancel"}). Without the
            // link to the PC Трой says «Нужна связь с ПК». Same as Settings → «Голоса».
            else if (action === "troyenroll")
                Haiku.enroll(arg && typeof arg === "object" ? arg : {})
            // Per-series auto-skip toggle from remote: {id?, enabled: true|false}.
            else if (action === "autoSkip") {
                var asArg = (arg && typeof arg === "object") ? arg : { enabled: String(arg) === "on" || arg === true }
                var asId = String(asArg.id || "")
                if (asId === "" && hasPlayer && p.entry && p.entry.id) asId = String(p.entry.id)
                if (asId === "" && win.screen === "title" && !win.audioTitle) asId = String(win.titleId || "")
                if (asId !== "") {
                    var asOn = asArg.enabled !== undefined ? (asArg.enabled === true) : !Settings.skipIntroFor(asId)
                    Settings.setShowSkipIntro(asId, asOn)
                    if (hasPlayer && typeof p.toast === "function" && p.entry && String(p.entry.id || "") === asId)
                        p.toast(asOn ? "Автопропуск включён для этого сериала" : "Автопропуск выключен для этого сериала")
                }
            }
            // Kids mode from Home Assistant or the phone: {on: true|false, req}. Leaving needs no PIN on this
            // path — the phone and HA are the grown-ups' devices. Answered with troy_kids {req, ok, active}.
            else if (action === "kids") {
                var kon = (arg && typeof arg === "object") ? arg.on === true : String(arg) === "on"
                if (kon) KidsMode.enter()
                else KidsMode.exitTrusted()
                Haiku.fireEvent("troy_kids", { req: String(arg && arg.req ? arg.req : ""),
                                               ok: kon ? KidsMode.active : !KidsMode.active, active: KidsMode.active })
            }
            // A named YouTube request opens the Home tab. Other names and explicit packages launch Android apps.
            // The troy_launch reply goes out before an external launch can pause UmediaPlus.
            else if (action === "launch") {
                var want = arg && typeof arg === "object" ? arg : { name: String(arg) }
                var req = String(want.req || "")
                var name = String(want.name || "").trim()
                if (KidsMode.active) {
                    // No other app in kids mode: they are the whole TV, not the kids list.
                    Haiku.fireEvent("troy_launch", { req: req, ok: false, kids: true, apps: [] })
                } else if (!want.pkg && /^(?:youtube(?:\.com)?|ютуб|ютюб|ютьюб)$/i.test(name)) {
                    if (showLoader.item) showLoader.item.handle({ kind: "close" })
                    if (weatherLoader.item) weatherLoader.item.close(false)
                    win.goHome("youtube")
                    Haiku.fireEvent("troy_launch", { req: req, ok: true, label: "раздел YouTube в UmediaPlus" })
                } else {
                    var hit = want.pkg ? { pkg: String(want.pkg), label: String(want.pkg) } : Launcher.match(name)
                    if (hit && hit.pkg) {
                        Haiku.fireEvent("troy_launch", { req: req, ok: true, label: hit.label })
                        launchLater.pkg = hit.pkg
                        launchLater.restart()
                    } else {
                        Haiku.fireEvent("troy_launch", { req: req, ok: false, apps: Launcher.labels() })
                    }
                }
            }
            // «Трой, включи Queen» — voice music on the native YouTube Music path (InnerTube adapter in
            // the gateway + the ordinary player), the replacement for the removed WebView «Музыка».
            // script.troy_muzyka sends {cmd, query, value, req} and waits for a troy_music event carrying
            // {ok, title} or {ok:false, error}. play/likes/playlist resolve a card via the gateway and
            // open it in onMusicResolved; the transport cmds drive the running player; login/logout/
            // lyrics left with the WebView and say so. EVERY branch answers troy_music — HA times out and
            // tells the user "телевизор не ответил" if one doesn't.
            else if (action === "music") {
                var m = (arg && typeof arg === "object") ? arg : {}
                var mcmd = String(m.cmd || "")
                var mreq = String(m.req || "")
                var noPlayer = { req: mreq, ok: false, error: "Музыка сейчас не играет." }
                // Kids mode: no YouTube Music search, clips or videos (the gateway refuses a kids profile anyway) —
                // only the song playlists a grown-up allowed (stage 6): the one named, or the first.
                if (KidsMode.active && ["play", "likes", "playlist"].indexOf(mcmd) >= 0 && KidsMode.songs.length > 0
                        && !KidsMode.blocked) {
                    var ks = KidsMode.songs, pick = ks[0], pickScore = 0
                    for (var si = 0; si < ks.length; si++) {
                        var sc = KidsMode.titleScore(String(m.query || ""), String(ks[si].title || ""))
                        if (sc > pickScore) { pick = ks[si]; pickScore = sc }
                    }
                    win.playKidsSongs(pick)
                    Haiku.fireEvent("troy_music", { req: mreq, ok: true, kids: true, title: String(pick.title || "") })
                }
                else if (KidsMode.active && ["play", "likes", "playlist", "clip", "video"].indexOf(mcmd) >= 0)
                    Haiku.fireEvent("troy_music", { req: mreq, ok: false, kids: true,
                                                    error: KidsMode.timeState === "break"
                                                           ? "Сейчас перерыв: мультики и песенки " + KidsMode.breakLeftText + "."
                                                           : KidsMode.blocked
                                                           ? "Мультики и песенки на сегодня закончились."
                                                           : KidsMode.songs.length > 0
                                                           ? "В детском режиме — только детские «Песенки» и разрешённые каналы."
                                                           : "В детском режиме музыка и YouTube выключены." })
                else if (mcmd === "play" || mcmd === "likes" || mcmd === "playlist")
                    // likes/«моя музыка» has no signed-in library on anonymous InnerTube — an empty
                    // query makes the gateway answer with the YouTube Music home feed instead.
                    RemoteRelay.searchMusic({ req: mreq, query: String(m.query || ""),
                                              kind: mcmd === "playlist" ? "playlist" : "" })
                // «Трой, включи клип AC/DC»: the music VIDEO, in the video player (onClipResolved).
                else if (mcmd === "clip")
                    RemoteRelay.searchClip({ req: mreq, query: String(m.query || "") })
                // «Трой, покажи видео, как котики спят»: any YouTube video, in the video player (onVideoResolved).
                else if (mcmd === "video")
                    RemoteRelay.searchVideo({ req: mreq, query: String(m.query || "") })
                else if (mcmd === "pause" || mcmd === "resume") {
                    if (hasPlayer && ((mcmd === "pause" && p.nowPlaying) || (mcmd === "resume" && !p.nowPlaying)))
                        p.handleRemote("playpause", 0)
                    if (hasPlayer) Haiku.uiDone(mcmd === "pause" ? "pause" : "play", 0, true)
                    Haiku.fireEvent("troy_music", hasPlayer ? { req: mreq, ok: true, done: mcmd } : noPlayer)
                } else if (mcmd === "next") {
                    if (hasPlayer) { Haiku.uiDone("next", 0, p.hasNext === true || p.hasNextMovie === true || p.clipRadio === true); p.handleRemote("next", 0) }
                    Haiku.fireEvent("troy_music", hasPlayer ? { req: mreq, ok: true, done: "next" } : noPlayer)
                } else if (mcmd === "prev") {
                    // The music player knows the album's previous track; the video player has no such
                    // thing, so there it restarts the current one.
                    if (hasPlayer) {
                        if (p.isMusicPlayer === true) { Haiku.uiDone("prev", 0, true); p.handleRemote("prev", 0) }
                        else { Haiku.uiDone("back", 600000, true); p.handleRemote("seek", -600000) }
                    }
                    Haiku.fireEvent("troy_music", hasPlayer ? { req: mreq, ok: true, done: "prev" } : noPlayer)
                } else if (mcmd === "volume") {
                    if (hasPlayer) p.handleRemote("vol", parseInt(m.value) || 0)
                    Haiku.fireEvent("troy_music", hasPlayer ? { req: mreq, ok: true, done: "volume" } : noPlayer)
                } else if (mcmd === "close") {
                    if (hasPlayer) { Haiku.uiDone("close", 0, true); win.pip = false; win.leavePlayer() }
                    Haiku.fireEvent("troy_music", { req: mreq, ok: true, done: "close" })
                } else if (mcmd === "login" || mcmd === "logout")
                    Haiku.fireEvent("troy_music", { req: mreq, ok: false,
                        error: "Вход в аккаунт больше не нужен — музыка играет без него. Скажи, что включить." })
                else if (mcmd === "lyrics") {
                    if (hasPlayer && p.isMusicPlayer === true && typeof p.toggleLyrics === "function") {
                        var lr = p.voiceExtra("lyrics", 0, "", 0, 0, 0)
                        Haiku.fireEvent("troy_music", { req: mreq, ok: lr.ok !== false, done: "lyrics", on: lr.on === true })
                    } else {
                        Haiku.fireEvent("troy_music", { req: mreq, ok: false, error: "Включите музыку, чтобы открыть текст песни." })
                    }
                }
                else
                    Haiku.fireEvent("troy_music", { req: mreq, ok: false, error: "Неизвестная команда " + mcmd })
            }
            // «Трой, построй график / сделай PDF / покажи код» (tools/troy_show on the PC): its «Строю…» card,
            // then the chart, the PDF's pages or the code — ShowScreen.qml. `showask` is the request HA put in the
            // queue for the PC; the TV has nothing to do with it.
            else if (action === "show") win.page(showLoader).handle(arg && typeof arg === "object" ? arg : {})
            else if (action === "photos" && arg && typeof arg === "object") {
                if (arg.op === "close") {
                    if (showLoader.item) showLoader.item.handlePhotos(arg)
                } else if (/^[0-9a-f]{32}$/.test(String(arg.session || ""))) {
                    if (win.kv3dOn) win.close3d()
                    win.page(showLoader).handlePhotos(arg)
                }
            }
            // The weather screen without a voice command (Claude / HA): {days: 7|14|30, sel, say} — Haiku reads HA and
            // the gateway's month, then onWeatherScreen opens it; {close: true} closes it.
            else if (action === "weather") {
                if (arg && arg.close === true) { if (weatherLoader.item) weatherLoader.item.close(true) }
                else Haiku.forecast(arg && typeof arg === "object" ? arg : {})
            }
            else if (action === "showask") {}
            // «Трой, покажи квартиру» (APK 80): the PC's live 3D of the flat (tools/troy_3d) — {op: "open", url, title, req}
            // or {op: "close"}; kv3dask / kv3dres / kv3dkey are the PC's and Home Assistant's, nothing to do here.
            else if (action === "kv3d") win.handle3d(arg && typeof arg === "object" ? arg : {})
            else if (action === "kv3dask" || action === "kv3dres" || action === "kv3dkey") {}
            // Claude's pictures for Трой's answer, shape by shape from the PC (tools/troy_show/troy_art.py) — to his
            // card; `artask` is the TV's own request to the PC.
            else if (action === "art") Haiku.art(arg && typeof arg === "object" ? arg : {})
            else if (action === "artask") {}
            else if (action === "apps") Launcher.refresh()
            else if (action === "sysprobe") Launcher.probe()
            else if (action === "screensaver") {
                if (arg && typeof arg === "object" && arg.video !== undefined) saverSettings.saverVideo = arg.video === true
                else win.forceSaver(arg)
            }

            // Straight into the player at an episode the caller already knows ({id, s, e}) — Home
            // Assistant resuming a show from the watch history. Same path as a launcher tile, so the
            // player gets the history's title/poster/tconst and no title page has to resolve first.

            // The 3D flat is a live picture of the PC's camera: «пауза» stops the camera's slow orbit (not the
            // stream — a paused live stream falls behind and has to reopen), «дальше» flies to the next room.
            else if (win.kv3dOn && (action === "playpause" || action === "next")) {
                RemoteRelay.enqueue("kv3dkey", { key: action === "next" ? "right" : "ok" })
                Haiku.uiDone(action === "next" ? "next" : "pause", 0, true)
            }
            else if (hasPlayer) {                              // playpause / seek / vol / next routed in the player
                if (action === "playpause") Haiku.uiDone(p.nowPlaying ? "pause" : "play", 0, true)
                else if (action === "seek") {
                    var jump = parseInt(arg) || 0
                    if (jump !== 0) Haiku.uiDone(jump < 0 ? "back" : "fwd", Math.abs(jump), true)
                }
                else if (action === "next") Haiku.uiDone("next", 0, p.hasNext === true || p.hasNextMovie === true || p.clipRadio === true)
                p.handleRemote(action, arg)
            }
        }
        // The YouTube Music card that `music` play/likes/playlist resolved to (RemoteRelay did the
        // gateway search). Open it in the native player and answer HA's troy_music with the title — the
        // old WebView did the same, only it opened the search inside a web page instead.
        function onMusicResolved(result) {
            var r = result || {}
            var mreq = String(r.req || "")
            if (mreq === "ui:swap") {                      // the clip's «Музыка» pill, not the voice
                if (!r.ok || !r.ref || String(r.kind) !== "song") { win.swapFailed("Песня не нашлась"); return }
                Catalog.rememberTitle({ id: String(r.ref), title: String(r.title || ""),
                                        poster: String(r.poster || ""), type: "movie" })
                var back = win.playerReturn
                win.pip = false
                win.playerEntry = { id: String(r.ref), s: 1, e: 1, title: String(r.title || ""),
                                    poster: String(r.poster || ""), type: "movie", posMs: win.swapPosMs }
                win.titleId = String(r.ref)
                win.playerReturn = back
                win.screen = "player"
                win.swapBusy = false
                return
            }
            if (r.ok && r.ref) {
                // Teach the catalog this card first, so a search hit the catalog never crawled doesn't
                // open the player with a blank header / untitled media session (the `remember` path).
                Catalog.rememberTitle({ id: String(r.ref), title: String(r.title || ""),
                                        poster: String(r.poster || ""),
                                        type: (String(r.kind) === "song") ? "movie" : "series" })
                win.openEpisode(String(r.ref), 1, 1)
                Haiku.fireEvent("troy_music", { req: mreq, ok: true, title: String(r.title || "") })
            } else {
                Haiku.fireEvent("troy_music", { req: mreq, ok: false,
                                                error: String(r.error || "Не получилось включить музыку") })
            }
        }
        // The music video `music` clip found (RemoteRelay.searchClip): a "ytv_<videoId>" film, straight into
        // the VIDEO player — not the music one (isAudioEntry: its source is "YouTube", no audio prefix), and
        // not via a title page. Back returns Home. The gateway hands this client the 1080p picture and its
        // sound apart (Streams asks with &av=1), and the player plays the sound along (PlayerScreen).
        function onClipResolved(result) {
            var r = result || {}
            var mreq = String(r.req || "")
            var swap = mreq === "ui:swap"                  // the music player's «Клип» pill, not the voice
            if (swap && !(r.ok && r.ref)) { win.swapFailed("Клип не нашёлся"); return }
            if (r.ok && r.ref) {
                var ref = String(r.ref), title = String(r.title || ""), poster = String(r.poster || "")
                Catalog.rememberTitle({ id: ref, title: title, poster: poster, type: "movie", source: "YouTube" })
                win.searchOpen = false
                win.titleFromSearch = false
                win.pip = false
                if (swap) {
                    win.playerEntry = { id: ref, s: 0, e: 0, title: title, poster: poster, type: "movie", posMs: win.swapPosMs }
                    win.titleId = ref
                    win.screen = "player"
                    win.swapBusy = false
                    return
                }
                win.playerReturn = "home"
                win.playerEntry = { id: ref, s: 0, e: 0, title: title, poster: poster, type: "movie" }
                win.titleId = ref
                win.screen = "player"
                Haiku.fireEvent("troy_music", { req: mreq, ok: true, title: title, clip: true })
            } else {
                Haiku.fireEvent("troy_music", { req: mreq, ok: false,
                                                error: String(r.error || "Не получилось включить клип") })
            }
        }
        // The video `music` cmd "video" found (RemoteRelay.searchVideo): played as the YouTube tab plays one
        // (youtube: true — not a music clip), Back returns Home.
        function onVideoResolved(result) {
            var r = result || {}
            var mreq = String(r.req || "")
            if (r.ok && r.ref) {
                var ref = String(r.ref), title = String(r.title || ""), poster = String(r.poster || "")
                Catalog.rememberTitle({ id: ref, title: title, poster: poster, type: "movie", source: "YouTube" })
                win.searchOpen = false
                win.titleFromSearch = false
                win.pip = false
                win.playerReturn = "home"
                win.playerEntry = { id: ref, s: 0, e: 0, title: title, poster: poster, type: "movie", youtube: true }
                win.titleId = ref
                win.screen = "player"
                Haiku.fireEvent("troy_music", { req: mreq, ok: true, title: title, channel: String(r.channel || ""), video: true })
            } else {
                Haiku.fireEvent("troy_music", { req: mreq, ok: false,
                                                error: String(r.error || "Не получилось включить видео") })
            }
        }
    }

    // Fixed 1920×1080 stage scaled to fit (TV layout).
    Item {
        id: stage
        readonly property bool wideDesktop: Qt.platform.os === "windows" && win.width / Math.max(1,win.height) >= 1.95
        width: wideDesktop ? Math.round(win.width / scale) : 1920
        height: 1080
        anchors.centerIn: parent
        scale: Math.min(parent.width / 1920, parent.height / 1080)
        // Backstop for the TV remote: a Key_Back no screen consumed must never reach Android's default
        // handler (it would close the activity — i.e. quit the app on a stray press).
        // The remote's own Search key opens search from any screen but the player (where the remote
        // belongs to playback). A screen that has a use for it consumes it before it gets here.
        Keys.onPressed: (e) => {
            if (e.key === Qt.Key_Back) e.accepted = true
            else if (e.key === Qt.Key_Search && win.screen !== "player") { win.openSearch("fresh"); e.accepted = true }
        }

        // The screensaver (Launcher.idle): not over a running film, nor in the gap between two tracks.
        Screensaver {
            id: saver
            z: 990
            // The photographs while the video screensaver is not there (off, failing, or a player on screen).
            active: win.saverDue && !win.ambientOn && !win.ambientPossible
            // Music under the photographs (the forced saver): its card in the corner.
            music: (playerLoader.active && playerLoader.item && playerLoader.item.isMusicPlayer === true) ? playerLoader.item : null
            onActiveChanged: Launcher.saverShown = active || win.ambientOn
            continueEntry: active && !playerLoader.active ? win.saverNext() : null   // not over a paused film / music
        }
        Connections {
            target: win
            function onAmbientOnChanged() { Launcher.saverShown = saver.active || win.ambientOn }
        }

        Item {
            id: housePresence
            readonly property string surface: Qt.application.state !== Qt.ApplicationActive ? "background"
                : (saver.active || win.ambientOn) ? "saver"
                : (win.screen === "youtube" || (win.screen === "home" && homeScreen.section === "youtube")) ? "youtube"
                : (win.screen === "player" || win.pip) ? "player" : "menu"
            function report() { Haiku.fireEvent("troy_tv_presence",{surface:surface}) }
            onSurfaceChanged: if (presenceDebounce) presenceDebounce.restart()
            Timer { id: presenceDebounce; interval: 300; onTriggered: housePresence.report() }
            Timer { interval: 60000; running: housePresence.surface !== "background"; repeat: true; triggeredOnStart: true
                    onTriggered: housePresence.report() }
        }
        HomeNotices {
            id: homeNotices
            anchors.fill: parent; z: 995
            saverVisible: Qt.application.state === Qt.ApplicationActive && (saver.active || win.ambientOn)
            fryerAllowed: Qt.application.state === Qt.ApplicationActive && !win.pip
                          && (win.ambientOn || (win.screen !== "player" && !playerLoader.active))
                          && win.screen !== "youtube" && !(win.screen === "home" && homeScreen.section === "youtube")
        }
        // Launching another app goes after the answer to HA is on its way (see the "launch" action).
        Timer {
            id: launchLater
            property string pkg: ""
            interval: 400
            onTriggered: Launcher.launch(pkg)
        }

        // Diagnostics HUD. Off by default now that the TV work is done — it was only ever a probe.
        // Settings → "Отладочная информация" turns it back on without a rebuild if something regresses.
        Rectangle {
            visible: DebugRelay.enabled && Settings.debugHud
            z: 999
            x: 10; y: 10
            width: hudCol.width + 18; height: hudCol.height + 12
            color: "#b4000000"; radius: 6
            Column {
                id: hudCol
                x: 9; y: 6
                spacing: 1
                Text { color: "#7CFC00"; font.pixelSize: 17
                       text: "srf " + win.width + "×" + win.height + " scr " + Screen.width + "×" + Screen.height
                             + " dpr " + Screen.devicePixelRatio.toFixed(2) }
                Text { color: "#7CFC00"; font.pixelSize: 17
                       text: "cat " + (Catalog.fromGateway ? "gateway" : "EMBEDDED")
                             + (DebugRelay.gatewayDown ? "  gw:DOWN" : "  gw:ok")
                             + "  stalls " + DebugRelay.stallCount + "  scr:" + win.screen }
                Text { color: "#FFD24D"; font.pixelSize: 17; width: 700; elide: Text.ElideRight
                       text: "stage " + DebugRelay.lastStage }
                Text { visible: DebugRelay.videoVitals !== ""
                       color: "#4DD2FF"; font.pixelSize: 18; font.weight: 700
                       text: DebugRelay.videoVitals }
            }
        }

        // Stage backdrop — hidden while the fullscreen player is up in video-plane mode, otherwise it
        // would paint over the TV's video layer showing through the window.
        Rectangle {
            anchors.fill: parent
            color: Theme.bgBase
            visible: !(win.videoPlane && (win.screen === "player" && !win.pip))
        }

        HomeScreen {
            id: homeScreen
            anchors.fill: parent
            // Hidden under search: the overlay is opaque and covers the stage, so drawing Home beneath
            // it every frame was pure cost on the TV. Home keeps its state (scroll, focus row) — this
            // is the same flip as going to a title page and back.
            // In kids mode KidsHome takes its place; Home stays alive underneath (its continue list
            // follows the active profile and KidsHome reads it).
            visible: win.screen === "home" && !win.searchOpen && !KidsMode.active
            focus: win.screen === "home" && !win.searchOpen && !win.nudge && !KidsMode.active
            // Switch the screen BEFORE assigning titleId: the tid change runs TitleScreen's blocking
            // umedia resolve (~2.5s nested event loop) synchronously, and with the old order the app
            // sat on THIS screen looking dead until it finished — so the first click seemed to do
            // nothing and only a repeat click (same titleId → no resolve) switched instantly.
            onOpenTitle: (id) => { win.titleFromSearch = false; win.screen = "title"; win.titleId = id }
            // screen BEFORE titleId: assigning titleId synchronously kicks TitleScreen's blocking
            // season/download lookups, which used to run right before the player's own resolve.
            onOpenPlayer: (entry) => { win.titleFromSearch = false; win.pip = false; win.playerReturn = "home"; win.playerEntry = entry; win.screen = "player"; win.titleId = entry.id }
            onOpenSearch: win.openSearch("fresh")
            // Desktop type-to-search: a letter typed on Home opens search with that letter in it.
            onOpenSearchWith: (text) => { win.openSearch("fresh"); searchLoader.item.typeText(text) }
            onOpenSettings: { win.titleFromSearch = false; win.screen = "settings" }
            onOpenYouTube: (item) => win.openYouTube(item, "home")
            onOpenWanted: (id) => win.openWanted(id, "home")
            onOpenKidsSettings: win.openKidsSettings()
        }

        // Kids mode (docs/27-kids-mode.md): its own Home and title page, drawn for a child.
        // The screens below are made when first needed and then kept (see win.page). `used` latches them; `want`
        // is the screen being shown, which also creates it on the spot when nothing asked for it before.
        Loader {
            id: kidsHomeLoader
            anchors.fill: parent
            property bool used: false
            readonly property bool want: KidsMode.active
            onWantChanged: if (want) used = true
            active: used || want
            focus: win.screen === "home" && !win.searchOpen && !win.nudge && KidsMode.active
            sourceComponent: KidsHome {
                id: kidsHome
                anchors.fill: parent
                visible: win.screen === "home" && !win.searchOpen && KidsMode.active
                focus: win.screen === "home" && !win.searchOpen && !win.nudge && KidsMode.active
                continueList: homeScreen.continueList
                onPlayTitle: (id) => win.kidsPlayTitle(id)
                onOpenTitle: (id) => { win.titleFromSearch = false; win.screen = "title"; win.titleId = id }
                onOpenPlayer: (entry) => win.offerKidsPlayback(entry,"home")
                onOpenVideo: (item) => win.playKidsVideo(item)
                onOpenSongs: (item) => win.playKidsSongs(item)
            }
        }
        Loader {
            id: kidsTitleLoader
            anchors.fill: parent
            property bool used: false
            readonly property bool want: win.screen === "title" && KidsMode.active
            onWantChanged: if (want) used = true
            active: used || want
            focus: win.screen === "title" && !win.searchOpen && !win.nudge && KidsMode.active
            sourceComponent: KidsTitleScreen {
                id: kidsTitle
                anchors.fill: parent
                visible: win.screen === "title" && KidsMode.active
                focus: win.screen === "title" && !win.searchOpen && !win.nudge && KidsMode.active
                tid: KidsMode.active ? win.titleId : ""
                onBack: {
                    win.screen = "home"
                    const restore = win.titleFromSearch && !win.pip
                    win.titleFromSearch = false
                    if (restore) win.openSearch("restore")
                }
                onOpenPlayer: (entry) => win.offerKidsPlayback(entry,"title")
                onOpenTitle: (id) => win.titleId = id
            }
        }

        // The title page: also made in the background a few seconds after start-up (prewarm, below), so the
        // first title opened does not pay for building the page.
        Loader {
            id: titleLoader
            anchors.fill: parent
            property bool used: false
            readonly property bool want: win.screen === "title" && !win.audioTitle && !KidsMode.active
            // `active` follows `used` alone: a prewarm creates it asynchronously, and being needed first turns the
            // Loader synchronous BEFORE activating it (or finishes a creation already under way).
            onWantChanged: if (want) { asynchronous = false; used = true }
            Component.onCompleted: if (want) { asynchronous = false; used = true }
            asynchronous: true
            active: used
            focus: win.screen === "title" && !win.audioTitle && !win.searchOpen && !win.nudge && !KidsMode.active
            sourceComponent: TitleScreen {
                id: titleScreen
                anchors.fill: parent
                visible: win.screen === "title" && !win.audioTitle && !KidsMode.active
                focus: win.screen === "title" && !win.audioTitle && !win.searchOpen && !win.nudge && !KidsMode.active
                tid: win.titleId
                // Back from a title opened from search returns to the search results, ring on that card —
                // unless the desktop mini-player is up: the opaque overlay (z 100) would cover it while
                // it keeps playing, so that Back goes Home as before, where the PiP stays in view.
                onBack: {
                    win.screen = "home"
                    const restore = win.titleFromSearch && !win.pip
                    win.titleFromSearch = false
                    if (restore) win.openSearch("restore")
                }
                onOpenPlayer: (entry) => { win.pip = false; win.playerReturn = "title"; win.playerEntry = entry; win.titleId = entry.id; win.screen = "player" }
                onOpenTitle: (id) => win.titleId = id   // similar-shelf navigation stays on this screen
                onOpenWanted: (id) => win.openWanted(id, "title")
                onOpenTrailer: (item) => win.playTrailer(item)
            }
        }

        Loader {
            id: wantedLoader
            anchors.fill: parent
            property bool used: false
            readonly property bool want: win.screen === "wanted"
            onWantChanged: if (want) used = true
            active: used || want
            focus: win.screen === "wanted" && !win.searchOpen && !win.nudge
            sourceComponent: WantedScreen {
                id: wantedScreen
                anchors.fill: parent
                visible: win.screen === "wanted"
                focus: win.screen === "wanted" && !win.searchOpen && !win.nudge
                onBack: win.screen = win.wantedReturn === "title" ? "title" : "home"
                // Its own title page; Back from there goes Home (the page does not know it came from here).
                onOpenTitle: (id) => { win.titleFromSearch = false; win.screen = "title"; win.titleId = id }
            }
        }

        // «Что можно детям» (docs/27-kids-mode.md, mockup 8): the grown-ups' list, from the kids settings.
        Loader {
            id: kidsListLoader
            anchors.fill: parent
            property bool used: false
            readonly property bool want: win.screen === "kidslist"
            onWantChanged: if (want) used = true
            active: used || want
            focus: win.screen === "kidslist" && !win.searchOpen && !win.nudge
            sourceComponent: KidsCurateScreen {
                id: kidsList
                anchors.fill: parent
                visible: win.screen === "kidslist"
                focus: win.screen === "kidslist" && !win.searchOpen && !win.nudge
                onBack: win.screen = kidsList.fromSettings ? "kidssettings" : "home"
            }
        }
        // «Настройки детского режима» (mockup 7): the grown-ups' settings of kids mode; it asks the kids PIN itself.
        Loader {
            id: kidsSettingsLoader
            anchors.fill: parent
            property bool used: false
            readonly property bool want: win.screen === "kidssettings"
            onWantChanged: if (want) used = true
            active: used || want
            focus: win.screen === "kidssettings" && !win.searchOpen && !win.nudge
            sourceComponent: KidsSettingsScreen {
                id: kidsSettings
                anchors.fill: parent
                visible: win.screen === "kidssettings"
                focus: win.screen === "kidssettings" && !win.searchOpen && !win.nudge
                onBack: win.screen = "home"
                onOpenList: (pin) => win.openKidsList(pin)
            }
        }

        // The page of an audio title — album, playlist, podcast: cover, buttons, the track list.
        Loader {
            id: albumLoader
            anchors.fill: parent
            property bool used: false
            readonly property bool want: win.screen === "title" && win.audioTitle
            // Prewarmed in the background like the title page (04.11.2026); needed first, it is built at once.
            onWantChanged: if (want) { asynchronous = false; used = true }
            Component.onCompleted: if (want) { asynchronous = false; used = true }
            asynchronous: true
            active: used
            focus: win.screen === "title" && win.audioTitle && !win.searchOpen && !win.nudge
            sourceComponent: MusicAlbumScreen {
                id: albumScreen
                anchors.fill: parent
                visible: win.screen === "title" && win.audioTitle
                focus: win.screen === "title" && win.audioTitle && !win.searchOpen && !win.nudge
                tid: win.audioTitle ? win.titleId : ""
                // The desktop mini-player playing this very collection: its row is the one that sounds.
                playingE: (playerLoader.active && win.audioPlayer && String(win.playerEntry.id) === win.titleId)
                          ? (win.playerEntry.e || 1) : 0
                playingNow: playerLoader.item !== null && playerLoader.item.nowPlaying === true
                onBack: {   // as TitleScreen's
                    win.screen = "home"
                    const restore = win.titleFromSearch && !win.pip
                    win.titleFromSearch = false
                    if (restore) win.openSearch("restore")
                }
                onOpenPlayer: (entry) => { win.pip = false; win.playerReturn = "title"; win.playerEntry = entry; win.titleId = entry.id; win.screen = "player" }
            }
        }

        // YouTube channels and playlists form a stack and keep their place while a video plays.
        Loader {
            id: ytLoader
            anchors.fill: parent
            property bool used: false
            readonly property bool want: win.screen === "youtube"
            // Prewarmed in the background like the title page (04.11.2026); needed first, it is built at once.
            onWantChanged: if (want) { asynchronous = false; used = true }
            Component.onCompleted: if (want) { asynchronous = false; used = true }
            asynchronous: true
            active: used
            focus: win.screen === "youtube" && !win.searchOpen && !win.nudge
            sourceComponent: YouTubeScreen {
                id: ytScreen
                anchors.fill: parent
                visible: win.screen === "youtube"
                focus: win.screen === "youtube" && !win.searchOpen && !win.nudge
                onPlay: (item) => win.playYouTube(item, "youtube", false)
                onClosed: win.closeYouTube()
            }
        }

        Loader {
            id: settingsLoader
            anchors.fill: parent
            property bool used: false
            readonly property bool want: win.screen === "settings"
            onWantChanged: if (want) used = true
            active: used || want
            focus: win.screen === "settings" && !win.searchOpen && !win.nudge
            sourceComponent: SettingsScreen {
                homeShelves: homeScreen.displayShelves
                anchors.fill: parent
                visible: win.screen === "settings"
                focus: win.screen === "settings" && !win.searchOpen && !win.nudge
                isFullscreen: win.fullscreen
                onToggleFullscreen: win.toggleFullscreen()
                onBack: win.screen = "home"
            }
        }

        // Player is lazy-loaded so libVLC only starts when the screen is entered. It stays loaded (and
        // playing) in PiP mode — just shrunk to a bottom-right corner card while you browse.
        Loader {
            id: kidsPreviewLoader
            anchors.fill: parent
            z: 790
            property bool used: false
            active: used
            visible: !!item && item.opened
            focus: visible
            sourceComponent: KidsTimePreview {
                property var pausedEntry: null
                onStart: (entry,from) => { pausedEntry = null; win.startKidsPlayback(entry,from) }
                onShown: (from) => {
                    const p = playerLoader.item
                    if (from === "player" && p) {
                        pausedEntry = p.nowPlaying ? win.playerEntry : null
                        p.nextDismissed = true
                        if (pausedEntry) p.mediaKey(Qt.Key_MediaPause)
                    }
                }
                onClosed: (from) => {
                    const p = playerLoader.item
                    if (from === "player" && win.screen === "player" && p) {
                        if (pausedEntry === win.playerEntry && !KidsMode.blocked) p.mediaKey(Qt.Key_MediaPlay)
                        p.forceActiveFocus()
                    } else if (win.screen === "title") win.page(kidsTitleLoader).forceActiveFocus()
                    else if (win.screen === "home") win.page(kidsHomeLoader).forceActiveFocus()
                    pausedEntry = null
                }
            }
        }
        WidePlaybackList {
            id: wideList
            player: playerLoader.item
            entry: win.playerEntry || ({})
            visible: stage.wideDesktop && win.screen === "player" && !win.pip && !win.ambientOn && !KidsMode.active
                     && (music || series)
            anchors.right: parent.right; anchors.top: parent.top; anchors.bottom: parent.bottom
            width: Math.max(0, stage.width - 1920)
            z: 2
            onEpisode: (s,e) => {
                if (playerLoader.item) playerLoader.item.saveProgress(true)
                win.playerEntry=Object.assign({},win.playerEntry,{s:s,e:e,posMs:0,fromStart:false})
            }
        }
        Loader {
            id: playerLoader
            active: win.playerOn   // = win.screen === "player" || win.pip, once the stream is asked for (openStreamEarly)
            visible: active
            focus: win.screen === "player" && !win.searchOpen && !win.nudge   // not focused in PiP
            z: win.pip ? 60 : 1
            clip: win.pip
            width:  win.pip ? 512 : stage.width - (wideList.visible ? wideList.width : 0)
            height: win.pip ? 288 : stage.height
            x: win.pip ? stage.width  - width  - 28 : 0
            y: win.pip ? stage.height - height - 28 : 0
            Behavior on x      { NumberAnimation { duration: Theme.motionMs(300); easing.type: Easing.OutCubic } }
            Behavior on y      { NumberAnimation { duration: Theme.motionMs(300); easing.type: Easing.OutCubic } }
            Behavior on width  { NumberAnimation { duration: Theme.motionMs(300); easing.type: Easing.OutCubic } }
            Behavior on height { NumberAnimation { duration: Theme.motionMs(300); easing.type: Easing.OutCubic } }
            // Audio titles get the music player (see audioPlayer); the host contract — back, nextEp,
            // requestPip, handleRemote, now* — is the same for both.
            sourceComponent: win.audioPlayer ? musicPlayerComp : videoPlayerComp
            // Back to building at once: the next screen this Loader makes without an open (a clip ↔ song swap
            // changes sourceComponent under a running player) must not be left half-built.
            onLoaded: if (asynchronous) {
                asynchronous = false
                DebugRelay.mark("player built in the background, " + (Date.now() - win.playerOpenAt) + " ms after the open (video)")
            }
        }
        // The music player: a track change is an "episode" change, like auto-next in the video player,
        // but the new entry must not inherit the previous track's resume point (a continue card's posMs).
        Component {
            id: musicPlayerComp
            MusicPlayerScreen {
                entry: win.playerEntry
                focus: true
                pip: win.pip
                onRequestPip: { win.pip = true; win.screen = win.playerReturn; win.landOnAlbum() }
                onBack: { win.screen = win.playerReturn; win.landOnAlbum() }
                onNextEp: (s, e) => {
                    var n = {}
                    for (var k in win.playerEntry) n[k] = win.playerEntry[k]
                    n.s = s; n.e = e
                    delete n.ep; delete n.still; delete n.progress
                    delete n.posMs; delete n.durMs; delete n.next; delete n.left; delete n.shuffle
                    win.playerEntry = n
                }
                // The list (or a lone song) ran out: the player goes on into its radio — another collection.
                onPlayEntry: (e) => { win.playerEntry = e }
                swapping: win.swapBusy
                onSwapClip: (query, posMs) => win.swapToClip(query, posMs)
            }
        }
        Component {
            id: videoPlayerComp
            PlayerScreen {
                entry: win.playerEntry
                earlyOpen: win.earlyOpen
                focus: true
                pip: win.pip
                swapping: win.swapBusy
                onSwapSong: (query, posMs) => win.swapToSong(query, posMs)
                onOpenRecognizedSong: (info) => win.openRecognizedSong(info)
                onAmbientFailed: win.ambientNext(true)
                onAmbientEnded: win.ambientNext(false)
                onNextClip: (e) => { win.titleId = e.id; win.playerEntry = e }   // clips as a radio: the next one, same player
                onOpenYouTubeChannel: (item) => {
                    var from = win.playerReturn === "youtube" ? "youtube"
                             : win.playerEntry.youtubeFromSearch === true ? "search" : "home"
                    win.openYouTube(item, from)
                }
                onPlaylistNextRequested: win.nextPlaylistVideo()
                onNextMovie: movie => {
                    // A fresh movie entry, with its own progress, source, audio and artwork.
                    if (KidsMode.active || win.screen !== "player") return
                    win.playerEntry = movie
                    win.titleId = movie.id
                }
                onPlayYouTubeRecommendation: (item) => win.playYouTube(item, win.playerReturn, win.playerEntry.youtubeFromSearch)
                onRequestPip: { win.pip = true; win.screen = win.playerReturn }   // shrink + reveal the catalog
                onBack: {
                    if (win.playerEntry && win.playerEntry.kv3d === true) { win.close3d(); return }   // back to the film it covered
                    win.leavePlayer()   // return to wherever playback was launched from (a film / a video: past its page)
                    if (win.debugPlay && win.debugReopenMs > 0 && !win.debugReopened) {
                        win.debugReopened = true
                        debugReopenTimer.start()
                    }
                }
                // «К сериалу»: leave for the show's page ON the season being watched. Season before
                // screen — TitleScreen resolves its episode list from `season`, and switching the
                // screen first made it briefly load season 1 and then re-load the right one.
                onOpenSeries: (id, season) => {
                    DebugRelay.mark("openSeries id=" + id + " s=" + season
                                    + " known=" + (Catalog.title(id).title !== undefined))
                    win.pip = false
                    // titleId FIRST: TitleScreen.onTidChanged resets season to 1, so setting the
                    // season before it was silently undone and the page opened on season 1.
                    win.titleId = id
                    win.page(titleLoader).season = season
                    win.playerReturn = "title"   // Back from a later playback returns here, not Home
                    win.screen = "title"
                }
                // Keep every other field of the entry (chosen source, display metadata a continue
                // card carried in) and move only the episode — rebuilding it from id+s+e dropped
                // entry.src, so auto-next on a multi-source title silently fell back to "Авто". The
                // target comes from the player: at a season boundary it is s+1:e1, not s:e+1.
                onNextEp: (s, e) => {
                    var n = {}
                    for (var k in win.playerEntry) n[k] = win.playerEntry[k]
                    n.s = s; n.e = e
                    delete n.ep; delete n.still; delete n.progress
                    delete n.posMs; delete n.durMs; delete n.continueStartMs
                    if (KidsMode.active) win.offerKidsPlayback(n, "player")
                    else win.playerEntry = n
                }
                Component.onCompleted: {
                    if (typeof initPlayerExtras !== "undefined" && initPlayerExtras === "1") { extrasIdx = 0; extrasOpen = true }
                    if (typeof initPlayerStats !== "undefined" && initPlayerStats === "1") statsOpen = true   // #49 screenshot hook
                }
            }
        }
        // A stale catalog is re-checked when the app comes back to the foreground, but not while the
        // player is up (full screen or PiP): swapping it rebuilds Home's shelves on the GUI thread.
        Binding { target: Catalog; property: "playerOnScreen"; value: playerLoader.active }

        // PiP mini-player frame + controls (drawn over the corner Loader). Click body = expand.
        Item {
            id: pipFrame
            visible: win.pip
            x: playerLoader.x; y: playerLoader.y
            width: playerLoader.width; height: playerLoader.height
            z: 61
            Rectangle { anchors.fill: parent; color: "transparent"; radius: 10
                border.color: Qt.rgba(1, 1, 1, 0.28); border.width: 2 }
            MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor
                onClicked: { win.pip = false; win.screen = "player" } }   // body -> expand to fullscreen
            // What plays in the corner: the show, and for a series its season · episode · episode name.
            Rectangle {
                readonly property var pl: playerLoader.item
                readonly property string line1: pl && pl.tTitle !== undefined ? String(pl.tTitle) : ""
                readonly property string line2: pl && pl.isSeries === true && pl.epLabel !== undefined ? String(pl.epLabel) : ""
                visible: line1 !== "" || line2 !== ""
                anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
                anchors.margins: 2
                height: pipCaption.implicitHeight + 16; radius: 8
                gradient: Gradient {
                    GradientStop { position: 0.0; color: Qt.rgba(0, 0, 0, 0) }
                    GradientStop { position: 0.45; color: Qt.rgba(0, 0, 0, 0.7) }
                }
                Column {
                    id: pipCaption
                    anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
                    anchors.margins: 10
                    Text { width: parent.width; text: parent.parent.line1; visible: text !== ""; elide: Text.ElideRight
                           color: "#fff"; font.family: Theme.font; font.weight: 700; font.pixelSize: 15 }
                    Text { width: parent.width; text: parent.parent.line2; visible: text !== ""; elide: Text.ElideRight
                           color: Theme.text2; font.family: Theme.font; font.weight: 600; font.pixelSize: 12 }
                }
            }
            Row {
                anchors.top: parent.top; anchors.right: parent.right; anchors.margins: 8; spacing: 8
                Rectangle {   // expand
                    width: 34; height: 34; radius: 8; color: Qt.rgba(0, 0, 0, 0.6)
                    Glyph { name: "maximize"; size: 17; color: "#fff"; anchors.centerIn: parent }
                    MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor
                        onClicked: { win.pip = false; win.screen = "player" } }
                }
                Rectangle {   // close (stops playback — Loader deactivates)
                    width: 34; height: 34; radius: 8; color: Qt.rgba(0, 0, 0, 0.6)
                    Glyph { name: "close"; size: 17; color: "#fff"; anchors.centerIn: parent }
                    MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor
                        onClicked: win.pip = false }
                }
            }
        }

        // On-screen keyboard/remote hint bar removed by request (RemoteHint).

        // search overlay (above everything). Made in the background after start-up (prewarm, below) or when first
        // opened, whichever comes first.
        Loader {
            id: searchLoader
            anchors.fill: parent
            z: 100
            property bool used: false
            readonly property bool want: win.searchOpen
            onWantChanged: if (want) { asynchronous = false; used = true }   // as titleLoader's
            Component.onCompleted: if (want) { asynchronous = false; used = true }
            asynchronous: true
            active: used
            focus: win.searchOpen && !win.nudge
            sourceComponent: SearchOverlay {
                id: searchOv
                anchors.fill: parent
                visible: win.searchOpen
                focus: win.searchOpen && !win.nudge
                onClose: win.searchOpen = false
                // Same ordering as HomeScreen's onOpenTitle: screen first, THEN titleId. (The title's
                // season resolve is asynchronous now, and TitleScreen coalesces the «Похожие» rebuild the
                // two changes trigger into one.) titleFromSearch makes the title's Back come back here.
                onOpenEpisode: (id, season, episode) => {
                    win.searchOpen = false; win.pip = false; win.playerReturn = "home"
                    win.titleId = id; win.playerEntry = {id:id,s:season,e:episode,fromEpisodeSearch:true}; win.screen = "player"
                }
                onOpenTitle: (id) => { win.searchOpen = false; win.titleFromSearch = true; win.screen = "title"; win.titleId = id }
                onOpenYouTube: (item) => win.openYouTube(item, "search")
            }
        }

        // What Трой made on the PC (remote action `show`): above search and the pages, below the screensaver.
        // Made by its first `show` (win.page).
        Loader {
            id: showLoader
            anchors.fill: parent
            z: 200
            property bool used: false
            active: used
            sourceComponent: ShowScreen {
                id: showOv
                anchors.fill: parent
                player: playerLoader.active ? playerLoader.item : null
                hostScreen: win.screen
            }
        }

        // The weather by days (Haiku.weatherScreen): above what Трой made, below the screensaver. Made by its first
        // showing (win.page).
        Loader {
            id: weatherLoader
            anchors.fill: parent
            z: 210
            property bool used: false
            active: used
            sourceComponent: WeatherScreen {
                id: weatherOv
                anchors.fill: parent
                player: playerLoader.active ? playerLoader.item : null
                hostScreen: win.screen
            }
        }

        // The screens most likely to be opened next — search, a title page, YouTube's pages, an album's page — are
        // built in the background once start-up is over (Home drawn, the first seconds of the remote answered), one
        // after another, a slice per frame (asynchronous Loaders), so the first one opened does not pay for building
        // its page. Opening one before then builds it at once (their Loaders turn synchronous on `want`). YouTube's
        // and the album's joined on 04.11.2026; together they cost the TV a few MB (screens RESULTS.md).
        readonly property var prewarmOrder: [searchLoader, titleLoader, ytLoader, albumLoader]
        Timer {
            id: prewarm
            interval: 2500
            onTriggered: {
                for (var i = 0; i < stage.prewarmOrder.length; i++)
                    if (!stage.prewarmOrder[i].active) { stage.prewarmOrder[i].used = true; return }   // the next when it is done
            }
        }
        Connections {
            target: homeScreen
            function onReadyChanged() { if (homeScreen.ready) prewarm.start() }
        }
        Connections { target: searchLoader; function onLoaded() { prewarm.restart() } }
        Connections { target: titleLoader; function onLoaded() { prewarm.restart() } }
        Connections { target: ytLoader; function onLoaded() { prewarm.restart() } }

        // first-run "use it like a remote" nudge (dismissed on first key / click)
        Item {
            anchors.fill: parent
            z: 300
            visible: win.nudge
            focus: win.nudge
            Keys.onPressed: (e) => { win.dismissNudge(); e.accepted = true }
            Rectangle { anchors.fill: parent; color: Qt.rgba(0, 0, 0, 0.62) }
            MouseArea { anchors.fill: parent; onClicked: win.dismissNudge() }
            Rectangle {
                anchors.centerIn: parent
                width: 470; height: nCol.implicitHeight + 64; radius: 24
                color: Qt.rgba(0.063, 0.071, 0.102, 0.95)
                border.color: Qt.rgba(1, 1, 1, 0.12)
                Column {
                    id: nCol
                    anchors.centerIn: parent
                    spacing: 20
                    Grid {
                        anchors.horizontalCenter: parent.horizontalCenter
                        columns: 3; rowSpacing: 8; columnSpacing: 8
                        Repeater {
                            model: ["", "↑", "", "←", "↓", "→"]
                            delegate: Rectangle {
                                required property string modelData
                                width: 50; height: 50; radius: 12
                                color: modelData === "" ? "transparent" : Qt.rgba(1, 1, 1, 0.08)
                                border.color: modelData === "" ? "transparent" : Qt.rgba(1, 1, 1, 0.16)
                                Text { anchors.centerIn: parent; text: parent.modelData; color: Theme.accent; font.pixelSize: 24; font.bold: true }
                            }
                        }
                    }
                    Text { anchors.horizontalCenter: parent.horizontalCenter; text: "Управляйте как пультом"; color: Theme.text1; font.family: Theme.font; font.weight: 800; font.pixelSize: 24 }
                    Text {
                        anchors.horizontalCenter: parent.horizontalCenter
                        width: 390; horizontalAlignment: Text.AlignHCenter; wrapMode: Text.WordWrap
                        text: "Стрелки — навигация, Enter — выбрать. Нажмите любую стрелку."
                        color: Theme.text3; font.family: Theme.font; font.weight: 500; font.pixelSize: 15
                    }
                }
            }
        }
    }

    // headless verification. A "#" in UMP_GRAB_PATH grabs again every UMP_GRAB_DELAY with the count in
    // its place (shot-1.png, shot-2.png…) — for a run that drives the app through several states.
    Timer {
        property int n: 0
        readonly property bool series: typeof grabPath !== "undefined" && String(grabPath).indexOf("#") >= 0
        interval: (typeof grabDelay !== "undefined" && grabDelay !== "") ? parseInt(grabDelay)
                  : (win.screen === "player" ? 15000 : 1600)
        running: (typeof grabPath !== "undefined") && grabPath !== ""
        repeat: series
        onTriggered: {
            var path = series ? String(grabPath).replace("#", String(++n)) : grabPath
            stage.grabToImage(function (r) { r.saveToFile(path) })
        }
    }
}
