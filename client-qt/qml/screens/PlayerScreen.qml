import QtQuick
import App

Item {
    id: player
    objectName: "movie-screen"
    focus: true

    signal back()
    // Carries the TARGET episode: the next one is not always e+1 — the last episode of a season rolls
    // into the first of the following one, and the host can't work that out on its own.
    signal nextEp(int s, int e)
    signal requestPip()   // shrink to the corner mini-player (keeps playing)
    // Leave the player for THIS show's page, opened on the season being watched — the way to reach
    // the other episodes without going back to Home and finding the title again.
    signal openSeries(string id, int season)
    // «Музыка» on a music video («Трой, включи клип …», ytv_<id>): the same song in the music player, from
    // about the same second (Main.swapToSong — the music player's «Клип» goes the other way).
    signal swapSong(string query, int posMs)
    signal openRecognizedSong(var info)
    property bool swapping: false              // the host is looking for it
    readonly property bool isClip: String(entry.id || "").indexOf("ytv_") === 0
    // Any YouTube video from the «YouTube» tab is a ytv_ too (entry.youtube, docs/25): not a music video —
    // no «Музыка» pill, no clip radio after it.
    readonly property bool isMusicClip: isClip && entry.youtube !== true
    readonly property bool isTrailer: entry.trailer === true
    property var _trailerFallbacks: []
    function tryNextTrailer(why) {
        if (!player.isTrailer || !player._trailerFallbacks || player._trailerFallbacks.length === 0)
            return false
        var next = player._trailerFallbacks.shift()
        if (!next || !next.key) return false
        var nextId = "ytv_" + String(next.key)
        DebugRelay.mark("trailer-fallback (" + why + ") -> " + nextId)
        player.streamId = nextId
        player.openStream()
        return true
    }
    readonly property bool hasYouTubeDetails: isClip && !ambient && !pip && !KidsMode.active && !isTrailer
    property bool youtubeDetailsOpen: false
    signal openYouTubeChannel(var item)
    signal playYouTubeRecommendation(var item)
    onHasYouTubeDetailsChanged: if (!hasYouTubeDetails) youtubeDetailsOpen = false

    function showYouTubeDetails() {
        if (!hasYouTubeDetails) return
        player.hideUi()
        youtubeDetailsOpen = true
    }
    function hideYouTubeDetails() {
        youtubeDetailsOpen = false
        player.wake()
    }
    // ---- clips as a radio (the owner 19.10.2026: «после окончания клипа сам включается следующий похожий
    // клип, без остановки»). ~30 s before the end the gateway is asked for the clip after this one in its
    // clip radio, not one of entry.chain (the clips played so far), and resolves it right then; at the end
    // (or «дальше», ⏭, «След. клип») it plays. A chained clip that will not play is skipped (twice at most).
    // Not the screensaver's videos (ambient).
    signal nextClip(var entry)
    readonly property bool clipRadio: isMusicClip && !ambient
    signal playlistNextRequested()
    property bool playlistExhausted: false
    signal nextMovie(var movie)
    readonly property bool hasNextMovie: filmQueue.hasNext
    readonly property bool movieKeyFocus: filmPlaylist.visible || (filmQueue.available
        && (isFoc("collection") || isFoc("next")))
    MovieCollection {
        id: filmQueue
        eligible: player.ready && player.visible && !player.pip && !player.ambient && !player.kv3d
                  && !player.isClip && !player.isSeries && !player.noSave && player.tType === "movie"
        filmId: String(player.entry.id || "")
        filmName: player.tTitle
        year: player.tYear
        imdbId: player.tImdbId || Catalog.imdbIdFor(filmId)
        onFailed: message => { if (!filmPlaylist.visible) player.toast(message, "close") }
        onPlay: movie => {
            player.saveProgress(true)
            filmPlaylist.close()
            player.nextMovie(movie)
            player.focusOn("play")
        }
    }
    readonly property bool canNext: hasNextMovie || hasNext || clipRadio || (entry.playlistHasNext === true && !playlistExhausted)
    property var clipNext: null          // {ref, title, artist, poster}
    property bool clipAsked: false
    property bool clipGoPending: false   // the end came (or «дальше») before the answer
    property bool clipToldNext: false
    function askClipNext(warm) {
        player.clipAsked = true
        var chain = (entry.chain || []).slice()
        chain.push(String(entry.id))
        RemoteRelay.nextClip({ v: String(entry.id), seen: chain, warm: warm })
    }
    function clipAdvance() {
        if (!player.clipRadio) return
        if (player.clipNext === null) {
            player.clipGoPending = true
            player.askClipNext(false)   // asked again even after a «none»: the answer for an old clip is dropped by v
            return
        }
        var n = player.clipNext
        var chain = (entry.chain || []).slice()
        chain.push(String(entry.id))
        if (chain.length > 60) chain = chain.slice(chain.length - 60)
        var title = n.artist !== "" && n.title !== "" ? n.artist + " — " + n.title : n.title
        console.log("Player: clip radio -> " + n.ref + " «" + title + "»")
        Catalog.rememberTitle({ id: n.ref, title: title, poster: n.poster, type: "movie", source: "YouTube" })
        player.nextClip({ id: n.ref, s: 0, e: 0, title: title, poster: n.poster, type: "movie", chain: chain,
                          fails: vlc.status === "error" ? (entry.fails || 0) + 1 : 0 })
    }
    Connections {
        target: RemoteRelay
        function onClipNextResolved(r) {
            if (!player.clipRadio || String(r.v) !== String(player.entry.id)) return
            player.clipNext = r.ok ? r : null
            if (!r.ok) console.log("Player: clip radio — " + r.error)
            if (player.clipGoPending) {
                player.clipGoPending = false
                if (r.ok) player.clipAdvance()
                else player.toast("Похожих клипов больше нет")
            }
        }
    }
    function toSong() {
        var q = String(entry.title || (player.t && player.t.title) || "")
        if (!player.swapping && q !== "") player.swapSong(q, vlc.positionMs)
    }
    // A show opened from «Продолжить просмотр» is keyed by its raw umedia ref, which the catalog
    // does not contain — the title page bound to Catalog.title() then rendered an empty stub of some
    // other show. The player already resolved the name/poster/year for its own chrome, so hand them
    // over before leaving; the page has everything it needs even for a non-catalog show.
    function goToSeries() {
        Catalog.rememberTitle({ "id": entry.id, "title": player.tTitle, "poster": player.tPoster,
                                "year": player.tYear, "imdbId": player.tImdbId,
                                "type": "series", "source": "Umedia" })
        player.openSeries(entry.id, entry.s || 1)
    }

    // PiP (mini-player) mode: chrome hidden, controls handled by the host (Main.qml); video keeps playing.
    property bool pip: false
    onPipChanged: { if (pip) uiVisible = false; else wake() }

    property var entry: ({ id: "breakingbad", s: 1, e: 4 })
    readonly property var t: Catalog.revision >= 0 ? Catalog.title(entry.id) : ({})   // see TitleScreen.t
    // Display metadata, catalog-first with the ENTRY as the fallback. A series opened from
    // «Продолжить просмотр» after a relaunch is a umedia ref the catalog knows nothing about, so
    // Catalog.title() is empty — the entry carries what the card was drawn from, which is exactly
    // what the header should show and what must be written back into the progress store (else the
    // card loses its title/poster on exit and drops out of the row).
    readonly property string tTitle:  (t.title  !== undefined && t.title  !== "") ? t.title
                                      : (entry.title  !== undefined ? entry.title  : "")
    readonly property string tPoster: (t.poster !== undefined && t.poster !== "") ? t.poster
                                      : (entry.poster !== undefined ? entry.poster : "")
    readonly property int    tYear:   (t.year   !== undefined && t.year   !== 0)  ? t.year
                                      : (entry.year   !== undefined ? entry.year   : 0)
    readonly property string tType:   (t.type   !== undefined && t.type   !== "") ? t.type
                                      : (entry.type !== undefined && entry.type !== "" ? entry.type
                                         : (player.isSeries ? "series" : ""))
    readonly property string tImdbId: (t.imdbId !== undefined && t.imdbId !== "") ? t.imdbId
                                      : (entry.imdbId !== undefined ? entry.imdbId : "")

    // Resolved by the Streams seam from the gateway: real Umedia URL + CDN headers + audio info.
    property var streamInfo: ({})
    property string streamInfoEntryId: ""
    property string showDirectRefId: ""
    property string showDirectRef: ""
    property string overrideSource: ""
    readonly property string effectiveSource: overrideSource || Settings.sourceFor(String(entry.id || ""),t.offers || [],String(entry.src || ""))
    property int pendingCopyMs: -1
    property int lastMoviePosition: 0
    property bool choosingCopy: false
    // ---- automatic gateway-loss failover (gateway cache/prepared/download/local -> direct umedia) ----
    readonly property string resolvedDirectRef: {
        var sid = player.streamId !== "" ? player.streamId : String(entry.id || "")
        var sameEntry = streamInfoEntryId === String(entry.id || "")
        var hint = (sameEntry && streamInfo && streamInfo.directRef) ? String(streamInfo.directRef)
                 : (sameEntry && streamInfo && streamInfo.tvSeries && streamInfo.tvSeries.ref) ? String(streamInfo.tvSeries.ref)
                 : (entry.ref !== undefined && entry.ref !== "") ? String(entry.ref)
                 : (player.t.ref !== undefined && player.t.ref !== "") ? String(player.t.ref)
                 : (showDirectRefId === String(entry.id || "") ? showDirectRef : "")
        return UmediaDirect.refFor(sid, player.tPoster, hint)
    }
    readonly property bool playingGatewayStream: videoUrl !== ""
        && (Streams.isGatewayUrl(videoUrl)
            || streamInfo.source === "cache" || streamInfo.source === "prepared" || streamInfo.source === "download")
    readonly property bool gatewayFallbackAllowed: !player.ambient && !player.kv3d && !player.isClip
        && !(entry.url !== undefined && entry.url !== "")
        && !(KidsMode.active && player.t.oneViewing === true)
        && Settings.directMode !== "off"
    readonly property bool canGatewayFallback: playingGatewayStream && gatewayFallbackAllowed && resolvedDirectRef !== ""
    property string gwCheckToken: ""
    property string gwFailoverToken: ""
    property bool gwFailoverUrgent: false
    property bool gwFailoverDeferred: false
    property bool gwFailoverAttempted: false
    property bool gwPendingEnded: false
    property int gwBufferingMs: 0
    property int gwProbeElapsedMs: 0
    property int gwLastPos: -1
    readonly property bool gatewayRecovering: gwFailoverToken !== ""
        || (gwCheckToken !== "" && (gwFailoverUrgent || gwPendingEnded))
    function resetGatewayFailover() {
        gwConfirmTimer.stop()
        gwFailoverGuard.stop()
        gwCheckToken = ""
        gwFailoverToken = ""
        gwFailoverUrgent = false
        gwFailoverDeferred = false
        gwFailoverAttempted = false
        gwPendingEnded = false
        gwBufferingMs = 0
        gwProbeElapsedMs = 0
        gwLastPos = -1
    }
    function failoverPositionMs() {
        var pos = vlc.positionMs
        if (pos > 0) {
            if (!player.resumed && player.resumeMs > 3000 && pos < 3000) return player.resumeMs
            return pos
        }
        if (player.lastMoviePosition > 0) return player.lastMoviePosition
        return 0
    }
    function isPrematureGatewayEnd() {
        if (!player.canGatewayFallback || player.opening) return false
        var dur = vlc.durationMs
        if (dur <= 0) return false
        var margin = Math.min(15000, Math.max(3000, Math.floor(dur * 0.15)))
        return player.failoverPositionMs() < dur - margin && !player.inCredits
    }
    function nearEpisodeEndWhilePlaying() {
        return vlc.status === "playing" && vlc.playing && vlc.durationMs > 0
            && (vlc.durationMs - vlc.positionMs) <= 15000
    }
    function checkGatewayForFailover(urgent) {
        if (!player.canGatewayFallback || player.opening) return
        if (player.gwFailoverToken !== "") {
            if (urgent && !player.gwFailoverUrgent) {
                player.gwFailoverUrgent = true
                player.armLoading()
            }
            return
        }
        if (player.gwCheckToken !== "") {
            if (urgent) player.gwFailoverUrgent = true
            return
        }
        gwConfirmTimer.stop()
        if (UmediaDirect.active) {
            if (!urgent && !player.gwPendingEnded && !vlc.playing && vlc.status === "paused") {
                player.gwFailoverDeferred = true
                return
            }
            if (!urgent && !player.gwPendingEnded && player.nearEpisodeEndWhilePlaying()) return
            player.gwPendingEnded = false
            player.startGatewayFailover(urgent || vlc.status !== "playing")
            return
        }
        player.gwFailoverUrgent = urgent
        player.gwCheckToken = "gwchk:" + player._openTag + ":" + (++player._openSeq)
        Streams.checkGatewayHealth(player.gwCheckToken, urgent)
    }
    function handleGatewayHealthChecked(token, ok, elapsedMs) {
        if (!token || token !== player.gwCheckToken) return
        player.gwCheckToken = ""
        var urgent = player.gwFailoverUrgent
        var wasPendingEnded = player.gwPendingEnded
        player.gwPendingEnded = false
        if (ok) {
            player.gwFailoverUrgent = false
            player.gwFailoverAttempted = false
            if (vlc.status === "error") {
                player.loadingShown = false
                loadingTimer.stop()
            }
            if (wasPendingEnded && vlc.status === "ended" && vlc.source !== "")
                player.handleStreamEnded()
            return
        }
        if (!player.canGatewayFallback || player.opening) {
            player.gwFailoverUrgent = false
            return
        }
        // Still playing smoothly and the probe failed fast (e.g. ConnectionRefused during a brief
        // gateway restart): wait 4 s and confirm once before abandoning the LAN cache.
        var smoothPlaying = !urgent && !wasPendingEnded && vlc.status === "playing" && vlc.playing
        if (smoothPlaying && elapsedMs < 3000) {
            DebugRelay.mark("gateway-probe refused fast (" + elapsedMs + "ms) while playing — confirming in 4s")
            gwConfirmTimer.restart()
            return
        }
        Streams.markGatewayDown()
        if (!urgent && !wasPendingEnded && !vlc.playing && vlc.status === "paused") {
            player.gwFailoverUrgent = false
            player.gwFailoverDeferred = true
            return
        }
        if (!urgent && !wasPendingEnded && player.nearEpisodeEndWhilePlaying()) {
            player.gwFailoverUrgent = false
            return
        }
        player.startGatewayFailover(urgent || wasPendingEnded || vlc.status !== "playing")
    }
    function startGatewayFailover(urgent) {
        if (!player.canGatewayFallback || player.opening || player.gwFailoverToken !== "") return
        var ref = player.resolvedDirectRef
        if (!ref) return
        gwConfirmTimer.stop()
        player.gwFailoverUrgent = urgent
        player.gwFailoverDeferred = false
        player.gwFailoverAttempted = true
        player.gwFailoverToken = "gwfail:" + player._openTag + ":" + (++player._openSeq)
        player._openT0 = Date.now()
        DebugRelay.mark("gateway-lost -> resolving direct " + ref + " s" + (entry.s || 0) + "e" + (entry.e || 0)
                        + (urgent ? " (urgent)" : " (background)"))
        if (urgent) player.armLoading()
        gwFailoverGuard.restart()
        Streams.resolveDirectAsync(ref, entry.s || 0, entry.e || 0, player.gwFailoverToken)
    }
    function finishGatewayFailover(result) {
        gwFailoverGuard.stop()
        player.gwFailoverToken = ""
        var urgent = player.gwFailoverUrgent
        player.gwFailoverUrgent = false
        var info = result || ({})
        if (!info.videoUrl || info.videoUrl === "") {
            DebugRelay.mark("gateway-lost -> direct failed in " + (Date.now() - player._openT0) + "ms"
                            + " status=" + (info.httpStatus || 0)
                            + (info.browserVerification === true ? " verify" : ""))
            if (!urgent && vlc.status === "playing" && vlc.playing)
                return
            var lostPos = player.failoverPositionMs()
            if (lostPos > 0) player.lastMoviePosition = lostPos
            player.finishOpen(info)
            return
        }
        if (!urgent && !UmediaDirect.active && vlc.status === "playing" && vlc.playing) {
            DebugRelay.mark("gateway-lost -> gateway recovered before switch, keeping LAN stream")
            return
        }
        if (!urgent && !vlc.playing && vlc.status === "paused") {
            player.gwFailoverDeferred = true
            DebugRelay.mark("gateway-lost -> user paused during resolve, deferring switch to resume")
            return
        }
        var merged = Object.assign({}, info)
        if (merged.credits === undefined && player.creditsInfo !== null) merged.credits = player.creditsInfo
        if (merged.intro === undefined && player.introInfo !== null) merged.intro = player.introInfo
        var targetMs = player.failoverPositionMs()
        player.saveProgress(true)
        if (targetMs > 0) {
            player.lastMoviePosition = targetMs
            player.pendingCopyMs = targetMs
        }
        player.resumed = false
        player._stallMs = 0
        player._stallKicks = 0
        player.gwBufferingMs = 0
        player.gwFailoverAttempted = false
        DebugRelay.mark("gateway-lost -> direct ok in " + (Date.now() - player._openT0) + "ms"
                        + " at " + targetMs + " ms src=" + (merged.source || "umedia"))
        player.finishOpen(merged)
        player.toast("Шлюз недоступен — переключено напрямую")
    }
    function handleStreamEnded() {
        player.saveProgress(true)   // I12: persist the (near-complete) final position before advancing
        // Kids mode: the day's time ran out during this episode — it was allowed to finish, and that is all.
        // A YouTube video of an allowed channel (stage 6) plays nothing after itself: back to the kids Home.
        if (KidsMode.active && (player.kidsLastEp || player.isClip)) { player.back(); return }
        // nextVerified, not hasNext: never advance on our own into an episode we only assumed
        // exists (see the property's comment).
        if (player.isTrailer) { player.back(); return }
        if (player.stopAfterEpisode) { player.back(); return }
        if (Settings.autoNext && player.nextVerified && !player.nextDismissed && player.ready)
            player.goNext()
    }
    Timer {
        id: gwConfirmTimer
        interval: 4000
        onTriggered: {
            if (player.canGatewayFallback && !player.opening && !player.gatewayRecovering)
                player.checkGatewayForFailover(true)
        }
    }
    Timer {
        id: gwFailoverGuard
        interval: 25000
        onTriggered: if (player.gwFailoverToken !== "") {
            DebugRelay.mark("gateway-failover-timeout " + player.gwFailoverToken)
            player.finishGatewayFailover({ httpStatus: 0, retryable: true })
        }
    }
    Timer {
        id: gwHealthWatch
        interval: 2000
        repeat: true
        running: player.ready && player.canGatewayFallback && !player.opening && !player.gatewayRecovering && !player.scrubbing
        onTriggered: {
            if (vlc.status === "buffering" || (vlc.playing && vlc.positionMs === player.gwLastPos && vlc.status !== "paused")) {
                player.gwBufferingMs += gwHealthWatch.interval
                if (player.gwBufferingMs >= 4000) {
                    player.gwBufferingMs = 0
                    player.checkGatewayForFailover(true)
                    return
                }
            } else {
                player.gwLastPos = vlc.positionMs
                player.gwBufferingMs = 0
            }
            if (vlc.playing && !player.gwFailoverAttempted && !gwConfirmTimer.running && player.gwCheckToken === "") {
                player.gwProbeElapsedMs += gwHealthWatch.interval
                if (player.gwProbeElapsedMs >= 10000) {
                    player.gwProbeElapsedMs = 0
                    player.checkGatewayForFailover(false)
                }
            }
        }
    }
    Connections {
        target: UmediaDirect
        function onActiveChanged() {
            if (UmediaDirect.active && player.canGatewayFallback && !player.opening && !player.gatewayRecovering) {
                if (!vlc.playing && vlc.status === "paused") {
                    player.gwFailoverDeferred = true
                    return
                }
                if (player.nearEpisodeEndWhilePlaying()) return
                player.startGatewayFailover(vlc.status !== "playing")
            }
        }
    }
    readonly property bool needsUmediaBrowser: !videoUrl && streamInfo.browserVerification === true
    readonly property int recoveryPositionMs: needsUmediaBrowser ? (lastMoviePosition || openAtMs()) : 0
    property string localCopyToken: ""
    property QtObject verificationHost: UmediaDirect
    property string verificationRequest: ""
    property string verificationResult: ""
    property bool tvEpisodeStarted: false
    readonly property string verificationProfile: Settings.profileName
    readonly property bool verificationOpen: verificationRequest !== ""
    readonly property bool canVerifyHere: needsUmediaBrowser && streamInfo.allowInAppCheck === true
        && verificationHost.manualCheckAvailable && !KidsMode.active && !ambient && !pip && visible
    readonly property bool waitingForLocalCopy: needsUmediaBrowser && streamInfo.watchLocalCopy === true
        && visible && !opening && !choosingCopy && !verificationOpen && !pip && !ambient && !kidsBreak
        && Qt.application.state === Qt.ApplicationActive
    readonly property var otherSources: {
        const used=effectiveSource || streamInfo.source || ((t.offers || [])[0] || {}).source
        return (t.offers || []).filter(function(o){return o.source && o.source!==used && o.available!==false})
    }
    readonly property var errorActions: {
        if (choosingCopy) return otherSources.map(function(o){return {id:o.source,text:sourceLabel(o.source)}}).concat([{id:"cancel",text:"Назад"}])
        const actions = [{id:"retry",text:"Повторить"}]
        if (isClip && !KidsMode.active) actions.push({id:"youtubeApp",text:"Открыть в YouTube"})
        if (canVerifyHere) {
            const check = {id:"verify",text:"Пройти проверку"}
            if (verificationResult) actions.push(check)
            else actions.unshift(check)
        }
        if (otherSources.length) actions.push({id:"copies",text:"Другая копия"})
        actions.push({id:"back",text:"Назад"})
        return actions
    }
    onErrorActionsChanged: errIdx = Math.min(errIdx, errorActions.length - 1)
    function dismissVerification() {
        const request = verificationRequest
        verificationRequest = ""
        if (request) verificationHost.cancelManualCheck(request)
    }
    onCanVerifyHereChanged: if (!canVerifyHere && verificationOpen) dismissVerification()
    Connections {
        target: player.verificationHost
        function onManualCheckClosed(request, choice) {
            if (!request || request !== player.verificationRequest) return
            player.verificationRequest = ""
            Launcher.poke()
            if (!player.canVerifyHere) return
            DebugRelay.mark("umedia-check " + choice + " resolver=" + (player.streamInfo.playbackResolver || "gateway"))
            player.verificationResult = choice === "cancel" ? "" : choice
            player.errIdx = 0
            if (choice === "retry") player.retryStream(true)
        }
    }
    onVerificationProfileChanged: { if (verificationOpen) dismissVerification(); verificationResult = "" }
    function retryStream(gatewayRequired) {
        if (player.isTrailer) {
            player.streamId = ""
            player._trailerFallbacks = (entry.trailerFallbacks || []).slice()
        }
        if ((needsUmediaBrowser || !videoUrl) && lastMoviePosition > 0) { pendingCopyMs=lastMoviePosition; resumed=false }
        const sameTv = gatewayRequired && canVerifyHere && streamInfo.tvSeries
        openStream(true, gatewayRequired && !sameTv, sameTv ? streamInfo.tvSeries : null)
    }
    function errorAction(id) {
        if (id === "youtubeApp") {
            const video = String(entry.id || "").slice(4)
            if (/^[A-Za-z0-9_-]{11}$/.test(video)) Qt.openUrlExternally("https://www.youtube.com/watch?v=" + video)
            return
        }
        if (id==="back") { back(); return }
        if (id==="verify") {
            if (!canVerifyHere || verificationOpen) return
            verificationRequest = "check:" + _openTag + ":" + (++_openSeq)
            DebugRelay.mark("umedia-check requested resolver=" + (streamInfo.playbackResolver || "gateway"))
            Launcher.poke()
            if (!verificationHost.showManualCheck(verificationRequest)) {
                verificationRequest = ""
                verificationResult = "unavailable"
                errIdx = 0
            }
            return
        }
        if (id==="retry") { retryStream(false); return }
        if (id==="copies" || id==="cancel") { choosingCopy=id==="copies"; errIdx=0; return }
        var saved=savedProgress() || {}
        pendingCopyMs=Math.max(0,lastMoviePosition || resumeMs || Number(saved.positionMs || 0))
        overrideSource=id; choosingCopy=false; errIdx=0; resumed=false; streamId=""
        Settings.setShowSource(String(entry.id),id)
        DebugRelay.mark("player-copy "+id+" at "+pendingCopyMs+" ms")
        openStream()
    }
    property string videoUrl: ""
    property string dub: "umedia"
    property int resumeMs: 0
    property int resumeDurMs: 0     // the length the history saved with resumeMs (0 = not known)
    property bool resumed: false
    property bool ready: false
    property bool forcedSeekDone: false
    property bool startMsDone: false     // this entry's startMs seek is done (reset per entry)
    // Loading overlay shows only if the video hasn't started within ~3s (not instantly), and hides
    // the moment playback begins — so it doesn't linger over a playing picture.
    property bool awaitingOutput: false
    property bool loadingShown: false
    // Player chrome auto-hides after a few seconds of no input while playing, and reappears on any
    // mouse move / key / tap — so the video isn't permanently covered by controls.
    property bool uiVisible: entry.ambient !== true && entry.kv3d !== true
    // Volume HUD (#37): flashes a bar for ~1.2s when the volume changes (keys +/- or the phone remote).
    property bool volHudShown: false
    function bumpVolHud() { player.volHudShown = true; volHudTimer.restart() }
    // Stats overlay (#49): toggled with the D key; refreshes vlc.stats() while open.
    property bool statsOpen: false
    property var statsData: ({})
    // Aspect/fit toast (#26): flashes the mode name when the A key cycles fit/fill/stretch.
    property bool fitHudShown: false
    readonly property var fitNames: ["По размеру", "Заполнить", "Растянуть"]
    function bumpFitHud() { player.fitHudShown = true; fitHudTimer.restart() }
    // Quality override: when non-empty, resolve this stream id (a t.qualities variant) instead of
    // the title's default. Reset on episode change.
    property string streamId: ""
    readonly property var qualList: (t && t.qualities ? Array.from(t.qualities) : [])
        .filter(function (x) { return x && x.id && x.label })
        .map(function (x) { return { id: String(x.id), name: x.label } })
    readonly property string currentQualityId: streamId || (qualList.length ? qualList[0].id : "")
    property string pop: ""   // "" | "dub" | "subs" | "quality"
    property bool popFromExtras: false   // opened from «Настройки»: Back returns there
    function closePop(back) {
        if (sampleActive) endSample(false)
        player.pop = ""
        if (back && player.popFromExtras) player.extrasOpen = true
        player.popFromExtras = false
    }
    readonly property var dubItems: vlc.audioTracks.map(function (t, i) {
        return { id: String(t.id), name: (t.name && t.name.length) ? String(t.name) : ("Дорожка " + (i + 1)) }
    })
    function applyDub(id) {
        for (var i = 0; i < vlc.audioTracks.length; i++)
            if (String(vlc.audioTracks[i].id) === id) { player.selectTrack(vlc.audioTracks[i].id, vlc.audioTracks[i].name); return }
    }
    function popItems(kind) {
        return kind === "dub" ? player.dubItems : kind === "subs" ? player.subsItems : player.qualList
    }
    function applyPop(kind, id) {
        if (kind === "dub") { endSample(true); player.applyDub(id) }
        else if (kind === "subs") player.applySubs(id)
        else player.applyQuality(id)
    }
    property int popIdx: 0

    // (The «Источник» menu that swapped the stream onto a torrent release was removed on 2026-10-23 with
    // torrents as a playback source: a release is now picked on the PC and downloaded onto the HDD —
    // «Желаемое», src/Wanted.h.)

    // Subtitles are the live stream's REAL embedded SPU tracks (vlc.subtitleTracks). "Выкл" turns
    // them off. If the stream carries no subtitles the list is just "Выкл" — honest empty state.
    readonly property var subsItems: {
        // Nothing to choose from → say so on the single row instead of offering a menu whose only
        // entry is «Выкл», which reads as "the button doesn't work".
        if (vlc.subtitleTracks.length === 0)
            return [{ id: "off", name: "Выкл", sub: "в этом файле нет дорожек субтитров" }]
        var arr = [{ id: "off", name: "Выкл" }]
        for (var i = 0; i < vlc.subtitleTracks.length; i++) arr.push(vlc.subtitleTracks[i])
        return arr
    }
    readonly property string subsCurId: vlc.subtitleTrack === "" ? "off" : vlc.subtitleTrack
    readonly property string subsLabel: {
        if (vlc.subtitleTrack === "") return vlc.subtitleTracks.length === 0 ? "Нет в файле" : "Выкл"
        for (var i = 0; i < vlc.subtitleTracks.length; i++)
            if (vlc.subtitleTracks[i].id === vlc.subtitleTrack) return vlc.subtitleTracks[i].name
        return "Вкл"
    }
    function applySubs(id) { vlc.setSubtitleTrack(id === "off" ? "" : id) }
    readonly property string epLabel: entry.s ? ("Сезон " + entry.s + " · Серия " + entry.e
                                                 + (player.curEpName !== "" ? " · " + player.curEpName : ""))
                                              : (t.runtime !== undefined ? t.runtime : "")
    // The playing episode's own name, beside its number in the top bar. A continue card hands it in as
    // entry.ep (the gateway's overlaid name; auto-next drops it with the old episode), else the season
    // listing in memory has it. Not a binding on Catalog.episodes(): an invokable is not re-asked when
    // the listing lands, so refreshNext() — entry change, seriesReady — recomputes it. A label that is
    // no name («Серия 5», a umedia file label) shows nothing rather than «Серия 5 · Серия 5».
    property string curEpName: ""
    function refreshEpName() {
        var noName = function (n) { return typeof Tmdb !== "undefined" ? Tmdb.isPlaceholderEpisodeName(n || "") : !n }
        var n = ""
        if (player.isSeries && (entry.e || 0) > 0 && !player.ambient) {
            if (entry.ep !== undefined && entry.ep !== null) n = String(entry.ep)
            if (noName(n)) {
                n = ""
                var eps = Catalog.episodes(entry.id, entry.s || 1)
                for (var i = 0; i < eps.length; i++) if (eps[i].n === entry.e) {
                    n = eps[i].title !== undefined ? String(eps[i].title) : ""
                    break
                }
                if (noName(n)) n = ""
            }
        }
        if (n !== player.curEpName) { player.curEpName = n; player.publishNowPlaying() }
    }
    readonly property real frac: vlc.durationMs > 0
                                 ? (player.scrubbing ? player.scrubMs : vlc.positionMs) / vlc.durationMs : 0

    // ---- deferred seek ---------------------------------------------------------------------------
    // Every relative jump used to hit libVLC at once, so five taps of «+10» were five real seeks — and
    // each one flushes the decoder and refills the network cache, which is exactly what made scrubbing
    // on the TV unpleasant. A jump now only moves a PROPOSAL: the bar and the clock show where you
    // would land while playback keeps running untouched, and the position is applied once — 3 s after
    // the last press, or immediately on OK.
    property int scrubMs: -1                     // pending target in ms; -1 = nothing pending
    property int scrubBaseMs: 0                  // where this scrub started, so the ± label doesn't drift
    readonly property bool scrubbing: scrubMs >= 0
    property int previewSecond: -1
    property int shownPreviewSecond: -1
    Timer { id:previewDelay; interval:180; repeat:true; running:player.scrubbing && !!player.streamInfo.previewUrl
        onTriggered: if (seekThumb.status!==Image.Loading) player.previewSecond=Math.floor(player.scrubMs/5000)*5 }
    onScrubbingChanged: {
        previewSecond=scrubbing && streamInfo.previewUrl ? Math.floor(scrubMs/5000)*5 : -1
        if (!scrubbing) shownPreviewSecond=-1
    }
    readonly property int  scrubDeltaMs: scrubMs - scrubBaseMs
    Timer { id: scrubTimer; interval: 3000; onTriggered: player.commitScrub() }
    function scrubBy(delta) {
        // Nothing to preview against (duration unknown) or nothing to preview ON (PiP has no chrome):
        // in both cases the old immediate jump is the honest behaviour.
        if (vlc.durationMs <= 0 || player.pip) { vlc.nudge(delta); return }
        if (!player.scrubbing) player.scrubBaseMs = vlc.positionMs
        var base = player.scrubbing ? player.scrubMs : vlc.positionMs
        // Stop short of the very end: seeking exactly to the duration lands on EOF, where the picture
        // freezes on the last frame instead of playing on.
        player.scrubMs = Math.max(0, Math.min(Math.max(0, vlc.durationMs - 3000), base + delta))
        scrubTimer.restart()
        player.wake()      // a proposal is only useful while it is on screen
    }
    function commitScrub() {
        scrubTimer.stop()
        if (!player.scrubbing) return
        var target = player.scrubMs
        player.scrubMs = -1
        DebugRelay.mark("seek commit " + target + " of " + vlc.durationMs)   // if it ever hangs, this is the last breadcrumb before it
        vlc.seek(target)
        player.wake()      // show where it landed instead of hiding the bar half a second later
    }
    function cancelScrub() { scrubTimer.stop(); player.scrubMs = -1 }
    // Buttons jump AT ONCE — only dragging the bar with ←/→ proposes. A button press is already one
    // deliberate act with a number written on it; making it wait felt like the player ignoring you.
    // Any proposal on screen is dropped, so the two ways of seeking can't fight over the position.
    function jumpNow(delta) { player.cancelScrub(); vlc.nudge(delta) }

    function skipSponsor(segments, requestedMs) {
        const duration = vlc.durationMs
        if (duration <= 0) return { ok: false, line: "Видео ещё загружается" }
        const ranges = []
        for (const segment of segments) {
            if (!segment || segment.actionType !== "skip"
                    || (segment.category !== "sponsor" && segment.category !== "selfpromo")) continue
            const times = segment.segment
            const submittedMs = segment.videoDuration * 1000
            if (submittedMs > 0 && Math.abs(submittedMs - duration) > 2000) continue
            if (!times || times.length !== 2 || !Number.isFinite(times[0]) || !Number.isFinite(times[1])
                    || times[0] < 0 || times[1] <= times[0] || times[1] * 1000 > duration + 1000) continue
            const start = Math.floor(times[0] * 1000)
            const end = Math.min(duration, Math.ceil(times[1] * 1000))
            if (start < end) ranges.push([start, end])
        }
        if (ranges.length === 0) return { ok: false, line: "Для ролика нет меток рекламы" }
        // Cover the position when asked and when the answer came back. Join touching marks, never a gap.
        ranges.sort((a, b) => a[0] - b[0])
        const from = Math.min(requestedMs, vlc.positionMs)
        const through = Math.max(requestedMs, vlc.positionMs)
        let end = -1
        for (const range of ranges) {
            if (end >= 0 && range[0] > end) break
            if (end >= 0 || (range[0] <= from && from < range[1])) end = Math.max(end, range[1])
        }
        if (end <= through) return { ok: false, line: "Сейчас нет отмеченной рекламы" }
        player.cancelScrub()
        vlc.seek(end)
        DebugRelay.mark("sponsor skip " + through + " -> " + end)
        return { ok: true, line: "Пропускаю рекламу" }
    }

    // ---- auto-next episode (driven by Settings.autoNext) ----
    property bool nextDismissed: false
    property int nextIdx: 0
    // "This is an episode of a series" has to be answerable from the ENTRY: keying it off
    // Catalog.title(entry.id).type made it false for every out-of-catalog series (a umedia ref
    // resumed from «Продолжить просмотр» — «Сверхъестественное»), and with it false there was no
    // «След. серия» button in the transport bar and no end-of-episode card either.
    // Read from Main.qml: no screensaver over a running film, and «Трой, что на экране?» names it.
    readonly property bool nowPlaying: vlc.playing
    readonly property string nowTitle: player.tTitle
    readonly property int nowPositionMs: vlc.positionMs
    readonly property int nowDurationMs: vlc.durationMs
    // …but never a film the catalog (or the entry) names a film, nor a YouTube video: «Смотреть с начала» used to
    // open a film as s1e1, and the player then offered «Серии» — a page with no episodes (06.11.2026).
    // (An old s1e1 row of a film still opens as one; past episode 1 it cannot be a film, whatever the catalog says.)
    readonly property bool isSeries: !isClip && entry.type !== "movie"
                                     && (t.type === "series" || entry.type === "series"
                                         || ((entry.s || 0) > 0 && (t.type !== "movie" || (entry.s || 0) > 1 || (entry.e || 0) > 1)))
    readonly property int remainingMs: vlc.durationMs > 0 ? vlc.durationMs - vlc.positionMs : -1
    // { s, e, name } of what plays after this episode — null when there is provably nothing after it.
    // Recomputed on entry change and whenever a season listing lands (Catalog.seriesReady).
    property var nextTarget: null
    readonly property bool hasNext: nextTarget !== null
    property bool spoilerRevealed: false
    readonly property bool hideNextDetails: Settings.hideEpisodeSpoilers && !spoilerRevealed && nextTarget!==null &&
        !ProgressStore.isWatched(ProgressStore.latestForEpisode(String(entry.id || ""),nextTarget.s,nextTarget.e,Settings.profileName) || {})
    function nextCardOk() {
        if (hideNextDetails) { spoilerRevealed=true; return }
        goNext()
    }
    readonly property string nextName: nextTarget !== null ? nextTarget.name : ""
    // CONFIRMED to exist (came from a real season listing) versus merely inferred as "e+1" because no
    // listing could be fetched. The button stays available either way — pressing it is the user's
    // call, and a miss lands on the retryable error overlay — but nothing may happen BY ITSELF on an
    // inferred target: auto-next used to fire straight into a non-existent episode at the end of a
    // season (gateway unreachable → listing never arrives → the finale ended on a red error screen).
    readonly property bool nextVerified: nextTarget !== null && nextTarget.guessed !== true
    // ---- where the credits begin -----------------------------------------------------------------
    // The gateway looks at the tail of the file once (tools/detect_credits.py) and reports the moment
    // the picture cuts to the credits; the card appears right there instead of a fixed 15 s before the
    // end of the file. Two kinds of answer (server/Credits.h): an ANALYSED one for this very file
    // {startMs, durationMs, fromEndMs}, or an ESTIMATE from the show's other episodes {fromEndMs,
    // estimated:true}. Null until the gateway knows; creditsStatus "none" = it looked and found no
    // credits (a show that rolls them over the picture) — the 15-second rule stays for that one.
    property var creditsInfo: null
    property string creditsStatus: ""
    readonly property int creditsAtMs: player.creditsAtFor(vlc.durationMs)
    // The same answer for an explicit duration: the resume check runs inside onDurationMsChanged,
    // where the binding above may not have caught up with the new duration yet.
    function creditsAtFor(d) {
        if (creditsInfo === null || d <= 0) return -1
        var at = -1
        // startMs is exact for the file it was measured on; when this player's duration disagrees
        // (a different release of the same episode) the distance from the end is the better guess.
        if (creditsInfo.estimated !== true && creditsInfo.durationMs > 0 && creditsInfo.startMs > 0
                && Math.abs(creditsInfo.durationMs - d) <= 2500)
            at = creditsInfo.startMs
        else if (creditsInfo.fromEndMs > 0)
            at = d - creditsInfo.fromEndMs
        // Credits live in the last part of an episode; anything earlier is a wrong file, not a cut.
        return (at > 0 && at >= d * 0.5) ? at : -1
    }
    readonly property bool inCredits: creditsAtMs > 0 && vlc.positionMs >= creditsAtMs
    function applyStreamCredits(info) {
        var c = (info && info.credits !== undefined && info.credits !== null) ? info.credits : null
        if (c !== null && c.fromEndMs === undefined && c.startMs === undefined) c = null
        player.creditsInfo = c
        player.creditsStatus = (c !== null && c.estimated !== true) ? "ready" : ""
    }
    function applyCredits(result) {
        if (!result) return
        if (result.status !== undefined && result.status !== "") player.creditsStatus = result.status
        if (result.credits !== undefined && result.credits !== null) player.creditsInfo = result.credits
        // The same reply carries the opening (Intro.h). A later answer is never worse than an earlier
        // one: more siblings were compared.
        if (result.introStatus !== undefined && result.introStatus !== "") player.introStatus = result.introStatus
        if (result.intro !== undefined && result.intro !== null) {
            var i = result.intro
            if (i.intro !== undefined || i.recap !== undefined || i.leader !== undefined) player.introInfo = i
        }
    }
    // While the answer is missing (or only estimated), ask the gateway every half minute: the analysis
    // of a CDN episode takes well under a minute and this episode has forty to go. "none" ends it.
    // The opening is asked for the same way, during the first 20 minutes, until the title sequence
    // is EXACT — a sibling's stream can land mid-episode (the look-ahead copy of the next one).
    readonly property bool creditsPending: player.creditsStatus !== "none" && player.creditsStatus !== "ready"
                                           && (player.creditsInfo === null || player.creditsInfo.estimated === true)
    readonly property bool introPending: player.isSeries && !player.introExact && vlc.positionMs < 1200000
    Timer {
        interval: 30000; repeat: true; triggeredOnStart: true
        // The credits matter only with a next episode to offer; the opening matters on the last one too.
        running: player.ready && !player.pip && vlc.durationMs > 0
                 && ((player.hasNext && player.creditsPending) || player.introPending)
        onTriggered: Streams.requestCredits(player.streamId !== "" ? player.streamId : entry.id,
                                            entry.s || 0, entry.e || 0, player.creditsToken())
    }
    // This player and this episode: a closed player's answer, or the previous episode's after an auto-next,
    // would otherwise set the cut of another file (see _openTag).
    function creditsToken() {
        return "credits:" + player._openTag + ":" + (player.streamId !== "" ? player.streamId : entry.id)
               + "|" + (entry.s || 0) + "|" + (entry.e || 0)
    }
    Connections {
        target: Streams
        function onCreditsReady(token, result) { if (token === player.creditsToken()) player.applyCredits(result) }
    }
    readonly property bool nextPopShown: !stopAfterEpisode && hasNext && !nextDismissed && !opening
                                         && remainingMs >= 0 && (remainingMs <= 15000 || inCredits)
                                         && vlc.status !== "error"
                                         && !kidsBreakNext   // kids mode: the last in a row promises no next
    // Kids mode: this episode is the last of the row — after it comes the break, not «S1:E4».
    readonly property bool kidsBreakNext: KidsMode.active && KidsMode.rowFull && player.isSeries && !player.ambient
    onNextPopShownChanged: if (nextPopShown)
        DebugRelay.mark("next card at " + vlc.positionMs
                        + (inCredits ? (" credits@" + creditsAtMs
                                        + (creditsInfo && creditsInfo.estimated === true ? " (estimate)" : "")
                                        + (creditsHaveTail ? " (story after the credits: no auto-next)" : ""))
                                     : " (last 15 s)"))
    // Story AFTER the credits (server/Credits.h `trailingMs`: the detector found a credits roll followed
    // by more than half a minute of something else — a post-credits scene, a teaser for the next
    // episode). Jumping ten seconds into the credits would cut that scene off, so the card still comes
    // up at the credits but the switch waits for the end of the file, as it does for an estimate.
    readonly property bool creditsHaveTail: creditsInfo !== null && creditsInfo.trailingMs !== undefined
                                            && creditsInfo.trailingMs > 30000
    // Netflix-style switch: with auto-next on and the cut known EXACTLY for this file, the next episode
    // starts ten seconds after the credits begin. The countdown runs on the playback position — a pause
    // holds it, rewinding out of the credits cancels it, a seek past the mark fires it at once. An
    // ESTIMATE (another episode's credits, possibly another release's) only earns the card: the switch
    // then still waits for the end of the file, as it did before there was any credits detection.
    readonly property int autoNextLeadMs: 10000
    readonly property bool creditsExact: creditsInfo !== null && creditsInfo.estimated !== true
                                         && creditsInfo.durationMs > 0 && vlc.durationMs > 0
                                         && Math.abs(creditsInfo.durationMs - vlc.durationMs) <= 2500
    property double sleepClock: Date.now()
    Timer { interval:60000; repeat:true; running:Settings.episodeSleepUntil>player.sleepClock; onTriggered:player.sleepClock=Date.now() }
    readonly property bool stopAfterEpisode: player.isSeries && Settings.episodeSleepUntil>sleepClock
    readonly property bool autoSkipArmed: !stopAfterEpisode && Settings.autoNext && nextVerified && !nextDismissed && ready
                                          && inCredits && creditsExact && !creditsHaveTail
                                          && !opening && vlc.status !== "error"
    // The exact cut goes into the watch history too: ProgressStore.watchedAt() — the continue row, the
    // title page's ticks and this player's resume — then counts "past the credits" as watched for
    // THIS episode, not only "within the last 3 minutes". Never an estimate: another episode's (or
    // another release's) credits are no measure of where this file's story ends.
    function noteExactCredits() {
        if (!player.noSave && player.creditsExact && player.creditsAtMs > 0 && !player.opening)
            ProgressStore.noteCredits(entry.id, entry.s || 0, entry.e || 0, player.creditsAtMs,
                                      vlc.durationMs)   // THIS file's length: other releases keep theirs
    }
    onCreditsExactChanged: player.noteExactCredits()
    onCreditsAtMsChanged: player.noteExactCredits()
    // What the card counts down to: the credits mark when armed, otherwise the end of the file.
    readonly property int nextInMs: autoSkipArmed
                                    ? Math.min(remainingMs, creditsAtMs + autoNextLeadMs - vlc.positionMs)
                                    : remainingMs
    // goNext() exactly once per episode: the position keeps ticking for a moment after the call.
    property bool autoSkipFired: false
    Connections {
        target: vlc
        function onPositionMsChanged() {
            if (player.autoSkipArmed && !player.autoSkipFired
                    && vlc.positionMs >= player.creditsAtMs + player.autoNextLeadMs) {
                player.autoSkipFired = true
                DebugRelay.mark("auto-next " + (player.autoNextLeadMs / 1000) + "s into the credits, pos=" + vlc.positionMs)
                player.goNext()
            }
        }
    }

    // I12: a 2s delta guard keeps scrubbing/ticks from hammering the store; force=true on real transitions
    // (pause/stop/end/next) always writes the final position. I7: progress is keyed to the active profile.
    // I11: the chosen subtitle (by human label) + audio delay are saved so a resume restores them.
    property int lastSavedMs: -1000000
    // UMP_PLAY_URL (main.cpp): a raw URL played for testing never touches the watch history.
    readonly property bool noSave: entry.noSave === true
    // The video screensaver (Main.startAmbient, APK 63): a calm video from a random minute — no chrome, no sound
    // (the clip's sound track is left out), no now-playing, no history; the clock and the credit over it. Main
    // ends it when the Launcher is poked (any key, a remote command that needs the screen — not a talk with
    // Трой); a stream that fails says so (ambientFailed). Until it runs, the video's picture covers it (ambCover).
    readonly property bool ambient: entry.ambient === true
    signal ambientFailed()
    signal ambientEnded()      // the ride is over: Main picks another
    // «Трой, покажи квартиру» (APK 80): the flat in 3D, a live HLS the PC draws (tools/troy_3d) — no chrome, no
    // history. The remote steers the PC's camera (kv3dkey into the remote queue: ◀ ▶ ▲ ▼, OK, and — APK 102 — the
    // rewind / fast-forward buttons as "rew" / "ff": further / closer; what each does is the scene's), Back closes. A stream that ends (the PC stopped it) or keeps failing closes it too.
    readonly property bool kv3d: entry.kv3d === true
    property int kv3dRetries: 0
    Timer { id: kv3dRetry; interval: 1500; onTriggered: player.openStream() }
    function kv3dRemoteKey(k) {
        var arg = { key: k }
        if (entry.scene) arg.scene = entry.scene
        RemoteRelay.enqueue("kv3dkey", arg)
        if (entry.scene !== "photos" && k === "back") player.back()
    }
    function kv3dKey(e) {
        var k = e.key === Qt.Key_Left ? "left" : e.key === Qt.Key_Right ? "right" : e.key === Qt.Key_Up ? "up"
              : e.key === Qt.Key_Down ? "down" : e.key === Qt.Key_AudioRewind ? "rew" : e.key === Qt.Key_AudioForward ? "ff"
              // the remote's play/pause button (keycode 85, APK 103): "pause" — the scene stops / resumes its own motion
              : e.key === Qt.Key_MediaTogglePlayPause || e.key === Qt.Key_MediaPause || e.key === Qt.Key_MediaPlay
                || e.key === Qt.Key_Pause || e.key === Qt.Key_Play ? "pause"
              : player.isOkKey(e.key) ? "ok" : player.isBackKey(e.key) ? "back" : ""
        if (k === "") return
        e.accepted = true
        kv3dRemoteKey(k)
    }
    property string historySession: ""
    property string historyKey: ""
    function saveProgress(force) {
        if (player.sampleActive) return
        // A music video is no film to resume: kept out of the history, so out of «Продолжить просмотр»
        // (HA d83997fc, 19.10.2026). «Сейчас играет» for the gateway and HA still goes out (pushNowPlaying).
        // …but a video of the «YouTube» tab is resumed like a film (11.11.2026); not a child's (kids Home has no row for it)
        if (player.noSave || player.isMusicClip || (player.isClip && KidsMode.active)) return
        // While the next stream is being resolved the item still holds the PREVIOUS media: its
        // position under the NEW entry's key would be a lie (see openStream).
        if (player.opening) return
        if (vlc.durationMs <= 0 || vlc.positionMs < 0) return
        if (!force && Math.abs(vlc.positionMs - lastSavedMs) < 2000) return
        lastSavedMs = vlc.positionMs
        var key = JSON.stringify([Settings.profileName, entry.id, entry.s || 0, entry.e || 0])
        if (key !== historyKey) {
            WatchSessions.end(historySession)
            historySession = ""; historyKey = key
        }
        if (!historySession && (vlc.playing || vlc.positionMs > 0)) historySession = WatchSessions.begin()
        if (historySession) WatchSessions.record(historySession, {id: entry.id, profile: Settings.profileName,
            title: player.tTitle, imdbId: player.tImdbId, year: player.tYear, type: player.tType, ep: player.curEpName,
            s: entry.s || 0, e: entry.e || 0, durationMs: vlc.durationMs, positionMs: vlc.positionMs,
            watched: ProgressStore.watchedAt(vlc.positionMs, vlc.durationMs, player.creditsAtFor(vlc.durationMs)),
            tvPlaybackEngine: player.tvEpisodeStarted && !KidsMode.active ? vlc.engineName : "",
            tvSeriesId: player.tvEpisodeStarted && !KidsMode.active ? (streamInfo.tvSeriesId || "") : "",
            shared: !KidsMode.active && Settings.familyViewing}, vlc.playing)
        var sub = (vlc.subtitleTrack === "") ? "" : player.subsLabel
        ProgressStore.save(entry.id, entry.s || 0, entry.e || 0, vlc.positionMs, vlc.durationMs,
                           player.dub, Settings.profileName, sub, vlc.audioDelayMs,
                           // Display metadata so the continue row can render this entry even when the
                           // id is out-of-catalog next launch (umedia series opened from search).
                           // Catalog-first with the entry as fallback (see tTitle): for such a series
                           // the catalog has nothing, and passing empties used to blank the stored
                           // metadata — which is what made the card disappear on leaving the player.
                           player.tTitle, player.tPoster, player.tYear, player.tType,
                           // quiet on the periodic tick: no disk write, no changed() — those were the
                           // 5-second stutter. Real transitions (force) flush both.
                           !force,
                           // The show's tconst, so the continue row, the gateway's episode overlay and
                           // direct mode's TMDB lookups can identify a show opened by a bare umedia ref.
                           player.tImdbId, player.contentDelayMs)
        // The cut is usually known before the episode's FIRST save — when nothing in the history
        // could take it yet. Re-offered on every save; a no-op once the entry has it.
        player.noteExactCredits()
    }
    // What the PLATFORM should say is playing. Distinct from pushNowPlaying below, which feeds our own
    // phone remote through the gateway: this one goes to Android's media session, and it is what the
    // TV's now-playing surfaces show and what a voice "поставь на паузу" addresses. A session with no
    // metadata registers as an anonymous "something is playing". No-op off Android.
    function publishNowPlaying() {
        if (player.ambient) return   // the screensaver is nobody's «now playing»
        var sub = ""
        if ((entry.s || 0) > 0) {
            sub = "S" + entry.s + " · E" + entry.e
            if (player.curEpName !== "") sub += " · " + player.curEpName
        }
        vlc.setNowPlaying(player.tTitle, sub)
    }
    onTTitleChanged: player.publishNowPlaying()

    // #10: tell the gateway what's playing (title + position + play-state) so the phone pad shows it.
    function pushNowPlaying() {
        if (player.kv3d) {   // «Сейчас на ТВ» in HA, and the PC keeps drawing only while the TV shows it
            RemoteRelay.pushState({ "title": String(entry.title || "Квартира 3D"), "id": "kv3d", "kind": "kv3d",
                                    "playing": vlc.playing })
            return
        }
        if (player.noSave) return   // a test URL is nobody's "now playing" on the gateway
        RemoteRelay.pushState({ "title": player.tTitle,
                                "id": entry.id, "s": entry.s || 0, "e": entry.e || 0,
                                "positionMs": vlc.positionMs, "durationMs": vlc.durationMs,
                                "playing": vlc.playing })
    }
    // Where this episode was left off. The store keys entries by DUB as well, and `dub` is still its
    // default at this point (the audio tracks aren't known until the file opens), while the save that
    // wrote the position happened later, under the real track name — so the exact-key lookup missed
    // and every episode restarted from zero, even though «Продолжить просмотр» drew the bar in the
    // right place (that row reads the store across dubs). Ask for the episode, then the exact key
    // only as a refinement.
    // The LATEST record wins, whatever dub it was written under — the store really does hold several
    // per episode (real history: s7e2 sits at 18:14 under «Track 1» and at 42:00 under «umedia»), and
    // asking for the current dub's one could hand back an older position than the row is showing.
    function savedProgress() {
        var latest = ProgressStore.latestForEpisode(entry.id, entry.s || 0, entry.e || 0, Settings.profileName)
        if (latest && latest.positionMs !== undefined) return latest
        return ProgressStore.get(entry.id, entry.s || 0, entry.e || 0, player.dub, Settings.profileName)
    }

    // Re-apply the per-title A/V prefs saved last time (I11), once tracks/duration are known.
    property int contentDelayMs: 0
    function applySavedPrefs() {
        var p = player.savedProgress()
        if (!p) p = {}
        player.contentDelayMs = p.prefsVersion === 1 ? Number(p.contentDelayMs || 0) : 0
        vlc.audioDelayMs = Settings.syncMs + player.contentDelayMs
        if (p.prefsVersion === 1 && !p.subId) vlc.setSubtitleTrack("")
        if (p.subId !== undefined && p.subId !== "" && p.subId !== "Выкл")
            for (var i = 0; i < vlc.subtitleTracks.length; i++)
                if (vlc.subtitleTracks[i].name === p.subId) { vlc.setSubtitleTrack(vlc.subtitleTracks[i].id); break }
        // #17 per-show A/V default: auto-select the dub the user last picked for THIS show (any episode).
        player.applyAudioPreference()
    }
    // Where the engine should open this media (vlc.startMs, 03.11.2026): the screensaver's minute, or the resume
    // point when the history already decides it — its saved length and the credits the stream answer carries
    // give the same verdict onDurationMsChanged gives with the real length. ExoPlayer opens THERE; it used to
    // open at 0:00 and seek on the first duration, buffering and decoding the top of a file nobody saw. The
    // first duration still checks the verdict against the file actually opened (see openedThere).
    function openAtMs() {
        if (pendingCopyMs >= 0) return pendingCopyMs
        if (player.kv3d || player.resumed) return 0   // resumed: a retry / quality switch opens as it always did
        if (typeof initSeekMs !== "undefined" && initSeekMs !== "" && !player.forcedSeekDone) return 0   // test hook seeks
        if (entry.startMs !== undefined && entry.startMs > 0 && !player.startMsDone) return Number(entry.startMs)
        var d = player.resumeDurMs
        if (player.resumeMs > 3000 && d > 0 && player.resumeMs < d - 3000
                && !ProgressStore.watchedAt(player.resumeMs, d, player.creditsAtFor(d)))
            return player.resumeMs
        return 0
    }
    // The engine opened the media at `ms` already (ExoPlayer took vlc.startMs): no seek needed to get there.
    function openedThere(ms) { return vlc.openedAtMs > 0 && Math.abs(vlc.openedAtMs - ms) < 1000 }
    // Open the current entry's stream: resolve a fresh URL + CDN headers, then play. Every path that
    // (re)starts playback of an entry comes through here — first open, auto-next, the error overlay's
    // retry, a quality variant.
    //
    // ASYNCHRONOUS (Streams.resolveAsync -> onResolvedReady). The blocking Streams.resolve() ran a
    // nested event loop on the GUI thread for up to 10-15 s (the gateway walking umedia, then the
    // direct fallback): input, timers and network replies were processed INSIDE the call, against a
    // player that was half-way between two entries — the 5-second save tick, for one, could write the
    // OLD episode's position under the NEW episode's key during auto-next. Now nothing waits: the
    // request goes out under a fresh token, `opening` fences off everything that would act on the
    // previous media meanwhile, and only the answer for the LATEST request starts playback.
    property string openToken: ""          // the request whose answer may start playback; "" = none
    property int _openSeq: 0
    // Streams answers every player, and each new one counts from 1 again: the screensaver's «open:1» (a yt-dlp
    // run, seconds) landed in the player the owner opened from Home right after, also «open:1», which then
    // played the saver's video instead of «Сверхъестественное» (25.10.2026 19:26). So a token names its player.
    readonly property string _openTag: Date.now().toString(36) + Math.floor(Math.random() * 1e6).toString(36)
    property double _openT0: 0
    readonly property bool opening: openToken !== ""
    // The request Main.qml sent for this entry before this screen was built (win.openStreamEarly, 04.11.2026):
    // taken over once, by the first openStream of the same stream, instead of asking again.
    property var earlyOpen: null
    function takeEarlyOpen(sid) {
        var eo = player.earlyOpen
        if (!eo || eo.claimed || eo.sid !== String(sid) || eo.s !== (entry.s || 0) || eo.e !== (entry.e || 0)
                || eo.src !== player.effectiveSource || Date.now() - eo.at > 15000)
            return false
        eo.claimed = true
        player.openToken = eo.token
        player._openT0 = eo.at
        player.armLoading()
        openGuard.restart()
        // Answered already (only if something ran the event loop while this screen was being built): play it
        // once the build is over, as the answer would have come.
        if (eo.result) {
            var answer = eo.result
            Qt.callLater(function () { if (player && player.openToken === eo.token) player.finishOpen(answer) })
        }
        return true
    }
    property string childSession: ""
    property string childSessionKey: ""
    function openStream(refreshYouTube, gatewayRequired, tvPlan) {
        if (verificationOpen) dismissVerification()
        player.resetGatewayFailover()
        localCopyToken = ""
        if (KidsMode.active && !player.ambient) {
            const key = JSON.stringify([entry.id,entry.s||0,entry.e||0])
            if (key !== childSessionKey) {
                if (childSession) KidsMode.viewingEvent(childSession, "closed")
                childSession = KidsMode.beginViewing(String(entry.id),entry.s||0,entry.e||0)
                childSessionKey = key
            }
            if (!KidsMode.episodeAllowed(String(entry.id),entry.s||0,entry.e||0)) {
                player.toast("Этот выпуск скрыт взрослыми"); player.back(); return
            }
        }
        // A live-TV channel (I14) carries its URL directly — play it without a gateway resolve. So does
        // the UMP_PLAY_URL test hook (entry.debugPlay), which also brings its own CDN headers + hints.
        if (entry.url !== undefined && entry.url !== "") {
            player.openToken = ""
            player.applyStream({ videoUrl: entry.url, source: entry.debugPlay === true ? "debug" : "channel",
                                 userAgent: entry.ua || "", referer: entry.ref || "",
                                 video: (entry.hints !== undefined && entry.hints !== null) ? entry.hints : ({}) })
            console.log("Player:", entry.debugPlay === true ? "test stream" : "live channel")
            vlc.startMs = player.openAtMs()
            player.armLoading()   // before play(): see finishOpen
            vlc.play()
            return
        }
        var sid = player.streamId !== "" ? player.streamId : entry.id
        if (refreshYouTube !== true && player.takeEarlyOpen(sid)) return
        player.openToken = "open:" + player._openTag + ":" + (++player._openSeq)
        player._openT0 = Date.now()
        DebugRelay.mark("resolve-start " + sid + " s" + (entry.s || 0) + "e" + (entry.e || 0))
        player.armLoading()
        openGuard.restart()
        // entry.src (optional): a specific source the user picked on the title page for a merged card.
        // The umedia listing ref lets Streams serve straight from umedia when the
        // gateway is unreachable. Computed HERE because this is where the history entry — and thus
        // the poster the ref may have to be recovered from — is in hand. Empty in every case direct
        // mode cannot cover (a non-umedia source, a title whose poster is not a umedia cover); the
        // gateway path is unaffected either way.
        if (tvPlan && !KidsMode.active) {
            Streams.resolveTvSeries(tvPlan, entry.s || 0, entry.e || 0, player.openToken)
            return
        }
        Streams.resolveAsync(sid, entry.s || 0, entry.e || 0, player.effectiveSource,
                             "", "", player.openToken,
                             player.resolvedDirectRef, refreshYouTube === true, player.childSession,
                             gatewayRequired === true || (KidsMode.active && player.t.oneViewing === true))
    }
    function finishOpen(info) {
        openGuard.stop()
        player.openToken = ""
        if (player.isTrailer && (!info || !info.videoUrl || info.videoUrl === "")
                && player.tryNextTrailer("resolve-" + ((info && info.httpStatus) || 0)))
            return
        player.applyStream(info)
        if (info.videoUrl && Streams.deviceSeriesEnabled && player.isSeries) Qt.callLater(player.refreshNext)
        DebugRelay.mark("resolve-done " + (Date.now() - player._openT0) + "ms ok=" + (player.videoUrl !== "")
                        + " src=" + (info.source || info.httpStatus || "?") + " resolver=" + (info.playbackResolver || "gateway"))
        console.log("Player: resolved", info.source, "request", player._openSeq, "in", Date.now() - player._openT0, "ms")
        vlc.startMs = player.openAtMs()   // after applyStream: the credits of this stream are known now
        // armLoading() BEFORE play(): a play that fails at once (the screensaver's stream answered 503) closes this
        // very player from inside play() (ambientFailed -> Main), and anything after it ran in a destroyed
        // context («TypeError: Property 'armLoading' … is not a function», emulator 03.11.2026).
        player.armLoading()
        vlc.play()   // an empty URL lands on the error overlay (with its retry), as it always has
    }
    Connections {
        target: Streams
        function onGatewayHealthChecked(token, reachable, elapsedMs) {
            player.handleGatewayHealthChecked(token, reachable, elapsedMs)
        }
        function onResolvedReady(token, result) {
            if (token && token === player.gwFailoverToken) {
                player.finishGatewayFailover(result)
                return
            }
            if (token && token === player.localCopyToken) {
                player.localCopyToken = ""
                if (player.waitingForLocalCopy && result && (result.videoUrl || result.httpStatus === 403)) {
                    if (result.videoUrl && player.lastMoviePosition > 0) {
                        player.pendingCopyMs = player.lastMoviePosition
                        player.resumed = false
                    }
                    player.finishOpen(result)
                }
                return
            }
            if (token === player.openToken && player.openToken !== "") player.finishOpen(result || ({}))
        }
    }
    onWaitingForLocalCopyChanged: if (!waitingForLocalCopy) localCopyToken = ""
    Timer {
        interval: 10000
        repeat: true
        triggeredOnStart: player.streamInfo.tvSeries !== undefined && player.streamInfo.tvSeries.prepared === true
        running: player.waitingForLocalCopy
        onTriggered: {
            if (player.localCopyToken) return
            player._openT0 = Date.now()
            player.localCopyToken = "local:" + player._openTag + ":" + (++player._openSeq)
            Streams.resolveAsync(player.streamId || entry.id, entry.s || 0, entry.e || 0,
                                 player.effectiveSource, "", "", player.localCopyToken, "", false,
                                 player.childSession, KidsMode.active && player.t.oneViewing === true, true)
        }
    }
    // Final guard for a slow gateway request or a direct umedia lookup. Past this, offer a retry.
    Timer {
        id: openGuard
        interval: 45000
        onTriggered: if (player.opening) {
            DebugRelay.mark("resolve-timeout " + player.openToken)
            player.finishOpen({ httpStatus: 0, retryable: true })
        }
    }
    // Point the player at a resolved stream (or at nothing: a failed resolve) without starting it.
    function applyStream(info) {
        tvEpisodeStarted = false
        streamInfo = info
        streamInfoEntryId = String(entry.id || "")
        if (info && info.directRef && entry.id !== undefined) {
            showDirectRefId = String(entry.id)
            showDirectRef = String(info.directRef)
        } else if (info && info.tvSeries && info.tvSeries.ref && entry.id !== undefined) {
            showDirectRefId = String(entry.id)
            showDirectRef = String(info.tvSeries.ref)
        }
        videoUrl = streamInfo.videoUrl || ""
        vlc.httpUserAgent = streamInfo.userAgent || ""
        vlc.httpReferrer = streamInfo.referer || ""
        // The gateway's look at the file itself (legacy .avi: B-frames or not) — decides the decoder.
        vlc.sourceHints = streamInfo.video || ({})
        player.applyStreamCredits(streamInfo)   // and, when it already knows, where the credits begin
        player.applyStreamIntro(streamInfo)     // ... and where the opening is
        // A YouTube clip's 1080p is a picture-only file: its sound comes as a second track, which the
        // engine plays along (ExoPlayer merges it, libVLC adds a slave). "" for everything else — set on
        // every open, so a clip's sound never sticks to the next film.
        vlc.audioSlave = player.ambient ? "" : (streamInfo.audioUrl || "")   // the screensaver is silent
        vlc.source = videoUrl
        // Sidecar subtitles (local files): attach as SPU slaves; they appear in the "Субтитры" menu.
        var subs = []
        if (streamInfo.subtitles)
            for (var i = 0; i < streamInfo.subtitles.length; i++)
                if (streamInfo.subtitles[i] && streamInfo.subtitles[i].url) subs.push(streamInfo.subtitles[i].url)
        vlc.setSubtitleSlaves(subs)
    }
    // Switch the embedded audio track (Umedia .mkv carries dub renditions in-file).
    property bool sampleActive: false
    property int sampleAnchor: 0
    property string sampleOriginal: ""
    property bool sampleWasPlaying: false
    property bool sampleAtEnd: false
    property bool sampleStarted: false
    function forgetSample() { sampleActive=false; sampleAtEnd=false }
    function audition(index) {
        const tr=dubItems[index]
        if (!tr || vlc.audioTracks.length<2 || vlc.durationMs<=0 || !mayResumeKids()) return
        if (!sampleActive) { sampleOriginal=String(vlc.audioTrack); sampleAnchor=vlc.positionMs; sampleWasPlaying=vlc.playing }
        if (sampleAnchor<200) return
        sampleActive=true; sampleAtEnd=false; sampleStarted=false
        DebugRelay.mark("audio-sample at "+sampleAnchor+" ms")
        vlc.setAudioTrack(tr.id); vlc.seek(Math.max(0,sampleAnchor-5000)); vlc.resume()
    }
    function endSample(commit) {
        if (!sampleActive) return
        const original=sampleOriginal, anchor=sampleAnchor, wasPlaying=sampleWasPlaying
        if (!commit) vlc.setAudioTrack(original)
        DebugRelay.mark("audio-sample "+(commit?"kept":"restored")+" at "+anchor+" ms")
        vlc.seek(anchor)
        if (wasPlaying && mayResumeKids()) vlc.resume(); else vlc.pause()
        forgetSample()
    }
    function applyAudioPreference() {
        if (sampleActive) return
        const preferred = Settings.audioFor(String(entry.id || ""),vlc.audioTracks)
        if (!preferred) return
        const selected = vlc.audioTracks.find(function(t){return String(t.id)===preferred})
        if (selected) { if (String(vlc.audioTrack)!==preferred) vlc.setAudioTrack(preferred); player.dub=selected.name }
    }
    function selectTrack(id, name) {
        vlc.setAudioTrack(id)
        player.dub = name || ("track" + id)
        if (entry.id && name) Settings.setShowAudio(entry.id, name)   // #17: remember this dub for the show
    }
    function fmt(ms) {
        var s = Math.max(0, Math.round(ms / 1000))
        var h = Math.floor(s / 3600), m = Math.floor((s % 3600) / 60), ss = s % 60
        return h + ":" + ("0" + m).slice(-2) + ":" + ("0" + ss).slice(-2)
    }
    // Signed jump size for the pending-seek badge («+2:30»); the minus is the typographic one, to match
    // the «−10» button next to it.
    function fmtDelta(ms) {
        var s = Math.round(Math.abs(ms) / 1000)
        return (ms < 0 ? "−" : "+") + Math.floor(s / 60) + ":" + ("0" + (s % 60)).slice(-2)
    }
    // ---- what plays next ---------------------------------------------------------------------
    // Catalog.nextEpisode() answers from memory and never fabricates a listing: it crosses into the
    // next season when this one ends, returns nothing when the show is over, and flags a `guessed`
    // answer when it has no real listing for this season (an out-of-catalog series). A guess is
    // refined in the background — requestSeries() is the async twin of the title screen's blocking
    // resolve, so pulling the listing mid-playback can't stall the picture.
    property var _seriesAsked: ({})   // season -> already requested for this entry
    function refreshNext() {
        player.refreshEpName()   // same triggers: a new episode, a season listing that just landed
        if (!player.isSeries) { player.nextTarget = null; return }
        var s = player.entry.s || 1
        var n = Catalog.nextEpisode(player.entry.id, s, player.entry.e || 0)
        if (!n || n.e === undefined) { player.nextTarget = null; return }
        player.nextStillFailed = false
        if (!player.nextTarget || player.nextTarget.s!==n.s || player.nextTarget.e!==n.e) player.spoilerRevealed=false
        player.nextTarget = { s: n.s, e: n.e, guessed: n.guessed === true,
                              description: n.overview || n.desc || n.description || "",
                              name: (n.title !== undefined && n.title !== "") ? n.title : ("Серия " + n.e),
                              // The episode's own frame, when the listing carries one — the card's picture.
                              still: (n.still !== undefined && n.still !== null) ? String(n.still) : "" }
        if (n.guessed === true) player.askSeries(n.s)
    }
    property bool nextStillFailed: false   // the still 404'd: the card falls back to the show's poster
    function askSeries(s) {
        if (Streams.deviceSeriesEnabled && !KidsMode.active && (!player.videoUrl || player.opening)) return
        if (player._seriesAsked[s] === true) return
        player._seriesAsked[s] = true
        Catalog.requestSeries(player.entry.id, s, player.tImdbId, "", player.streamInfo.tvSeries ? player.streamInfo.tvSeries.ref : "")
    }
    // The listing request fails instantly while the gateway is unreachable (TV powered on before the
    // PC is a normal morning). Without this the target stayed a guess for the whole episode even
    // after the gateway came back — no episode name, and no auto-next at the end.
    Timer {
        interval: 30000; repeat: true
        running: player.hasNext && !player.nextVerified && !player.pip
        onTriggered: { player._seriesAsked = ({}); player.refreshNext() }
    }
    Connections {
        target: Catalog
        function onSeriesReady(id, season, seasons) { if (id === player.entry.id) player.refreshNext() }
    }
    // m:ss — the card can now sit through a whole minute of credits, not just the last 15 s.
    function cd(ms) {
        var s = Math.max(0, Math.ceil(ms / 1000))
        return Math.floor(s / 60) + ":" + ("0" + (s % 60)).slice(-2)
    }
    // Kids mode (docs/27-kids-mode.md): a row of episodes (the profile's inRow, 3 unless the grown-ups changed it), then
    // a break of breakMin minutes — the next does not start by itself, by «След. серия», by voice or from the title
    // page; the break screen leads back to the kids Home, which waits it out. KidsMode counts the row, so leaving the
    // player does not start a new one: only a rest as long as the break does.
    property bool kidsBreak: false
    // An episode of a series starts (the first, or the next in place): it joins the row — or, the row being full,
    // the break comes instead and nothing is played.
    function kidsRowStart() {
        if (!KidsMode.active || player.ambient || player.isClip || !player.isSeries) return true
        // A break already on (a restart straight into the player, a command from HA): its screen, nothing counted.
        if (KidsMode.timeState === "break") { player.kidsBreak = true; vlc.pause(); return false }
        if (KidsMode.noteEpisode(String(entry.id) + "|" + (entry.s || 0) + "|" + (entry.e || 0))) return true
        player.kidsBreak = true
        vlc.pause()
        KidsMode.startBreak()
        DebugRelay.mark("kids: the row is full — a break instead of " + entry.id + " s" + entry.s + "e" + entry.e)
        return false
    }
    // Kids screen time (stage 4, KidsMode): «Осталось 5 минут» once; when the day's time is up (or it is
    // bedtime) an episode ending within 10 minutes is let finish, anything longer stops now — then the
    // kids Home shows «На сегодня всё». Also refuses to start at all once the time is up.
    property bool kidsWarnShown: false
    property bool kidsLastEp: false
    property bool askToFinish: false
    Connections {
        target: KidsMode
        function onTimeChanged() { player.kidsTimeCheck() }
        function onEpisodeRulesChanged() { if (KidsMode.active) player.refreshNext() }
    }
    function kidsTimeCheck() {
        if (!KidsMode.active || player.ambient) return
        var st = KidsMode.timeState
        if (st==="over" && KidsMode.mayFinish(entry.id,entry.s||0,entry.e||0,childSession)) {
            player.kidsLastEp=true; player.askToFinish=false; return
        }
        if (st === "warn" && !player.kidsWarnShown) { player.kidsWarnShown = true; kidsToast.show() }
        if ((st === "over" || st === "bed" || (st === "break" && !player.kidsBreak)) && !player.kidsLastEp) {
            if (vlc.durationMs > 0 && player.remainingMs >= 0 && player.remainingMs <= 10 * 60000) {
                player.kidsLastEp = true
                kidsToast.show()
            } else if (st==="over" && player.isSeries && childSession) {
                if (!player.askToFinish) {
                    saveProgress(true)
                    player.askToFinish = true
                    vlc.pause()
                    DebugRelay.mark("kids-time-finish-request")
                }
            } else {
                saveProgress(true)
                vlc.pause()
                player.back()
            }
        }
    }
    function goNext() {
        if (entry.youtubePlaylist) { if (canNext) playlistNextRequested(); return }
        if (player.hasNextMovie) {
            if (filmPlaylist.visible) return
            if (!filmQueue.busy) {
                player.toast("Ищем источник для следующего фильма…", "search")
                filmQueue.choose(filmQueue.index + 1)
            }
            return
        }
        if (player.nextTarget === null) { player.clipAdvance(); return }   // a clip: the radio's next one
        if (KidsMode.active && (player.kidsLastEp || KidsMode.timeState === "over" || KidsMode.timeState === "bed")) {
            saveProgress(true)
            player.back()
            return
        }
        if (KidsMode.active && KidsMode.rowFull && player.isSeries) {
            saveProgress(true)
            vlc.pause()
            player.kidsBreak = true
            KidsMode.startBreak()
            DebugRelay.mark("kids: a break after " + KidsMode.inRow + " episodes in a row")
            return
        }
        console.log("Player: next episode -> s" + player.nextTarget.s + "e" + player.nextTarget.e)
        saveProgress(true)
        player.nextEp(player.nextTarget.s, player.nextTarget.e)
    }

    // I1 — execute a command relayed from the phone web-remote (Main.qml → RemoteRelay). The player owns
    // vlc, so the routing for transport actions lives here; "stop" is handled window-side in Main.qml.
    function handleRemote(action, arg) {
        if (action === "playpause" && !vlc.playing && !mayResumeKids()) return
        if (player.kidsBreak) { if (action === "playpause") player.back(); return }   // the break holds
        if (action === "playpause") { vlc.togglePlay(); player.wake() }
        else if (action === "seek") { player.jumpNow(arg ? parseInt(arg) : 0); player.wake() }
        else if (action === "vol")  { vlc.changeVolume(arg ? parseInt(arg) : 0) }
        else if (action === "next") { if (canNext) goNext() }
    }
    // Трой's second batch (Main.qml voiceMedia → Haiku::mediaCommand): subtitles, the dub, the speed, the
    // sleep timer, what is left — done here and returned as what his card needs, {handled, ok, done, …}.
    // dir: subtitles +1 on / −1 off / 0 toggle, the speed ±1 a step, the sleep timer −1 off; rate: an exact
    // speed (0 = a step); ms: the sleep timer's length; target: "ru" / "en" subtitles.
    function voiceExtra(cmd, ms, target, dir, rate, gen) {
        var r = { handled: true, ok: true, done: cmd }
        if (cmd === "subs") {
            var tracks = vlc.subtitleTracks
            var on = dir > 0 || (dir === 0 && vlc.subtitleTrack === "")
            r.on = on
            if (!on) { vlc.setSubtitleTrack(""); return r }
            var want = target === "ru" ? /рус|russian|^ru\b/i : target === "en" ? /англ|english|^en\b/i : /рус|russian|^ru\b/i
            var pick = -1
            for (var i = 0; i < tracks.length && pick < 0; i++) if (want.test(String(tracks[i].name))) pick = i
            if (pick < 0 && target === "" && tracks.length > 0) pick = 0      // no Russian one: the first there is
            if (pick < 0) { r.ok = false; return r }
            vlc.setSubtitleTrack(tracks[pick].id)
            r.label = String(tracks[pick].name)
            return r
        }
        if (cmd === "dub") {
            var a = vlc.audioTracks
            if (a.length < 2) { r.ok = false; return r }
            var cur = 0
            for (var j = 0; j < a.length; j++) if (a[j].id === vlc.audioTrack) cur = j
            var nx = a[(cur + 1) % a.length]
            r.from = String(a[cur].name)
            player.selectTrack(nx.id, nx.name)
            r.label = String(nx.name)
            return r
        }
        if (cmd === "speed") {
            var from = vlc.playbackRate, to = rate > 0 ? rate : from
            if (rate <= 0) {
                var k = 2
                for (var s = 0; s < speedSteps.length; s++) if (Math.abs(speedSteps[s] - from) < 0.01) k = s
                var nk = Math.max(0, Math.min(speedSteps.length - 1, k + (dir < 0 ? -1 : 1)))
                if (nk === k) { r.ok = false; r.x = from; r.from = from; return r }   // already the fastest / slowest
                to = speedSteps[nk]
            }
            vlc.playbackRate = to
            r.x = to; r.from = from
            return r
        }
        if (cmd === "sleep") {
            if (dir < 0 || ms <= 0) { player.sleepMin = 0; player.sleepDimOff(); r.min = 0; return r }
            Settings.setEpisodeSleep(false)
            player.sleepMin = Math.max(1, Math.round(ms / 60000))
            sleepTimer.restart()                       // «через 30 минут» counts from now, not from the last tick
            r.min = player.sleepMin
            return r
        }
        if (cmd === "remain") {
            if (vlc.durationMs <= 0) { r.ok = false; r.ms = 0; return r }
            r.ms = Math.max(0, vlc.durationMs - vlc.positionMs)
            r.frac = vlc.positionMs / vlc.durationMs
            return r
        }
        if (cmd === "autoSkip") {
            if (!player.isSeries || String(entry.id || "") === "") {
                r.ok = false
                r.label = "Автоперемотка работает только для сериалов"
                return r
            }
            var sid = String(entry.id)
            var nextOn = dir > 0 ? true : dir < 0 ? false : !player.autoSkipIntroEnabled
            Settings.setShowSkipIntro(sid, nextOn)
            r.on = nextOn
            r.label = player.tTitle
            return r
        }
        if (cmd === "song") {
            if (KidsMode.active || player.ambient || player.kv3d) return { handled: false }
            if (player.isMusicClip) {
                r.title = player.tTitle
                r.artist = ""
                r.cover = player.tPoster.indexOf("http") === 0 ? player.tPoster : ""
                return r
            }
            var vgen = Number(gen || 0)
            if (!AudioTools.available || player.opening || (player.videoUrl === "" && !player.streamInfo.audioUrl)) {
                var why = !AudioTools.available ? "Распознавание треков работает через шлюз" : "Видео ещё загружается"
                Qt.callLater(function () { if (vgen > 0) Haiku.songRecognizeResult(vgen, false, "", "", "", why) })
                return { handled: true, pending: true }
            }
            player.recognizeCurrentSong(vgen)
            return { handled: true, pending: true }
        }
        return { handled: false }                     // «Моё»: the music player's
    }

    // ---- player extras: speed(#10) chapters(#11) sleep(#12) normalize(#13) sub-scale(#15) A-B(#16) ----
    property bool extrasOpen: false
    property int  extrasIdx: 0
    property int  sleepMin: 0              // 0 = off; whole minutes until auto-pause
    property int  abA: -1                  // A point (ms), -1 = unset
    property int  abB: -1                  // B point (ms), -1 = unset
    readonly property var speedSteps: [0.5, 0.75, 1.0, 1.25, 1.5, 2.0]
    readonly property var sleepSteps: [0, 15, 30, 45, 60]
    function cycleSpeed(dir) {
        var i = 2; for (var k = 0; k < speedSteps.length; k++) if (Math.abs(speedSteps[k] - vlc.playbackRate) < 0.01) i = k
        vlc.playbackRate = speedSteps[Math.max(0, Math.min(speedSteps.length - 1, i + dir))]
    }
    function cycleSleep(dir) {
        for (var k = dir > 0 ? 0 : sleepSteps.length - 1; k >= 0 && k < sleepSteps.length; k += dir > 0 ? 1 : -1) {
            if (dir > 0 ? sleepSteps[k] > player.sleepMin : sleepSteps[k] < player.sleepMin) {
                Settings.setEpisodeSleep(false)
                player.sleepMin = sleepSteps[k]
                if (player.sleepMin > 0) sleepTimer.restart()
                return
            }
        }
    }
    function bumpSub(d) { vlc.subtitleScale = Math.max(0.5, Math.min(3.0, Math.round((vlc.subtitleScale + d) * 100) / 100)) }
    // ---- the opening: leader / recap / title sequence ---------------------------------------------
    // The gateway compares an episode's frames with its siblings' (tools/detect_intro.py, server/Intro.h)
    // and reports {intro:{startMs,endMs,siblings}, leader:{endMs}, recap:{startMs,endMs}, exact}. Until
    // it knows, the old rule stands: a button for the first 90 s that jumps 85 s ahead. With an answer
    // the button shows during the title sequence (and, as «Пропустить рекап», during the recap) and
    // lands exactly after it; «Пропуск заставок» in the settings then skips the leader and an EXACT
    // title sequence (two or more siblings agree) on its own. The recap is never skipped unasked.
    property var introInfo: null
    property string introStatus: ""
    readonly property var introSeg: (introInfo !== null && introInfo.intro !== undefined && introInfo.intro !== null
                                     && introInfo.intro.endMs !== undefined) ? introInfo.intro : null
    readonly property var recapSeg: (introInfo !== null && introInfo.recap !== undefined && introInfo.recap !== null
                                     && introInfo.recap.endMs !== undefined) ? introInfo.recap : null
    readonly property int leaderEndMs: (introInfo !== null && introInfo.leader !== undefined && introInfo.leader !== null
                                        && introInfo.leader.endMs !== undefined) ? introInfo.leader.endMs : 0
    readonly property bool introExact: introInfo !== null && introInfo.exact === true
    readonly property bool openingKnown: introSeg !== null || recapSeg !== null || leaderEndMs > 0
    function applyStreamIntro(info) {
        var i = (info && info.intro !== undefined && info.intro !== null) ? info.intro : null
        if (i !== null && i.intro === undefined && i.recap === undefined && i.leader === undefined) i = null
        player.introInfo = i
        player.introStatus = i !== null ? "ready" : ""
    }
    // What the button offers right now: "intro" during the title sequence, "recap" during the recap.
    readonly property string skipKind: {
        if (!player.isSeries || player.pip) return ""
        var p = vlc.positionMs
        if (player.openingKnown) {
            if (player.introSeg !== null && p >= player.introSeg.startMs - 500 && p < player.introSeg.endMs - 300) return "intro"
            if (player.recapSeg !== null && p >= player.recapSeg.startMs - 300 && p < player.recapSeg.endMs - 300) return "recap"
            return ""
        }
        return (p > 1500 && p < 90000) ? "intro" : ""   // nothing known: the old fixed window
    }
    property int introUndoMs: -1
    Timer { id:introUndoTimer; interval:6500; onTriggered:player.introUndoMs=-1 }
    readonly property string introButton: introUndoMs>=0 ? "Вернуться" : skipKind==="recap" ? "Пропустить рекап" :
                                         !openingKnown ? "Вперёд на 85 с" : "Пропустить интро"
    function skipIntro() {
        if (introUndoMs>=0) { const before=introUndoMs; introUndoMs=-1; introUndoTimer.stop(); vlc.seek(before); return }
        if (player.skipKind === "intro" && player.introSeg !== null) { vlc.seek(player.introSeg.endMs); return }
        if (player.skipKind === "recap" && player.recapSeg !== null) { vlc.seek(player.recapSeg.endMs); return }
        if (!player.skipKind || vlc.durationMs<=0) return
        introUndoMs=vlc.positionMs; introUndoTimer.restart()
        vlc.seek(Math.min(vlc.durationMs, vlc.positionMs + 85000))
    }
    // Automatic skips (per-series override if set, else global Settings.skipIntro), each once per episode
    // and only when playback runs INTO the segment from before it — a viewer who seeks into the middle of the title is left alone.
    readonly property bool autoSkipIntroEnabled: (Settings.showSkipIntroRev >= 0) && Settings.skipIntroFor(String(entry.id || ""))
    property bool leaderSkipped: false
    property bool introSkipped: false
    property string skipToast: ""
    property string toastIcon: "check"
    Timer { id: skipToastTimer; interval: 3000; onTriggered: player.skipToast = "" }
    function toast(text, icon) {
        player.toastIcon = icon || "check"
        player.skipToast = text
        skipToastTimer.restart()
    }
    Connections {
        target: vlc
        function onPositionMsChanged() {
            if (!player.autoSkipIntroEnabled || !player.ready || player.pip || !player.isSeries) return
            var p = vlc.positionMs
            if (!player.leaderSkipped && player.leaderEndMs >= 3000 && p >= 0 && p < player.leaderEndMs - 500) {
                player.leaderSkipped = true
                DebugRelay.mark("skip leader -> " + player.leaderEndMs)
                vlc.seek(player.leaderEndMs)
                return
            }
            if (!player.introSkipped && player.introExact && player.introSeg !== null
                    && p >= player.introSeg.startMs && p < player.introSeg.startMs + 1500) {
                player.introSkipped = true
                DebugRelay.mark("skip intro " + player.introSeg.startMs + " -> " + player.introSeg.endMs)
                vlc.seek(player.introSeg.endMs)
                player.toast("Заставка пропущена")
            }
        }
    }
    function markAB() {
        if (player.abA < 0) player.abA = vlc.positionMs
        else if (player.abB < 0) { player.abB = vlc.positionMs; if (player.abB < player.abA) { var t = player.abA; player.abA = player.abB; player.abB = t } }
        else { player.abA = -1; player.abB = -1 }   // third toggle clears the loop
    }
    readonly property bool inIntroWindow: player.skipKind !== "" || introUndoMs>=0
    function sourceLabel(s) {
        var m = { umedia: "Umedia", jellyfin: "Jellyfin", plex: "Plex", subsonic: "Subsonic", dlna: "DLNA",
                  podcast: "Подкаст", music: "Музыка", local: "HDD", download: "Скачано" }
        return (s && m[s]) ? m[s] : (s || "Источник")
    }
    // Extras panel: the list of rows that are actually VISIBLE right now. "Главы" only exists when the
    // stream has chapters and "Пропустить интро" only inside the intro window — walking raw indices
    // used to park the highlight on an invisible row (focus vanished until the next keypress).
    // 7–9 (озвучка, субтитры, качество) open their own menus; they were pills on the control band until
    // 19.10.2026. Listed first: they are what the panel is opened for most. (10, «Источник» — a torrent
    // release instead of the title's own source — went with torrents on 2026-10-23.)
    readonly property var extrasRows: {
        var a = [7, 8, 9, 10, 0, 1, 2]
        if (Qt.platform.os === "android" && Haiku.enabled) a.push(11)
        if (vlc.chapterCount > 0) a.push(3)
        a.push(4); a.push(5)
        if (player.isSeries) { a.push(12); a.push(16) }
        a.push(13,14,15)
        if (player.inIntroWindow) a.push(6)
        return a
    }
    // Not in kids mode: dub, subtitles, speed, quality are the grown-ups' (the player keeps its defaults).
    function openExtras() { if (KidsMode.active) return; player.pop = ""; player.extrasIdx = player.extrasRows[0]; player.extrasOpen = true }
    readonly property string qualityLabel: {
        if (statsData.height > 0) return statsData.height + "p"
        var choice = qualList.find(function (item) { return item.id === player.currentQualityId })
        return choice ? choice.name : "Исходный поток"
    }
    readonly property string dubLabel: {
        for (var i = 0; i < vlc.audioTracks.length; i++)
            if (vlc.audioTracks[i].id === vlc.audioTrack)
                return (vlc.audioTracks[i].name && vlc.audioTracks[i].name.length) ? String(vlc.audioTracks[i].name) : ("Дорожка " + (i + 1))
        return vlc.audioTracks.length > 0 ? "Дорожка 1" : "—"
    }
    // The pill's second line: what is on now, shortest first.
    readonly property string settingsSub: [player.qualityLabel, vlc.subtitleTrack === "" ? "" : "субтитры"].filter(function (x) { return x !== "" }).join(" · ") || "Озвучка, субтитры…"
    function extrasStep(dir) {
        var a = player.extrasRows, i = a.indexOf(player.extrasIdx)
        if (i < 0) i = 0
        player.extrasIdx = a[Math.max(0, Math.min(a.length - 1, i + dir))]
    }
    function extraLabel(i) {
        if (i === 6) return introButton
        if (i === 16) return "Автопропуск заставок"
        return ["Скорость", "Размер субтитров", "Ровная громкость", "Главы", "Таймер сна", "A-B повтор", "Пропустить интро",
                "Озвучка", "Субтитры", "Качество", "Сдвиг звука фильма", "Микрофон на время фильма", "До конца этой серии", "Оформление субтитров", "Отступ субтитров снизу", "Скрывать спойлеры"][i]
    }
    function extraValue(i) {
        if (i === 0) return vlc.playbackRate + "×"
        if (i === 1) return Math.round(vlc.subtitleScale * 100) + "%"
        if (i === 2) return vlc.audioNormalize ? "Вкл" : "Выкл"
        if (i === 3) return vlc.chapterCount > 0 ? ((vlc.currentChapter + 1) + " / " + vlc.chapterCount) : "—"
        if (i === 4) return player.sleepMin > 0 ? (player.sleepMin + " мин") : "Выкл"
        if (i === 5) return player.abA < 0 ? "Выкл" : (player.abB < 0 ? "точка A" : "A–B вкл")
        if (i === 6) return ""
        if (i === 7) return vlc.audioTracks.length > 1 ? player.dubLabel : "одна дорожка"
        if (i === 8) return player.subsLabel
        if (i === 12) return stopAfterEpisode ? "Остановиться в конце" : "Выкл"
        if (i === 16) {
            var sid = String(entry.id || "")
            if (!player.autoSkipIntroEnabled) return Settings.hasShowSkipIntro(sid) ? "Выкл (сериал)" : "Выкл"
            return Settings.hasShowSkipIntro(sid) ? "Вкл (сериал)" : "Вкл"
        }
        if (i === 13) return Settings.subtitlePreset==="box" ? "На тёмной подложке" : "С контуром"
        if (i === 14) return Settings.subtitleBottom+"%"
        if (i === 15) return Settings.hideEpisodeSpoilers ? "Вкл" : "Выкл"
        if (i === 11) return Haiku.filmMuted ? "Выключен" : "Включён"
        if (i === 10) return player.contentDelayMs + " мс"
        if (i === 9) return player.qualityLabel
        return ""
    }
    function extraAct(i, dir) {   // dir: -1/+1 for adjust, 0 for activate/toggle
        if (i === 12) { const enable=!stopAfterEpisode; sleepClock=Date.now(); Settings.setEpisodeSleep(enable); if (enable) sleepMin=0; return }
        if (i === 16) {
            var sid = String(entry.id || "")
            if (sid !== "") {
                var nextOn = !player.autoSkipIntroEnabled
                Settings.setShowSkipIntro(sid, nextOn)
                player.toast(nextOn ? "Автопропуск включён для этого сериала" : "Автопропуск выключен для этого сериала")
            }
            return
        }
        if (i === 13 || i === 14) {
            if (i===13) Settings.subtitlePreset=Settings.subtitlePreset==="box" ? "outline" : "box"
            else Settings.subtitleBottom=Math.max(2,Math.min(22,Settings.subtitleBottom+(dir<0?-2:2)))
            subPreview.restart()
            if (vlc.engineName!=="exo" && vlc.subtitleTrack!=="") subApply.restart()
            return
        }
        if (i === 15) { Settings.hideEpisodeSpoilers=!Settings.hideEpisodeSpoilers; spoilerRevealed=false; return }
        if (i === 11) { Haiku.filmMuted = !Haiku.filmMuted; return }
        if (i === 10) {
            player.contentDelayMs = dir ? Math.max(-10000, Math.min(10000, player.contentDelayMs + 50 * dir)) : 0
            vlc.audioDelayMs = Settings.syncMs + player.contentDelayMs
            player.saveProgress(true)
            return
        }
        if (i >= 7) {                // a menu of its own, over the band (Back from it returns here)
            if (dir !== 0) return
            if ((i === 7 && vlc.audioTracks.length < 2) || (i === 9 && player.qualList.length < 2)) return
            player.extrasOpen = false
            player.popFromExtras = true
            var kind = i === 7 ? "dub" : i === 8 ? "subs" : "quality"
            player.popIdx = player.popStartIdx(kind)
            player.pop = kind
            return
        }
        if (i === 0) player.cycleSpeed(dir === 0 ? 1 : dir)
        else if (i === 1) player.bumpSub((dir === 0 ? 1 : dir) * 0.1)
        else if (i === 2) {
            // The saved setting, not this player only: it is for every film from now on. ExoPlayer
            // applies it at once; VLC builds it into its instance, so there it starts with the next video.
            Settings.audioLevel = !Settings.audioLevel
            if (vlc.engineName !== "exo") player.toast("Ровная громкость — со следующего видео")
        }
        else if (i === 3) { if (dir < 0) vlc.prevChapter(); else vlc.nextChapter() }
        else if (i === 4) player.cycleSleep(dir === 0 ? 1 : dir)
        else if (i === 5) player.markAB()
        else if (i === 6) { player.skipIntro(); player.extrasOpen = false }
    }

    Timer {   // sleep timer: tick whole minutes, pause when it reaches zero
        id: sleepTimer; interval: 60000; repeat: true; running: player.sleepMin > 0
        onTriggered: {
            if (player.sleepMin <= 1) { player.sleptOut = true; player.sleepMin = 0; vlc.pause() }
            else player.sleepMin -= 1
        }
    }
    // The sleep timer's last minute (also Трой's «выключи через 30 минут»): the picture dims slowly, so the
    // pause does not come as a jolt and someone still watching sees it coming. After the pause the dim stays
    // until a key or play; the timer switched off takes it away at once.
    property real sleepDim: 0
    property bool sleptOut: false
    NumberAnimation { id: sleepDimIn; target: player; property: "sleepDim"; to: 0.65; duration: 60000; easing.type: Easing.InOutQuad }
    NumberAnimation { id: sleepDimOut; target: player; property: "sleepDim"; to: 0; duration: 500 }
    function sleepDimOff() {
        sleepDimIn.stop()
        player.sleptOut = false
        if (player.sleepDim > 0) sleepDimOut.restart()
    }
    onSleepMinChanged: {
        if (sleepMin === 1) { if (!sleepDimIn.running) sleepDimIn.restart() }
        else if (sleepMin > 1 || !sleptOut) sleepDimOff()
    }
    Connections {
        target: vlc
        function onPlayingChanged() { if (vlc.playing && player.sleepMin === 0 && player.sleepDim > 0) player.sleepDimOff() }
    }
    Connections {   // A-B loop: jump back to A whenever B is reached
        target: vlc
        function onPositionMsChanged() {
            if (player.abA >= 0 && player.abB > player.abA && vlc.positionMs >= player.abB) vlc.seek(player.abA)
        }
    }
    function dismissNext() { nextDismissed = true }
    property int errIdx: 0        // focus inside the error overlay: 0 = Повторить, 1 = Назад
    // ---- digital-stream song recognition («Что за песня играет в этом фильме?») ------------------
    readonly property bool canRecognize: !KidsMode.active && !player.ambient && !player.kv3d
                                         && !player.isMusicClip && AudioTools.available
    property bool recognizeBusy: false
    property var recognizeResult: null       // {title, artist, album, year, genre, cover, rawCover, query, ytMusicRef, ytMusicTitle, ytMusicPoster}
    property int recognizeIdx: 0             // 0 = Открыть в Музыке, 1 = В «Моё» (when ytMusicRef), last = Закрыть
    property bool recognizeSaved: false
    property int _recSeq: 0
    property int _recVoiceGen: 0
    readonly property bool recognizePopShown: recognizeResult !== null && !player.pip && !player.ambient
    readonly property var recognizeActions: {
        if (!recognizeResult) return []
        var a = [{ id: "open", text: "Открыть в Музыке" }]
        if (String(recognizeResult.ytMusicRef || "") !== "")
            a.push({ id: "save", text: player.recognizeSaved ? "В «Моё» ✓" : "В «Моё»" })
        a.push({ id: "close", text: "Закрыть" })
        return a
    }
    Timer {
        id: recognizeHideTimer
        interval: 22000
        onTriggered: player.dismissRecognize()
    }
    function dismissRecognize() {
        recognizeHideTimer.stop()
        player.recognizeResult = null
        player.recognizeIdx = 0
        player.recognizeSaved = false
    }
    function currentAudioStreamIndex() {
        var tr = vlc.audioTracks
        for (var i = 0; i < tr.length; i++) {
            if (tr[i].id === vlc.audioTrack) return i
        }
        return 0
    }
    function cancelRecognizeVoice(reason) {
        if (player._recVoiceGen > 0) {
            var g = player._recVoiceGen
            player._recVoiceGen = 0
            Haiku.songRecognizeResult(g, false, "", "", "", reason || "Видео сменилось")
        }
    }
    function recognizeCurrentSong(voiceGen) {
        if (!player.canRecognize) {
            if (voiceGen > 0) Haiku.songRecognizeResult(voiceGen, false, "", "", "", "Распознавание треков работает через шлюз")
            else player.toast("Распознавание треков работает через шлюз")
            return
        }
        if (player.recognizeBusy) {
            if (voiceGen > 0) Haiku.songRecognizeResult(voiceGen, false, "", "", "", "Уже слушаю трек…")
            else player.toast("Уже слушаю трек…")
            return
        }
        var srcUrl = String(player.videoUrl || "")
        var audioUrl = String((player.streamInfo && player.streamInfo.audioUrl) || "")
        if (srcUrl === "" && audioUrl === "") {
            if (voiceGen > 0) Haiku.songRecognizeResult(voiceGen, false, "", "", "", "Видео ещё загружается")
            else player.toast("Видео ещё загружается")
            return
        }
        player.dismissRecognize()
        player.recognizeBusy = true
        player._recVoiceGen = voiceGen > 0 ? voiceGen : 0
        var seq = ++player._recSeq
        var reqEntryId = String(entry.id || "")
        var params = {
            url: srcUrl,
            audioUrl: audioUrl,
            id: reqEntryId,
            s: entry.s || 0,
            e: entry.e || 0,
            posMs: Math.max(0, vlc.positionMs),
            userAgent: String((player.streamInfo && player.streamInfo.userAgent) || ""),
            referer: String((player.streamInfo && player.streamInfo.referer) || ""),
            audioTrack: player.currentAudioStreamIndex()
        }
        DebugRelay.mark("recognize start " + reqEntryId + " @" + params.posMs + "ms track=" + params.audioTrack)
        AudioTools.recognizeTrack(params, function (ok, data, error) {
            if (seq !== player._recSeq || String(entry.id || "") !== reqEntryId) {
                if (voiceGen > 0 && player._recVoiceGen === voiceGen) {
                    player._recVoiceGen = 0
                    Haiku.songRecognizeResult(voiceGen, false, "", "", "", "Видео сменилось")
                }
                return
            }
            player.recognizeBusy = false
            if (voiceGen > 0 && player._recVoiceGen === voiceGen) player._recVoiceGen = 0
            if (!ok || !data) {
                var errMsg = error || "Не удалось распознать трек"
                DebugRelay.mark("recognize error: " + errMsg)
                if (voiceGen > 0) Haiku.songRecognizeResult(voiceGen, false, "", "", "", errMsg)
                else player.toast(errMsg)
                return
            }
            if (data.found !== true || !data.title) {
                DebugRelay.mark("recognize miss")
                if (voiceGen > 0) Haiku.songRecognizeResult(voiceGen, false, "", "", "", "Трек в этом фрагменте не распознан")
                else player.toast("Трек в этом фрагменте не распознан")
                return
            }
            DebugRelay.mark("recognize hit: " + (data.artist || "") + " — " + data.title)
            player.recognizeResult = data
            player.recognizeIdx = 0
            player.recognizeSaved = String(data.ytMusicRef || "") !== "" && Watchlist.has(String(data.ytMusicRef))
            recognizeHideTimer.restart()
            if (voiceGen > 0) {
                Haiku.songRecognizeResult(voiceGen, true, String(data.title || ""), String(data.artist || ""),
                                          String(data.rawCover || ""), "")
            }
        })
    }
    function runRecognizeAction(id) {
        var res = player.recognizeResult
        if (!res) return
        recognizeHideTimer.restart()
        if (id === "close") { player.dismissRecognize(); return }
        if (id === "save") {
            var ref = String(res.ytMusicRef || "")
            if (ref === "") return
            var title = String(res.ytMusicTitle || "")
            if (title === "") title = (res.artist ? res.artist + " — " : "") + (res.title || "")
            var card = { id: ref, title: title, poster: String(res.ytMusicPoster || res.cover || ""),
                         type: "movie", source: "ytmusic" }
            Catalog.rememberTitle(card)
            if (!Watchlist.has(ref)) Watchlist.toggle(ref, card)
            player.recognizeSaved = true
            player.toast("Сохранено в «Моё»: " + title)
            return
        }
        if (id === "open") {
            player.saveProgress(true)
            player.dismissRecognize()
            player.openRecognizedSong(res)
        }
    }
    onStreamIdChanged: { errIdx = 0; player.cancelRecognizeVoice("Видео сменилось"); player.dismissRecognize(); player.recognizeBusy = false; ++player._recSeq }

    // ---- D-pad grid ------------------------------------------------------------------------------
    // One grid line per VISUAL line: ←/→ walk the controls that sit next to each other on screen, ↑/↓
    // jump to the line above/below. The previous grid split single visual lines in two — the transport
    // buttons and the pills share one line at the bottom, and so do the dub chips and the audio-sync
    // panel, yet each half was its own "row". «Субтитры» therefore sat to the right of «+10» but could
    // only be reached with Down, and pressing → there did nothing: the button looked unpressable even
    // though OK worked fine on whatever the highlight was actually on.
    // Cells are descriptors { k: what it does, a: optional argument } — nothing keys off a hard-coded
    // row/column number any more, so a line appearing or disappearing can't shift the meaning of one.
    readonly property bool hasRtx: (typeof platformVsr !== "undefined") && platformVsr
    readonly property var grid: {
        var g = []
        // PiP is desktop-only: on the TV there is nothing to browse next to a shrunken player, and
        // the button just took a slot in the remote's path across the top bar.
        var top = [{ k: "back" }]
        if (Qt.platform.os !== "android") top.push({ k: "pip" })
        if (player.hasRtx && !KidsMode.active) top.push({ k: "rtx" })
        g.push(top)                                          // Назад · [PiP] · [RTX]
        if (player.inIntroWindow) g.push([{ k: "skip" }])    // floating «Пропустить интро»
        g.push([{ k: "seek" }])                              // шкала перемотки
        // Озвучка, субтитры, качество, источник live in «Настройки» (the extras panel) since 19.10.2026:
        // the owner found the bottom band too busy, and the audio-sync −/+ there went unused.
        var tr = [{ k: "rew" }, { k: "play" }, { k: "ff" }]        // transport, on the left…
        if (player.canNext) tr.push({ k: "next" })
        if (filmQueue.available) tr.push({ k: "collection" })
        if (player.isSeries) tr.push({ k: "series" })   // «Серии» — first pill, series only
        if (player.isMusicClip) tr.push({ k: "song" })        // «Музыка» — a music video only
        if (player.canRecognize) tr.push({ k: "recognize" })  // «Трек» — Shazam current film/video audio
        if (player.hasYouTubeDetails) tr.push({ k: "youtubeDetails" })
        if (!KidsMode.active) tr.push({ k: "more" })     // …and «Настройки», on the right (not for children)
        g.push(tr)
        return g
    }

    // Highlight only when the plain controls own the input (a popup/panel/PiP takes focus away, and
    // leaving the ring painted underneath made it look like focus was in two places at once).
    readonly property bool dpadOwns: pop === "" && !extrasOpen && !nextPopShown && !recognizePopShown && !pip && !youtubeDetailsOpen
    function cellAt(r, c) {
        var g = player.grid
        return (r >= 0 && r < g.length && c >= 0 && c < g[r].length) ? g[r][c] : null
    }
    function isFoc(k, a) {
        if (!player.dpadOwns || !player.uiVisible) return false
        var f = player.cellAt(dpad.r, dpad.c)
        return !!f && f.k === k && (a === undefined || f.a === a)
    }
    function findCell(k, a) {
        var g = player.grid
        for (var r = 0; r < g.length; r++)
            for (var c = 0; c < g[r].length; c++)
                if (g[r][c].k === k && (a === undefined || g[r][c].a === a)) return { r: r, c: c }
        return null
    }
    function focusOn(k, a) { var p = player.findCell(k, a); if (p) dpad.set(p.r, p.c) }

    // Remember WHICH control is focused, not where it sits: lines appear and disappear mid-playback
    // (audio tracks arriving, the intro window closing, «След. серия» showing up) and a raw row/column
    // would silently slide the highlight onto a different button underneath the user.
    property string focK: "play"
    property var focA: undefined
    function rememberFocus() {
        var f = player.cellAt(dpad.r, dpad.c)
        if (f) { player.focK = f.k; player.focA = f.a }
    }
    function reanchorFocus() {
        if (typeof player.findCell !== "function") return   // deferred into the teardown (MusicPlayerScreen)
        var p = player.findCell(player.focK, player.focA)
        if (p) { dpad.r = p.r; dpad.c = p.c }
    }
    // Deferred: the highlight bindings read `grid`, so re-evaluating it is what emits this signal —
    // moving dpad.r/c from inside that emission writes to a dependency of the binding that is running
    // and the engine (rightly) calls it a loop. callLater also coalesces a burst of grid changes.
    onGridChanged: Qt.callLater(player.reanchorFocus)

    function activate(r, c) {
        var cell = player.cellAt(r, c)
        if (!cell) return
        var k = cell.k
        if (k === "back") player.back()
        else if (k === "pip") player.requestPip()
        else if (k === "series") player.goToSeries()
        else if (k === "collection") filmPlaylist.open()
        else if (k === "rtx") player.toggleRtx()     // was a bare Settings flip — no reload, no resume
        else if (k === "skip") player.skipIntro()
        else if (k === "seek" || k === "play") vlc.togglePlay()
        else if (k === "rew") player.jumpNow(-10000)
        else if (k === "ff") player.jumpNow(10000)
        else if (k === "next") player.goNext()       // was nextEp(): the mouse path saves progress first, this didn't
        else if (k === "song") player.toSong()
        else if (k === "recognize") player.recognizeCurrentSong(0)
        else if (k === "youtubeDetails") player.showYouTubeDetails()
        else if (k === "more") player.openExtras()
    }
    // Open a popup on the CURRENT value instead of always on the first row: the subtitle menu used to
    // land on «Выкл» even with a track running, so the first Down looked like it had skipped a step.
    function popStartIdx(kind) {
        if (kind === "dub") {
            for (var d = 0; d < vlc.audioTracks.length; d++) if (vlc.audioTracks[d].id === vlc.audioTrack) return d
            return 0
        }
        var items = kind === "subs" ? player.subsItems : player.qualList
        var cur = kind === "subs" ? player.subsCurId
                : player.currentQualityId
        for (var i = 0; i < items.length; i++) if (items[i].id === cur) return i
        return 0
    }
    function applyQuality(id) {
        if (qualList.length < 2 || id === currentQualityId) return
        if (!qualList.some(function (item) { return item.id === id })) return
        player.streamId = id
        player.openStream()
    }

    // ---- remote keys -----------------------------------------------------------------------------
    function isOkKey(k)   { return k === Qt.Key_Return || k === Qt.Key_Enter || k === Qt.Key_Select }
    property double backPressedMs: 0
    function isBackKey(k) { return k === Qt.Key_Escape || k === Qt.Key_Back || k === Qt.Key_Backspace }
    function isNavKey(k)  {
        return k === Qt.Key_Up || k === Qt.Key_Down || k === Qt.Key_Left || k === Qt.Key_Right
               || player.isOkKey(k)
    }
    // The remote's dedicated transport buttons (⏯ ⏪ ⏩ ⏭ ⏹). Android delivers them as media keys and
    // nothing here ever looked at those, which is why play/pause and seek did nothing on the remote.
    function mayResumeKids() {
        if (!KidsMode.active || player.ambient) return true
        if (askToFinish || kidsBreak || KidsMode.timeState === "break") return false
        return (KidsMode.timeState !== "over" && KidsMode.timeState !== "bed") || kidsLastEp
    }
    function mediaKey(k) {
        if (!vlc.playing && !mayResumeKids()
            && (k === Qt.Key_MediaPlay || k === Qt.Key_Play || k === Qt.Key_MediaTogglePlayPause)) return true
        // resume(), not play(): play() reloads the stream from the top, and with `resumed` already
        // set nothing would seek back — the dedicated Play key threw the position away.
        if (k === Qt.Key_MediaPlay || k === Qt.Key_Play)          { vlc.resume(); return true }
        if (k === Qt.Key_MediaPause || k === Qt.Key_Pause)        { vlc.pause(); return true }
        if (k === Qt.Key_MediaTogglePlayPause)                    { vlc.togglePlay(); return true }
        if (k === Qt.Key_AudioForward)                            { player.jumpNow(10000);  return true }
        if (k === Qt.Key_AudioRewind)                             { player.jumpNow(-10000); return true }
        // ⏭ jumps to the next episode when there is one, otherwise it is a long skip forward.
        if (k === Qt.Key_MediaNext)     { if (player.canNext) player.goNext(); else player.jumpNow(60000); return true }
        if (k === Qt.Key_MediaPrevious) { vlc.seek(0); return true }
        if (k === Qt.Key_MediaStop || k === Qt.Key_Stop) { player.back(); return true }
        return false
    }

    Dpad {
        id: dpad
        rowsFn: (function () { return player.grid.map(function (row) { return row.length }) })
        // Panels/popups own the keys while open; PiP hands input back to the host window.
        active: player.dpadOwns && !(vlc.status === "error" && !player.gatewayRecovering)
        onActivated: (r, c) => player.activate(r, c)
        onBack: player.pop !== "" ? player.closePop(true) : player.back()
        onRChanged: player.rememberFocus()
        onCChanged: player.rememberFocus()
    }
    Keys.onPressed: (e) => player.handlePlayerKey(e)
    function remoteKey(direction) {
        const keys = {back:Qt.Key_Back, ok:Qt.Key_Return, up:Qt.Key_Up, down:Qt.Key_Down, left:Qt.Key_Left, right:Qt.Key_Right}
        if (keys[direction] !== undefined)
            handlePlayerKey({key:keys[direction], isAutoRepeat:false, accepted:false})
    }
    function handlePlayerKey(e) {
        if (filmPlaylist.visible) { filmPlaylist.handle(e.key); e.accepted = true; return }
        if (filmQueue.busy && player.isBackKey(e.key)) {
            filmQueue.cancel()
            player.skipToast = ""
            player.wake()
            e.accepted = true
            return
        }
        if (finishPin.opened) { finishPin.handleKey(e); e.accepted=true; return }
        if (player.askToFinish) {
            if (player.isBackKey(e.key)) { player.askToFinish=false; player.back() }
            else if (player.isOkKey(e.key)) finishPin.open("finishEpisode",{id:entry.id,s:entry.s,e:entry.e,session:player.childSession})
            e.accepted=true; return
        }

        // The screensaver: any key ends it (the Launcher normally takes this key first and Main closes us).
        if (player.ambient) { player.back(); e.accepted = true; return }
        // Kids mode's break: OK or Back leads back to the kids Home; nothing resumes the film.
        if (player.kidsBreak) {
            if (player.isOkKey(e.key) || e.key === Qt.Key_Back || e.key === Qt.Key_Escape) player.back()
            e.accepted = true
            return
        }
        if (player.kv3d) { player.kv3dKey(e); return }
        if (player.youtubeDetailsOpen) {
            e.accepted = player.mediaKey(e.key) || (!!youtubePanel.item && youtubePanel.item.handle(e.key))
            return
        }
        var wasVisible = player.uiVisible   // read before wake(), so Back can tell "close" from "leave"
        player.wake()
        // Error overlay owns the keys (the Dpad is disabled in this state): ←/→ pick Повторить/Назад,
        // OK activates, Back leaves. Without this the remote was dead on the error screen.
        if (vlc.status === "error" && !player.opening && !player.gatewayRecovering) {
            if (e.key === Qt.Key_Left) { player.errIdx=Math.max(0,player.errIdx-1); e.accepted=true }
            else if (e.key === Qt.Key_Right) { player.errIdx=Math.min(player.errorActions.length-1,player.errIdx+1); e.accepted=true }
            else if (player.isOkKey(e.key)) {
                if (player.errorActions[player.errIdx]) player.errorAction(player.errorActions[player.errIdx].id)
                e.accepted = true
            } else if (player.isBackKey(e.key)) {
                if (player.choosingCopy) player.errorAction("cancel"); else player.back(); e.accepted = true
            }
            return
        }
        // The remote's ⏯ / ⏪ / ⏩ / ⏭ mean the same thing whatever is on screen — they act before any
        // panel gets to swallow them, and whether or not the chrome is up.
        if (player.mediaKey(e.key)) { e.accepted = true; return }
        if (player.extrasOpen) {
            // Navigation walks the VISIBLE rows, and OK routes through extraAct — previously OK did
            // nothing on Скорость / Размер субтитров / Главы / Таймер сна / Пропустить интро.
            if (e.key === Qt.Key_Down) { player.extrasStep(1); e.accepted = true }
            else if (e.key === Qt.Key_Up) { player.extrasStep(-1); e.accepted = true }
            else if (e.key === Qt.Key_Left || e.key === Qt.Key_Right) {
                player.extraAct(player.extrasIdx, e.key === Qt.Key_Right ? 1 : -1)
                e.accepted = true
            } else if (player.isOkKey(e.key)) {
                player.extraAct(player.extrasIdx, 0)
                e.accepted = true
            } else if (player.isBackKey(e.key) || e.key === Qt.Key_M) {
                player.extrasOpen = false; e.accepted = true
            }
            return
        }
        if (player.pop !== "") {
            var items = player.popItems(player.pop)
            if (player.pop==="dub" && e.key===Qt.Key_Right) { player.audition(player.popIdx); e.accepted=true; return }
            if (player.pop==="dub" && e.key===Qt.Key_Left && player.sampleActive) { player.endSample(false); e.accepted=true; return }
            if (e.key === Qt.Key_Down) { player.popIdx = Math.min(items.length - 1, player.popIdx + 1); e.accepted = true }
            else if (e.key === Qt.Key_Up) { player.popIdx = Math.max(0, player.popIdx - 1); e.accepted = true }
            else if (player.isOkKey(e.key)) {
                if (items[player.popIdx]) player.applyPop(player.pop, String(items[player.popIdx].id))
                player.closePop(false); e.accepted = true
            } else if (player.isBackKey(e.key)) { player.closePop(true); e.accepted = true }
            return
        }
        if (player.recognizePopShown) {
            var rlen = player.recognizeActions.length
            recognizeHideTimer.restart()
            if (e.key === Qt.Key_Left) { player.recognizeIdx = Math.max(0, player.recognizeIdx - 1); e.accepted = true }
            else if (e.key === Qt.Key_Right) { player.recognizeIdx = Math.min(rlen - 1, player.recognizeIdx + 1); e.accepted = true }
            else if (player.isOkKey(e.key)) {
                if (player.recognizeActions[player.recognizeIdx])
                    player.runRecognizeAction(player.recognizeActions[player.recognizeIdx].id)
                e.accepted = true
            } else if (player.isBackKey(e.key)) { player.dismissRecognize(); e.accepted = true }
            return
        }
        if (player.nextPopShown) {
            if (e.key === Qt.Key_Left) { player.nextIdx = 0; e.accepted = true }
            else if (e.key === Qt.Key_Right) { player.nextIdx = 1; e.accepted = true }
            else if (player.isOkKey(e.key)) {
                if (player.nextIdx === 0) player.nextCardOk(); else player.dismissNext()
                e.accepted = true
            } else if (player.isBackKey(e.key)) { player.dismissNext(); e.accepted = true }
            return
        }
        // A pending seek owns OK and Back: OK applies the new position now (instead of pausing, which
        // is what OK on the scrubber otherwise does), Back drops the proposal and leaves playback where
        // it is. Both beat waiting out the 3 s.
        if (player.scrubbing) {
            if (player.isOkKey(e.key))   { player.commitScrub(); e.accepted = true; return }
            if (player.isBackKey(e.key)) { player.cancelScrub(); e.accepted = true; return }
        }
        // Back closes the controls first (the TV convention the user asked for); pressed again with
        // them already hidden it leaves the player.
        if (player.isBackKey(e.key)) {
            player.backPressedMs = DebugRelay.clockMs()
            if (wasVisible) player.hideUi(); else player.back()
            e.accepted = true; return
        }
        // While the controls are hidden the D-pad's only job is to bring them back — the first press
        // must not also move the highlight or fire a button the user cannot see yet. For YouTube the
        // Down shortcut opens a separate drawer, so it never activates a hidden control.
        if (e.key === Qt.Key_Down && player.hasYouTubeDetails && !player.scrubbing
            && (!wasVisible || dpad.r === player.grid.length - 1)) {
            player.showYouTubeDetails(); e.accepted = true; return
        }
        if (!wasVisible && player.isNavKey(e.key)) { e.accepted = true; return }
        // On the seek row ←/→ scrub instead of moving the focus (there is only one cell there) — and
        // once a proposal is on screen the arrows keep tuning it wherever the highlight happens to be,
        // so ⏩ from the remote and ← on the bar are one continuous gesture.
        var cur = player.cellAt(dpad.r, dpad.c)
        if ((player.scrubbing || (cur && cur.k === "seek"))
            && (e.key === Qt.Key_Left || e.key === Qt.Key_Right)) {
            player.scrubBy(e.key === Qt.Key_Right ? 10000 : -10000); e.accepted = true; return
        }
        if (e.key === Qt.Key_Space) { vlc.togglePlay(); e.accepted = true; return }
        if (e.key === Qt.Key_M) { player.openExtras(); e.accepted = true; return }
        if (e.key === Qt.Key_S && player.canRecognize) { player.recognizeCurrentSong(0); e.accepted = true; return }
        if (e.key === Qt.Key_I && player.inIntroWindow) { player.skipIntro(); e.accepted = true; return }
        if (e.key === Qt.Key_BracketLeft)  { player.cycleSpeed(-1); e.accepted = true; return }
        if (e.key === Qt.Key_BracketRight) { player.cycleSpeed(1);  e.accepted = true; return }
        if (e.key === Qt.Key_D) { player.statsOpen = !player.statsOpen; e.accepted = true; return }   // #49 stats
        if (e.key === Qt.Key_A) { vlc.fitMode = (vlc.fitMode + 1) % 3; player.bumpFitHud(); e.accepted = true; return }   // #26 aspect
        if (e.key === Qt.Key_Plus || e.key === Qt.Key_Equal) { vlc.changeVolume(5);  player.bumpVolHud(); e.accepted = true; return }   // #37
        if (e.key === Qt.Key_Minus)                          { vlc.changeVolume(-5); player.bumpVolHud(); e.accepted = true; return }
        if (dpad.handle(e.key)) e.accepted = true
        // Anything the player didn't understand lands in the debug HUD / gateway log (dormant unless
        // debug tools are on) — a remote whose OK or transport keys report an unexpected code is then
        // one glance away instead of a guess.
        else DebugRelay.mark("key? " + e.key)
    }

    // Show the loading overlay after 1.5s of no video (instead of 3s of silent black screen); hide as soon as playback advances.
    Timer {
        id: loadingTimer
        interval: 1500
        onTriggered: if (!player.ambient && (player.opening || player.gatewayRecovering || (player.awaitingOutput && vlc.status !== "error"))) player.loadingShown = true
    }
    // Every path that (re)starts a stream comes through here — drop any pending scrub with it, so a
    // proposal made against the old file can't land on the new one 3 s later.
    function armLoading() { player.cancelScrub(); player.awaitingOutput=true; player.loadingShown = false; loadingTimer.restart() }

    // ---- stall watchdog --------------------------------------------------------------------------
    // Telemetry from the TV: the source stops feeding — input bitrate frozen, zero frames decoded —
    // for 20 s and, once, over two minutes, while libVLC still calls itself "playing". What always
    // revived it was a seek, because that makes libVLC re-open the HTTP connection. So do that
    // ourselves rather than wait for the viewer to rescue the picture by hand.
    property int _stallMs: 0
    property int _stallLastPos: -1
    property int _stallKicks: 0
    property int _stallKickPos: -1000000
    Timer {
        id: stallWatch
        interval: 2000
        repeat: true
        running: player.ready && vlc.playing && !player.scrubbing && vlc.status !== "error" && !player.gatewayRecovering
        onTriggered: {
            if (vlc.positionMs !== player._stallLastPos) {
                player._stallLastPos = vlc.positionMs
                player._stallMs = 0
                // Only real progress clears the strike count — the jump a kick itself causes must not.
                if (vlc.positionMs > player._stallKickPos + 3000) player._stallKicks = 0
                return
            }
            player._stallMs += stallWatch.interval
            if (player._stallMs < 10000) return          // ordinary re-buffering, leave it alone
            player._stallMs = 0
            // Three fruitless kicks = the source is gone, not hiccupping. Stop reconnecting: umedia
            // has banned us for hammering before, and a frozen frame beats a ban.
            if (player._stallKicks >= 3) return
            player._stallKicks++
            player._stallKickPos = vlc.positionMs
            DebugRelay.mark("stall kick " + player._stallKicks + " at " + vlc.positionMs)
            vlc.seek(Math.max(0, vlc.positionMs - 1000))
        }
    }

    // ---- UMP_PLAY_SCRIPT (test hook, main.cpp) -------------------------------------------------------
    // A scripted remote for the engine scenario runs on the emulator: "T:action;T:action…", T in ms
    // after the first known duration. Every action goes through the same function the remote's key
    // reaches, so what it exercises is the shipping path, and each one is logged as a STAGE line.
    // Only ever set by the UMP_PLAY_URL entry (Main.qml), which never saves progress.
    property var _script: []
    property double _scriptT0: 0
    function startScript() {
        if (player._scriptT0 > 0 || entry.script === undefined || entry.script === "") return
        var steps = []
        var parts = String(entry.script).split(";")
        for (var i = 0; i < parts.length; i++) {
            var c = parts[i].indexOf(":")
            if (c <= 0) continue
            var t = parseInt(parts[i].substring(0, c))
            if (!isNaN(t)) steps.push({ t: t, a: parts[i].substring(c + 1).trim() })
        }
        steps.sort(function (x, y) { return x.t - y.t })
        player._script = steps
        player._scriptT0 = Date.now()
        DebugRelay.mark("SCRIPT start, " + steps.length + " steps")
    }
    function runScriptAction(a) {
        var eq = a.indexOf("="), name = eq > 0 ? a.substring(0, eq) : a, arg = eq > 0 ? a.substring(eq + 1) : ""
        DebugRelay.mark("SCRIPT " + a + " @pos=" + vlc.positionMs + " engine=" + vlc.engineName)
        if (name.indexOf("seek+") === 0)      player.jumpNow(parseInt(name.substring(5)))
        else if (name.indexOf("seek-") === 0) player.jumpNow(-parseInt(name.substring(5)))
        else if (name === "seek")   vlc.seek(parseInt(arg))
        else if (name === "kick")   vlc.seek(Math.max(0, vlc.positionMs - 1000))   // the stall watchdog's kick
        else if (name === "pause")  vlc.pause()
        else if (name === "resume") vlc.resume()
        else if (name === "toggle") vlc.togglePlay()
        else if (name === "key")    player.mediaKey(arg === "play" ? Qt.Key_MediaPlay : arg === "pause" ? Qt.Key_MediaPause
                                                    : Qt.Key_MediaTogglePlayPause)
        else if (name === "delay")  vlc.audioDelayMs = parseInt(arg)
        else if (name === "rate")   vlc.playbackRate = parseFloat(arg)
        else if (name === "vol")    vlc.setVolume(parseInt(arg))
        else if (name === "norm")   vlc.audioNormalize = arg === "1"
        else if (name === "fit")    vlc.fitMode = parseInt(arg)
        else if (name === "subscale") vlc.subtitleScale = parseFloat(arg)
        else if (name === "chrome") player.wake()
        else if (name === "extras") player.openExtras()         // «Настройки», as the remote opens it
        else if (name === "pop")    { player.extrasOpen = false; player.popIdx = player.popStartIdx(arg); player.pop = arg }
        else if (name === "grab")   player.grabToImage(function (r) { r.saveToFile(arg); DebugRelay.mark("SCRIPT grabbed " + arg) })
        else if (name === "recognize") player.recognizeCurrentSong(0)
        else if (name === "stats")  player.statsOpen = arg !== "0"
        else if (name === "back")   player.back()
        else if (name === "open") {   // another media in the SAME player item, as auto-next does it
            vlc.sourceHints = ({})
            vlc.source = arg
            vlc.play()
        }
        else if (name === "audio") {   // 1-based, as the dub chips are numbered on screen
            var tr = vlc.audioTracks[parseInt(arg) - 1]
            if (tr) player.selectTrack(tr.id, tr.name)
        } else if (name === "sub") {
            if (arg === "off") vlc.setSubtitleTrack("")
            else { var st = vlc.subtitleTracks[parseInt(arg) - 1]; if (st) vlc.setSubtitleTrack(st.id) }
        } else if (name === "tracks") {
            var al = [], sl = []
            for (var i = 0; i < vlc.audioTracks.length; i++) al.push(vlc.audioTracks[i].id + "=" + vlc.audioTracks[i].name)
            for (var j = 0; j < vlc.subtitleTracks.length; j++) sl.push(vlc.subtitleTracks[j].id + "=" + vlc.subtitleTracks[j].name)
            DebugRelay.mark("SCRIPT tracks audio[" + al.join(" | ") + "] cur=" + vlc.audioTrack
                            + " spu[" + sl.join(" | ") + "] cur=" + vlc.subtitleTrack + " dub=" + player.dub)
        }
    }
    Timer {
        interval: 100; repeat: true
        running: player._scriptT0 > 0 && player._script.length > 0
        onTriggered: {
            var el = Date.now() - player._scriptT0
            var rest = player._script
            while (rest.length > 0 && rest[0].t <= el) {
                var step = rest.shift()
                player.runScriptAction(step.a)
            }
            player._script = rest   // reassigned: an in-place shift() does not notify `running`
        }
    }

    // ---- auto-hide chrome ----
    function wake() {   // no chrome in PiP, nor over the screensaver, nor over the 3D flat
        if (player.pip || player.ambient || player.kv3d || player.youtubeDetailsOpen) return
        player.uiVisible = true
        idleTimer.restart()
        if (player.sleptOut) player.sleepDimOff()      // the sleep timer's dim, once it has paused
    }
    function hideUi() { idleTimer.stop(); player.uiVisible = false }   // Back, or the idle countdown
    Timer {
        id: idleTimer
        interval: 3500
        // The old condition also required vlc.status !== "buffering", and libVLC leaves the status on
        // "buffering" after any mid-stream cache refill (see VlcVideoItem::event_cb) — so on a network
        // stream this fired once and never again, and the controls stayed over the picture for good.
        onTriggered: if (vlc.playing && player.pop === "" && !player.extrasOpen && !player.nextPopShown
                         && !player.scrubbing)   // never hide the bar out from under a pending seek
                         player.hideUi()
    }

    // ---- toggle RTX enhancement live (rebuilds the player, resumes from the same spot) ----
    property bool pauseAfterStyle: false
    Timer { id:subApply; interval:500; onTriggered:{
        if (vlc.engineName==="exo" || !vlc.source || player.opening) return
        const point=vlc.positionMs
        player.pauseAfterStyle=!vlc.playing
        vlc.reload(true)
        player.pendingCopyMs=point; player.resumed=false; vlc.startMs=point
        vlc.play()
    } }
    function toggleRtx() {
        var pos = vlc.positionMs
        Settings.videoEnhance = !Settings.videoEnhance
        vlc.reload()
        player.resumeMs = pos
        player.resumed = false
        vlc.play()
        player.armLoading()
    }

    Component.onCompleted: {
        // FIRST, before play(): on Android this is a window-flag change, and doing it once here — while
        // the video surface does not exist yet — keeps it away from live playback entirely.
        vlc.setKeepScreenOn(true)
        Qt.callLater(player.kidsTimeCheck)   // kids mode with the day's time already up: no film at all
        // The engine gets ready while the stream resolves, as the music player does: a clip took 1.4-1.6 s
        // from link to sound against the music player's 0.84 s (19.10 evening, APK 61).
        // Not for the screensaver: it is silent and has nothing to resolve (a piece from the HDD opens at once),
        // so the warm-up's throwaway player and its audio path only competed with its open — 1.1 s of it on the
        // TV at 17:44 03.11.2026, the saver being the first player of the process. The first film primes it.
        if (!(player.ambient && entry.url)) vlc.warmUp()   // a streamed saver video still gains the connections
        var p = player.savedProgress()
        resumeMs = (entry.posMs !== undefined && Number(entry.posMs) > 3000) ? Number(entry.posMs)   // a swap from music
                 : (player.isMusicClip || entry.fromStart === true) ? 0   // a clip starts at the top (no history); «с начала»
                 : (p && p.positionMs !== undefined) ? p.positionMs : 0
        resumeDurMs = (entry.posMs === undefined && !player.isMusicClip && entry.fromStart !== true && p && p.durationMs > 0) ? p.durationMs : 0
        player.contentDelayMs = p && p.prefsVersion === 1 ? Number(p.contentDelayMs || 0) : 0
        vlc.audioDelayMs = Settings.syncMs + player.contentDelayMs
        player._trailerFallbacks = (entry.trailerFallbacks || []).slice()
        if (player.kidsRowStart())
            player.openStream()   // plays when the answer is in (at once for a channel / UMP_PLAY_URL)
        ready = true
        player.refreshNext()
        player.focusOn("play")   // default focus = play/pause (not the audio line, empty until tracks load)
        player.wake()   // show chrome, then start the auto-hide countdown
    }
    Component.onDestruction: { player.cancelRecognizeVoice("Видео закрыто"); player.resetGatewayFailover(); dismissVerification(); DebugRelay.mark("player-closing"); saveProgress(true); WatchSessions.end(historySession); if (childSession) KidsMode.viewingEvent(childSession,"closed"); Haiku.filmMuted = false; if (!player.noSave || player.kv3d) RemoteRelay.pushState({}); vlc.stop(); vlc.setKeepScreenOn(false); DebugRelay.mark("player-closed") }   // #10: clear now-playing

    // Auto-next mutates `entry` in place (the Loader stays alive) — reload here.
    onEntryChanged: {
        player.resetGatewayFailover()
        if (String(entry.id || "") !== showDirectRefId) { showDirectRefId = ""; showDirectRef = "" }
        if (verificationOpen) dismissVerification()
        verificationResult = ""
        if (childSessionKey && childSessionKey !== JSON.stringify([entry.id,entry.s||0,entry.e||0])) {
            kidsLastEp = false
            kidsWarnShown = false
            askToFinish = false
        }
        if (!ready) return
        if (player.youtubeDetailsOpen) player.hideYouTubeDetails()
        console.log("Player: restart", entry.id || "", entry.s || 0, entry.e || 0)
        clipNext = null
        clipAsked = false
        clipGoPending = false
        clipToldNext = false
        resumed = false
        startMsDone = false
        nextDismissed = false
        nextIdx = 0
        overrideSource=""; pendingCopyMs=-1; lastMoviePosition=0; choosingCopy=false; errIdx=0
        introUndoMs=-1; introUndoTimer.stop(); forgetSample(); spoilerRevealed=false
        creditsInfo = null          // the next episode's cut is its own; openStream() refills this
        creditsStatus = ""
        autoSkipFired = false
        introInfo = null            // and so is its opening
        introStatus = ""
        leaderSkipped = false
        introSkipped = false
        skipToast = ""
        player._seriesAsked = ({})
        player.refreshNext()
        Haiku.filmMuted = false
        player.playlistExhausted = false
        player.statsData = ({})
        player.streamId = ""   // new episode -> back to that episode's default quality
        player._trailerFallbacks = (entry.trailerFallbacks || []).slice()
        var p = entry.fromStart === true ? null : player.savedProgress()
        resumeMs = (p && p.positionMs !== undefined) ? p.positionMs : 0
        resumeDurMs = (p && p.durationMs > 0) ? p.durationMs : 0
        if (!player.kidsRowStart()) return   // kids mode: the row is full — the break, not this episode
        player.openStream()   // late binding: re-resolve a fresh URL for the new entry
    }

    // restore the saved position once the duration is known; auto-advance on end
    Connections {
        target: vlc
        function onAudioTracksChanged() { Settings.rememberAudioTracks(vlc.audioTracks); player.applyAudioPreference() }
        function onDurationMsChanged() {
            if (player.opening) return
            if (vlc.durationMs > 0) player.startScript()   // UMP_PLAY_SCRIPT's clock (no-op otherwise)
            if (player.resumed || vlc.durationMs <= 0) return
            player.resumed = true
            if (player.pendingCopyMs >= 0) {
                const target=Math.min(player.pendingCopyMs,Math.max(0,vlc.durationMs-1))
                player.pendingCopyMs=-1
                if (!player.openedThere(target)) vlc.seek(target)
                player.applySavedPrefs()
                return
            }
            player.applySavedPrefs()   // I11: restore the remembered subtitle + audio delay for this title
            var forced = (typeof initSeekMs !== "undefined" && initSeekMs !== "" && !player.forcedSeekDone)
                       ? parseInt(initSeekMs) : 0
            // UMP_PLAY_START_MS rides on the test entry and is exact, like UMP_SEEK_MS. So does the
            // screensaver's random minute — on EVERY ride: one flag for both made the second video in the
            // same player (another ride, «поменяй заставку») start from its opening titles.
            if (forced <= 0 && entry.startMs !== undefined && entry.startMs > 0 && !player.startMsDone)
                forced = entry.startMs
            if (forced > 0) {
                player.forcedSeekDone = true; player.startMsDone = true
                if (!player.openedThere(forced)) vlc.seek(forced)
                return
            }
            var d = vlc.durationMs
            // Opened at the resume point (openAtMs) but THIS file says otherwise — another release, a length
            // that puts the point into the credits: back to its start, as a fresh open would have played.
            var undo = function (why) {
                if (vlc.openedAtMs <= 0) return
                DebugRelay.mark("opened at " + vlc.openedAtMs + " but " + why + " -> from the start")
                vlc.seek(0)
            }
            if (player.resumeMs > 3000 && player.resumeMs < d - 3000) {
                // Never resume INTO the credits: a position saved there is an episode that was
                // watched, and resuming it lands on the next-episode card, whose auto-next then
                // cascades through the season (tv_debug.log d31: Бункер s2e7 opened at 3031353 with
                // credits@3022308, auto-next to s2e8 five seconds later — whats-missing #10). A
                // position the history calls WATCHED starts from the beginning instead — the same rule
                // (ProgressStore.watchedAt) the continue row used to move this card on to the next
                // episode and the title page used for its tick, so the three can never disagree.
                var credits = player.creditsAtFor(d)
                if (ProgressStore.watchedAt(player.resumeMs, d, credits)) {
                    DebugRelay.mark("resume skipped: " + player.resumeMs + " of " + d
                                    + (credits > 0 ? " credits@" + credits : " (watched)") + " -> from the start")
                    undo("watched")
                    return
                }
                if (!player.openedThere(player.resumeMs)) vlc.seek(player.resumeMs)
            } else undo("no resume in " + d)
        }
        function onLoadErrorCountChanged() {
            if (vlc.loadErrorCount > 0 && player.canGatewayFallback && !player.opening && !player.gatewayRecovering) {
                var urgent = vlc.status === "buffering" || player.awaitingOutput
                player.checkGatewayForFailover(urgent)
            }
        }
        function onStatusChanged() {
            if (player.pauseAfterStyle && vlc.status==="playing") { player.pauseAfterStyle=false; vlc.pause() }
            if (player.opening) return   // the previous media's news: the next one is being resolved
            if (player.kv3d) {           // the 3D stream: its first segments may lag a moment — retry, then give up
                if (vlc.status === "playing") player.kv3dRetries = 0
                if (vlc.status === "error" && player.kv3dRetries < 3) { player.kv3dRetries++; kv3dRetry.restart(); return }
                if (vlc.status === "error" || (vlc.status === "ended" && vlc.source !== "")) {
                    DebugRelay.mark("kv3d: stream " + vlc.status + ", closing")
                    RemoteRelay.enqueue("kv3dkey", { key: "closed" })
                    player.back()
                    return
                }
            }
            if (vlc.status === "error") {
                if (player.isTrailer && vlc.positionMs < 5000 && player.tryNextTrailer("vlc-error"))
                    return
                if (player.canGatewayFallback) {
                    if (player.gwFailoverToken !== "") {
                        if (!player.gwFailoverUrgent) { player.gwFailoverUrgent = true; player.armLoading() }
                        return
                    }
                    if (!player.gatewayRecovering) {
                        DebugRelay.mark("gateway-stream error at " + player.failoverPositionMs() + " ms — probing gateway")
                        player.checkGatewayForFailover(true)
                        return
                    }
                }
                player.loadingShown = false; loadingTimer.stop(); if (player.ambient) player.ambientFailed()
            }
            if (player.clipRadio) console.log("Player: clip " + String(entry.id) + " status " + vlc.status
                                              + " at " + vlc.positionMs + "/" + vlc.durationMs)
            // A clip the radio chose that will not play (removed, blocked): on to the one after it.
            if (vlc.status === "error" && player.clipRadio && (entry.chain || []).length > 0 && (entry.fails || 0) < 2) {
                player.clipAdvance()
                return
            }
            if (vlc.status === "ended" && player.sampleActive) { player.sampleAtEnd=true; return }
            if (vlc.status === "ended" && vlc.source !== "" && entry.youtubePlaylist && player.canNext) { player.goNext(); return }
            if (vlc.status === "ended" && vlc.source !== "" && player.clipRadio) { player.clipAdvance(); return }
            // Nothing loaded (a failed resolve) cannot have ended: such an "ended" is the previous
            // media's, and acting on it saved this entry as watched and auto-advanced again.
            if (vlc.status === "ended" && vlc.source !== "" && player.ambient) { player.ambientEnded(); return }
            if (vlc.status === "ended" && vlc.source !== "") {
                if (player.isPrematureGatewayEnd()) {
                    if (player.gwFailoverToken !== "") {
                        if (!player.gwFailoverUrgent) { player.gwFailoverUrgent = true; player.armLoading() }
                        return
                    }
                    player.gwPendingEnded = true
                    DebugRelay.mark("gateway-stream ended early at " + player.failoverPositionMs() + "/" + vlc.durationMs + " ms — probing gateway")
                    player.checkGatewayForFailover(true)
                    return
                }
                player.handleStreamEnded()
            }
        }
        // Once playback advances, the video has started — drop the loading overlay immediately.
        function onPositionMsChanged() {
            if (player.sampleActive && vlc.positionMs<player.sampleAnchor-50) player.sampleStarted=true
            if (player.sampleActive && player.sampleStarted && !player.sampleAtEnd && vlc.positionMs>=player.sampleAnchor && vlc.playing) {
                player.sampleAtEnd=true; vlc.pause()
            }
            if (vlc.positionMs > 0 && !player.opening && !player.sampleActive) player.lastMoviePosition=vlc.positionMs

            player.ambientProgress()
            if (player.clipRadio && vlc.durationMs > 60000 && !player.opening) {
                var left = vlc.durationMs - vlc.positionMs
                if (!player.clipAsked && left < 30000) player.askClipNext(true)
                if (!player.clipToldNext && player.clipNext !== null && left < 12000) {
                    player.clipToldNext = true
                    player.toast("Дальше: " + player.clipNext.title)
                }
            }
        }
        // Begin the auto-hide countdown when playback actually starts (not during buffering); reveal
        // the chrome again on pause.
        function onPlayingChanged() {
            if (vlc.playing && !player.mayResumeKids()) {
                vlc.pause()
                return
            }
            if (vlc.playing) {
                idleTimer.restart()
                if (player.gwFailoverDeferred && player.canGatewayFallback && !player.opening && !player.gatewayRecovering) {
                    player.gwFailoverDeferred = false
                    if (UmediaDirect.active) player.startGatewayFailover(false)
                    else player.checkGatewayForFailover(false)
                }
            }
            else { player.wake(); if (player.ready) player.saveProgress(true) }   // I12: save on pause/stop
            player.pushNowPlaying()   // #10: reflect the new play/pause state on the phone pad
        }
    }
    // periodic progress save + now-playing push to the gateway (#10)
    Timer { interval: 5000; running: true; repeat: true; onTriggered: { player.saveProgress(); player.pushNowPlaying() } }

    // ---- video ----
    // In video-plane mode the picture lives on the TV's own layer BELOW this window, so the player
    // background must stay fully transparent — an opaque rectangle here would simply hide the video.
    // Transparent ONLY when video is actually on the TV's video layer. If the surface path failed and
    // libVLC fell back to giving us frames, this must stay black or the screen goes black-on-black.
    Rectangle {
        anchors.fill: parent
        color: vlc.surfaceActive ? "transparent" : "#000"
    }
    VlcVideoItem {
        id: vlc
        objectName: "movie-engine"
        subtitleBox: Settings.subtitlePreset === "box"
        subtitleBottomPercent: Settings.subtitleBottom
        actionStartedAt: Number(player.entry.continueStartMs || 0)
        observeFirstOutput: true
        onFirstOutput: if (!player.opening) {
            player.awaitingOutput=false; player.loadingShown=false; loadingTimer.stop()
            if (player.streamInfo.playbackResolver === "tv" && player.isSeries && !player.ambient)
                player.tvEpisodeStarted = true
            if (player.childSession) KidsMode.viewingEvent(player.childSession,"started")
        }
        anchors.fill: parent
        // The screensaver's minute is random anyway: start on the key frame before it (see the property).
        startOnKeyframe: player.ambient
        // «Ровная громкость» (Settings): quiet scenes up, loud ones down, every film near one level. Not for
        // the screensaver's pieces. The extras panel switches the setting itself, so this binding stays.
        audioNormalize: Settings.audioLevel && !player.ambient
        // The duration only becomes known once the stream is parsed, and the media session wants it
        // — without a length every now-playing surface draws a playhead with nothing to run against.
        onDurationMsChanged: player.publishNowPlaying()
        // Playback was cut short from outside the app: the viewer left for the home screen, or the
        // assistant took the audio. Write the position NOW — the process may not survive the
        // background, and the periodic save that normally carries it stops along with the player.
        onInterrupted: player.saveProgress(true)
    }
    Rectangle {   // the sleep timer's dimming (sleepDim): over the picture and its subtitles, under the chrome
        anchors.fill: parent
        z: 4
        color: "black"
        opacity: player.sleepDim
        visible: opacity > 0.001
    }

    // ---- subtitles (ExoPlayer engine) ------------------------------------------------------------
    // libVLC blends subtitles into the picture itself; ExoPlayer hands us the cue text and we draw it
    // here — which is also what finally makes «Размер субтитров» do something on the TV (the libVLC 3
    // build has no live text scale, player-contract 0.2). Bottom-centred inside the PICTURE (a 4:3
    // film keeps its text off the pillarbox bars), under the player chrome in z, and lifted above the
    // control band while that is up so the line being spoken stays readable.
    Item {
        id: subsOverlay
        z: 3                      // over the video and the darkening gradient, under every control/HUD
        readonly property rect vr: vlc.videoRect
        x: vr.x; y: vr.y; width: vr.width; height: vr.height
        visible: (subPreview.running || (vlc.engineName === "exo" && vlc.subtitleText !== "")) && !player.pip
                 && vlc.status !== "error" && !player.loadingShown
        // Where the text block's bottom edge sits, in this item's coordinates.
        Timer { id:subPreview; interval:4500 }
        readonly property real restBottom: height - Math.max(16, height * Settings.subtitleBottom / 100)
        Rectangle {
            visible:Settings.subtitlePreset==="box"
            x:subsText.x+(subsText.width-subsText.contentWidth)/2-12; y:subsText.y-5
            width:subsText.contentWidth+24; height:subsText.height+10; color:"#cf000000"; radius:6
        }
        readonly property real chromeTop: controlsBlock.y - subsOverlay.y - 18
        readonly property real textBottom: player.uiVisible ? Math.min(restBottom, chromeTop) : restBottom
        readonly property int px: Math.round(46 * vlc.subtitleScale)
        Text {   // soft shadow under the outlined text: readable on white snow as on black night
            x: subsText.x + 2; y: subsText.y + 3
            width: subsText.width
            text: subsText.text
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
            horizontalAlignment: Text.AlignHCenter
            lineHeight: subsText.lineHeight
            color: Qt.rgba(0, 0, 0, 0.55)
            font: subsText.font
        }
        Text {
            id: subsText
            anchors.horizontalCenter: parent.horizontalCenter
            width: parent.width * 0.86
            y: subsOverlay.textBottom - height
            Behavior on y { NumberAnimation { duration: 220; easing.type: Easing.OutCubic } }
            text: subPreview.running ? "Так будут выглядеть субтитры" : vlc.subtitleText
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
            horizontalAlignment: Text.AlignHCenter
            lineHeight: 1.04
            color: "#ffffff"
            style: Text.Outline
            styleColor: "#000000"
            font.family: Theme.font
            font.weight: 700
            font.pixelSize: subsOverlay.px
        }
    }

    // ---- HUD overlays (additive; bound to VlcVideoItem's properties) -----------------------------
    Timer { id: volHudTimer; interval: 1200; onTriggered: player.volHudShown = false }
    Timer { id: fitHudTimer; interval: 1200; onTriggered: player.fitHudShown = false }

    // #26 aspect/fit toast — top-center pill naming the current fit mode.
    Rectangle {
        z: 19
        visible: player.fitHudShown && !player.pip
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.top: parent.top; anchors.topMargin: parent.height * 0.16
        width: fitLabel.width + 36; height: 48; radius: 12
        color: Qt.rgba(0.03, 0.035, 0.055, 0.86)
        opacity: visible ? 1 : 0
        Behavior on opacity { NumberAnimation { duration: 160 } }
        Text { id: fitLabel; anchors.centerIn: parent; color: "white"; font.pixelSize: 17
               text: "Кадр: " + player.fitNames[Math.max(0, Math.min(2, vlc.fitMode))] }
    }

    // Reflect phone-remote volume changes in the HUD too (vlc.volume changes without a local key).
    Connections { target: vlc; function onVolumeChanged() { player.bumpVolHud() } }

    // #37 volume HUD — a centered bar that flashes on a volume change.
    Rectangle {
        z: 19
        visible: player.volHudShown && !player.pip
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom; anchors.bottomMargin: parent.height * 0.18
        width: 280; height: 54; radius: 12
        color: Qt.rgba(0.03, 0.035, 0.055, 0.86)
        opacity: visible ? 1 : 0
        Behavior on opacity { NumberAnimation { duration: 160 } }
        Row {
            anchors.centerIn: parent; spacing: 14
            Text { text: vlc.volume === 0 ? "🔇" : (vlc.volume < 50 ? "🔈" : "🔊"); font.pixelSize: 22; anchors.verticalCenter: parent.verticalCenter }
            Rectangle {
                width: 170; height: 8; radius: 4; anchors.verticalCenter: parent.verticalCenter
                color: Qt.rgba(1, 1, 1, 0.18)
                Rectangle { width: parent.width * Math.min(1, vlc.volume / 100); height: parent.height; radius: 4
                            color: vlc.volume > 100 ? "#ff5a5a" : "#5aa0ff" }   // >100 = boosted, red
            }
            Text { text: vlc.volume + "%"; color: "white"; font.pixelSize: 16; width: 42
                   anchors.verticalCenter: parent.verticalCenter }
        }
    }

    // #11 buffering HUD — a spinner + cache % while libVLC is filling its buffer (not yet at 100).
    // Shown only after 0.7 s of buffering (03.11.2026). Its ring is an animation, and while one runs the whole
    // window is drawn again every frame — chrome, gradients, texts: on the emulator the render thread went to
    // ~100 % for the whole open of a film, the GUI thread waiting on it at every position tick. An open from the
    // LAN or the HDD takes 0.3-1 s; a ring flashing for that long said nothing anyway. A real stall still gets it.
    readonly property bool bufWanted: vlc.status === "buffering" && vlc.bufferingPercent < 100 && !player.pip && !player.ambient   // the saver: its picture (ambCover)
    property bool bufHudDue: false
    onBufWantedChanged: { bufHudDue = false; if (bufWanted) bufHudDelay.restart(); else bufHudDelay.stop() }
    Timer { id: bufHudDelay; interval: 700; onTriggered: player.bufHudDue = player.bufWanted }
    Rectangle {
        id: bufHud
        z: 19
        visible: player.bufWanted && player.bufHudDue
        anchors.centerIn: parent
        width: 120; height: 120; radius: 16
        color: Qt.rgba(0.03, 0.035, 0.055, 0.82)
        Column {
            anchors.centerIn: parent; spacing: 10
            Item {
                width: 44; height: 44; anchors.horizontalCenter: parent.horizontalCenter
                Rectangle {
                    anchors.fill: parent; radius: width / 2; color: "transparent"
                    border.width: 4; border.color: Qt.rgba(1, 1, 1, 0.16)
                }
                Rectangle {
                    id: spinArc; anchors.fill: parent; radius: width / 2; color: "transparent"
                    border.width: 4; border.color: "#5aa0ff"
                    // a partial ring via clipping is overkill — just rotate a dashed look using opacity gradient
                    // running: bufHud.visible, NOT parent.visible — inside an Animation `parent` is no property of
                    // its own and resolved to the ROOT's parent (the player's Loader), visible as long as any player
                    // is up: the scene rendered 60 frames a second through every film and the whole screensaver,
                    // the GUI thread waiting on the render thread at each one (emulator probe 03.11.2026; on the TV
                    // the 653 ms «UI STALL after exo-open» as the video plane started). An Animator besides: the
                    // ring turns on the render thread, without the GUI thread.
                    RotationAnimator on rotation { from: 0; to: 360; duration: 900; loops: Animation.Infinite; running: bufHud.visible }
                }
            }
            Text { text: vlc.bufferingPercent + "%"; color: "white"; font.pixelSize: 15
                   anchors.horizontalCenter: parent.horizontalCenter }
        }
    }

    // #49 stats overlay — toggled with D; live decode diagnostics, top-left, monospace.
    Timer { id: statsTimer; interval: 1000; running: player.statsOpen || player.extrasOpen; repeat: true; triggeredOnStart: true
            onTriggered: player.statsData = vlc.stats() }
    // These overlays are built the first time they show and then kept. `built` is latched a tick later: setting
    // it in onLoaded itself runs inside the write of `active` and Qt reports a binding loop on it (emulator, 04.11).
    Loader {   // built the first time it shows (04.11.2026: not part of every player's open)
        property bool built: false
        active: built || (player.statsOpen)
        onLoaded: Qt.callLater(function () { built = true })
        z: 19
        anchors.left: parent.left; anchors.top: parent.top
        anchors.leftMargin: 24; anchors.topMargin: 24
        sourceComponent: Rectangle {
            visible: player.statsOpen && !player.pip
            width: statsCol.width + 28; height: statsCol.height + 24; radius: 10
            color: Qt.rgba(0.02, 0.025, 0.04, 0.84)
            Column {
                id: statsCol; anchors.left: parent.left; anchors.top: parent.top
                anchors.leftMargin: 14; anchors.topMargin: 12; spacing: 3
                property var d: player.statsData
                Text { text: "СТАТИСТИКА (D — закрыть)"; color: "#7fd0ff"; font.pixelSize: 12; font.bold: true }
                // Which engine and which decoder — the first question about any bad picture on the TV.
                Text { visible: vlc.engineName === "exo"
                       text: "Движок: ExoPlayer" + (statsCol.d.videoDecoder ? " · " + statsCol.d.videoDecoder
                                                      + (statsCol.d.hw ? " (аппаратный)" : " (программный)") : "")
                       color: "white"; font.pixelSize: 12; font.family: "Consolas" }
                Text { text: "Кадр: " + (statsCol.d.width || 0) + "×" + (statsCol.d.height || 0) + "  " + Math.round(statsCol.d.fps || 0) + " fps"; color: "white"; font.pixelSize: 12; font.family: "Consolas" }
                Text { text: "Видеопоток: " + (statsCol.d.demuxBitrateKbps || 0) + " кбит/с"; color: "white"; font.pixelSize: 12; font.family: "Consolas" }
                Text { text: "Декодировано: " + (statsCol.d.decodedVideo || 0) + "  показано: " + (statsCol.d.displayedPictures || 0); color: "white"; font.pixelSize: 12; font.family: "Consolas" }
                Text { text: "Потеряно кадров: " + (statsCol.d.lostPictures || 0) + "  битых: " + (statsCol.d.demuxCorrupted || 0); color: (statsCol.d.lostPictures > 0 ? "#ffb060" : "white"); font.pixelSize: 12; font.family: "Consolas" }
            }
        }
    }

    // Wake the chrome on mouse movement. NoButton → it never steals clicks from the controls below,
    // and it sits under the controls (z 5) so their own hover/cursor still work.
    MouseArea {
        anchors.fill: parent; z: 5
        enabled: !player.pip
        hoverEnabled: true; acceptedButtons: Qt.NoButton
        cursorShape: player.uiVisible ? Qt.ArrowCursor : Qt.BlankCursor
        onPositionChanged: player.wake()
    }
    // While the chrome is hidden, any click just brings it back (rather than hitting a hidden control).
    MouseArea {
        anchors.fill: parent; z: 18
        visible: !player.uiVisible && !player.pip && !player.youtubeDetailsOpen
        onClicked: player.wake()
    }

    // darkening for control legibility
    Rectangle {
        anchors.fill: parent
        opacity: player.uiVisible ? 1 : 0
        visible: opacity > 0
        Behavior on opacity { NumberAnimation { duration: 220 } }
        gradient: Gradient {
            GradientStop { position: 0.0; color: Qt.rgba(0.031, 0.035, 0.055, 0.8) }
            GradientStop { position: 0.22; color: "transparent" }
            GradientStop { position: 0.55; color: Qt.rgba(0.031, 0.035, 0.055, 0.45) }
            GradientStop { position: 1.0; color: Qt.rgba(0.031, 0.035, 0.055, 0.96) }
        }
    }

    // ---- top bar ----
    Item {
        x: 56; y: 30; width: parent.width - 112; height: 56; z: 10
        opacity: player.uiVisible ? 1 : 0
        visible: opacity > 0
        Behavior on opacity { NumberAnimation { duration: 220 } }
        Row {
            spacing: 18
            anchors.verticalCenter: parent.verticalCenter
            Rectangle {
                // Focus reads as a white ring across the whole player; accent means "on/selected".
                // They used to be the same accent colour, so on the chips and pills — which are accent
                // when active — you could not tell what the remote was actually pointing at.
                readonly property bool foc: player.isFoc("back")
                width: 54; height: 54; radius: 27
                color: foc ? Theme.alpha(Theme.accent, 0.18) : Qt.rgba(0.03, 0.035, 0.055, 0.5)
                border.color: foc ? "#fff" : Qt.rgba(1, 1, 1, 0.12); border.width: foc ? 3 : 1
                scale: foc ? 1.08 : 1.0
                Behavior on scale { NumberAnimation { duration: 160 } }
                Glyph { name: "arrowLeft"; size: 24; color: "#fff"; anchors.centerIn: parent }
                MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor
                            hoverEnabled: true; onEntered: player.focusOn("back"); onClicked: player.back() }
            }
            Column {
                anchors.verticalCenter: parent.verticalCenter
                Text { text: player.tTitle; color: "#fff"; font.family: Theme.font; font.weight: 800; font.pixelSize: 26 }
                // A long episode name stops short of the buttons on the right instead of running under them.
                Text { text: player.epLabel; color: Theme.text2; font.family: Theme.font; font.weight: 600; font.pixelSize: 16
                       width: Math.min(implicitWidth, player.width - 112 - 72 - 360); elide: Text.ElideRight }
            }
        }
        Row {
            anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter
            spacing: 12
            // Picture-in-picture: shrink to the corner mini-player and keep watching while you browse.
            // Desktop only — see the grid: on a TV there is nothing to do beside a mini player.
            Rectangle {
                readonly property bool foc: player.isFoc("pip")
                visible: Qt.platform.os !== "android"
                width: 46; height: 46; radius: 23; anchors.verticalCenter: parent.verticalCenter
                color: foc ? Theme.alpha(Theme.accent, 0.18) : Qt.rgba(0.03, 0.035, 0.055, 0.5)
                border.color: foc ? "#fff" : Qt.rgba(1, 1, 1, 0.12); border.width: foc ? 3 : 1
                scale: foc ? 1.08 : 1.0
                Behavior on scale { NumberAnimation { duration: 160 } }
                Glyph { name: "pip"; size: 21; color: "#fff"; anchors.centerIn: parent }
                MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor
                            hoverEnabled: true; onEntered: player.focusOn("pip"); onClicked: player.requestPip() }
            }
            // RTX enhancement toggle — shown on NVIDIA RTX-capable platforms. Tap to switch VSR on/off
            // live (the player rebuilds and resumes from the same spot). Accent when active, dim when off.
            Rectangle {
                readonly property bool foc: player.isFoc("rtx")
                visible: player.hasRtx
                height: 46; width: rtxRow.implicitWidth + 28; radius: 11
                color: vlc.gpuActive ? Theme.alpha(Theme.accent, 0.16) : Qt.rgba(1, 1, 1, 0.06)
                border.color: foc ? "#fff"
                            : (vlc.gpuActive ? Theme.alpha(Theme.accent, 0.5) : Qt.rgba(1, 1, 1, 0.14))
                border.width: foc ? 3 : 1
                scale: foc ? 1.06 : 1.0
                Behavior on scale { NumberAnimation { duration: 160 } }
                Row {
                    id: rtxRow
                    anchors.centerIn: parent; spacing: 8
                    Glyph { name: "sparkles"; size: 18; color: vlc.gpuActive ? Theme.accent : Theme.text3; anchors.verticalCenter: parent.verticalCenter }
                    Text { text: vlc.gpuActive ? "RTX ВКЛ" : "RTX ВЫКЛ"; color: vlc.gpuActive ? Theme.accent : Theme.text2; font.family: Theme.font; font.weight: 800; font.pixelSize: 15; anchors.verticalCenter: parent.verticalCenter }
                }
                MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor
                            hoverEnabled: true; onEntered: player.focusOn("rtx"); onClicked: player.toggleRtx() }
            }
            Rectangle {
                height: 46; width: vsrc.implicitWidth + 32; radius: 11
                color: Qt.rgba(0.03, 0.035, 0.055, 0.5); border.color: Qt.rgba(1, 1, 1, 0.12)
                Row {
                    id: vsrc
                    anchors.centerIn: parent; spacing: 9
                    Glyph { name: "plug"; size: 18; color: Theme.text3; anchors.verticalCenter: parent.verticalCenter }
                    Text { text: "Видео: " + player.sourceLabel(player.t.source); color: Theme.text1; font.family: Theme.font; font.weight: 700; font.pixelSize: 15; anchors.verticalCenter: parent.verticalCenter }
                }
            }
        }
    }

    // ---- the screensaver's picture while its video opens (the owner, 21.10.2026: «пока грузится видео, видна
    // загрузка — это не очень») ----
    // The video's own YouTube picture instead of a black screen and the buffering ring, until the footage runs
    // at its random minute; then a slow fade into it. maxresdefault (1280×720, no bars) exists for 76 of the 77;
    // the rest fall back to sddefault / hqdefault, whose 4:3 letterbox the crop cuts away. Plain http, as
    // YouTube.h hands video pictures out (no WebP, no TLS needed).
    Image {
        id: ambCover
        anchors.fill: parent
        z: 17
        readonly property string vid: player.ambient && String(entry.id || "").indexOf("ytv_") === 0
                                      ? String(entry.id).substring(4) : ""
        property int tier: 0
        property bool rolling: false      // the footage is up at its minute: fade out
        onVidChanged: { tier = 0; rolling = false; ambReveal.stop(); ambGuard.stop() }
        source: vid === "" ? "" : "http://i.ytimg.com/vi/" + vid + "/"
                                  + ["maxresdefault", "sddefault", "hqdefault"][tier] + ".jpg"
        onStatusChanged: if (status === Image.Error && tier < 2) tier++
        fillMode: Image.PreserveAspectCrop
        asynchronous: true
        // The fade is an Animator (03.11.2026): its 1.5 s run on the render thread alone — a NumberAnimation
        // made the GUI thread sync every one of its 90 frames, right while the video plane takes over.
        // `visible` no longer reads the opacity: an Animator writes the property back only at its end, so a
        // fade-in (the next ride in the same player) would have stayed invisible until it was over. At 0 the
        // scene graph draws nothing of it anyway.
        visible: vid !== ""
        opacity: rolling ? 0 : 1
        Behavior on opacity { OpacityAnimator { duration: 1500; easing.type: Easing.InOutQuad } }
    }
    // A moment after the position reaches the minute (the first frames after a seek can lag the clock). 200 ms,
    // not 600, since 03.11.2026: the reveal now also waits for "playing" (ambientProgress), i.e. for a frame
    // that is really on the plane, and the piece starts on a key frame, so there is no seek left to lag.
    Timer { id: ambReveal; interval: 200; onTriggered: player.ambientReveal("at its minute") }
    // A seek that never lands must not keep the picture up forever.
    Timer { id: ambGuard; interval: 20000; onTriggered: if (player.ambient && vlc.positionMs > 0) player.ambientReveal("guard") }
    function ambientReveal(why) {
        var m = "ambient: picture -> video (" + why + ", " + Math.round(vlc.positionMs / 1000) + " s, picture "
                + ["maxres", "sd", "hq"][ambCover.tier] + (ambCover.status === Image.Ready ? "" : " not loaded") + ")"
        console.log("Player: " + m)
        DebugRelay.mark(m)
        ambCover.rolling = true
    }
    function ambientProgress() {
        // "playing", not just a position: opened AT its minute (vlc.startMs) the position reads that minute
        // while the first frame is still being fetched — a reveal then would fade onto a black plane.
        if (!player.ambient || ambCover.rolling || player.opening || vlc.positionMs <= 0 || vlc.status !== "playing") return
        var at = Number(entry.startMs || 0)
        // Started on the key frame before the minute (vlc.startOnKeyframe): up to a GOP (~5 s of 4K VP9) early.
        if (at <= 0 || vlc.positionMs >= at - (vlc.startOnKeyframe ? 6000 : 3000)) { if (!ambReveal.running) ambReveal.start() }
        else if (!ambGuard.running) ambGuard.start()
    }

    // ---- the 3D flat (kv3d): what the remote does, for the first seconds; the picture itself is the PC's ----
    Rectangle {
        id: kv3dHint
        visible: player.kv3d && opacity > 0
        opacity: 0
        z: 18
        anchors.right: parent.right; anchors.bottom: parent.bottom
        anchors.rightMargin: 56; anchors.bottomMargin: 64
        width: kv3dHintText.implicitWidth + 44; height: kv3dHintText.implicitHeight + 24
        radius: height / 2
        color: Qt.rgba(0.04, 0.047, 0.078, 0.62)
        Text {
            id: kv3dHintText
            anchors.centerIn: parent
            text: entry.hint ? String(entry.hint) : "◀ ▶ комнаты   ▲ ▼ ближе / дальше   ОК пауза   Назад — выйти"
            color: Qt.rgba(0.957, 0.965, 0.984, 0.86)
            font.family: Theme.font; font.pixelSize: 26; font.weight: 500
        }
        Behavior on opacity { NumberAnimation { duration: 600 } }
        Timer { id: kv3dHintOff; interval: 7000; onTriggered: kv3dHint.opacity = 0 }
        Component.onCompleted: if (player.kv3d) { kv3dHint.opacity = 1; kv3dHintOff.restart() }
    }
    onKv3dChanged: if (kv3d) { kv3dHint.opacity = 1; kv3dHintOff.restart() }

    // ---- the screensaver's clock and credit (ambient), as on the photographs (Screensaver.qml) ----
    Loader {   // built the first time it shows (04.11.2026: not part of every player's open)
        property bool built: false
        active: built || (player.ambient)
        onLoaded: Qt.callLater(function () { built = true })
        anchors.fill: parent
        z: 18
        sourceComponent: Item {
            anchors.fill: parent
            visible: player.ambient
            Rectangle {
                anchors.fill: parent
                gradient: Gradient {
                    GradientStop { position: 0.0; color: Qt.rgba(0, 0, 0, 0.45) }
                    GradientStop { position: 0.40; color: "transparent" }
                    GradientStop { position: 0.66; color: "transparent" }
                    GradientStop { position: 1.0; color: Qt.rgba(0, 0, 0, 0.55) }
                }
            }
            Column {
                x: 96; y: 72
                Text { id: ambClock; color: "#ffffff"; font.family: Theme.font; font.pixelSize: 132; font.weight: 300
                       style: Text.Raised; styleColor: Qt.rgba(0, 0, 0, 0.25) }
                Text { id: ambDate; color: Qt.rgba(1, 1, 1, 0.82); font.family: Theme.font; font.pixelSize: 34; font.weight: 500 }
                SaverWeather { active: player.ambient }   // the weather and the living room (APK 65)
            }
            // «Продолжить смотреть» — Main.qml put Home's first continue card into the entry; OK opens it (APK 65).
            SaverNext {
                x: 96; anchors.bottom: ambCredit.top; anchors.bottomMargin: 28
                entry: player.ambient && player.entry.saverNext ? player.entry.saverNext : null
            }
            Timer {
                interval: 1000; repeat: true; triggeredOnStart: true; running: player.ambient
                onTriggered: {
                    var d = new Date()
                    ambClock.text = Qt.formatTime(d, "HH:mm")
                    ambDate.text = d.toLocaleDateString(Qt.locale("ru_RU"), "dddd, d MMMM")
                }
            }
            Text {
                id: ambCredit
                x: 96; anchors.bottom: parent.bottom; anchors.bottomMargin: 56
                width: parent.width - 192 - 360
                text: String(player.entry.credit || "")
                color: Qt.rgba(1, 1, 1, 0.62); font.family: Theme.font; font.pixelSize: 20; font.weight: 500
                elide: Text.ElideRight
            }
            Text {
                anchors.right: parent.right; anchors.rightMargin: 96
                anchors.bottom: parent.bottom; anchors.bottomMargin: 56
                text: "Любая кнопка — вернуться"
                color: Qt.rgba(1, 1, 1, 0.38); font.family: Theme.font; font.pixelSize: 18
            }
        }
    }

    // ---- center play/pause ----
    Rectangle {
        anchors.centerIn: parent
        width: 104; height: 104; radius: 52
        color: Qt.rgba(0.03, 0.035, 0.055, 0.42); border.color: Qt.rgba(1, 1, 1, 0.16)
        opacity: player.uiVisible ? 1 : 0
        visible: opacity > 0 && vlc.status !== "buffering" && vlc.status !== "error"
        Behavior on opacity { NumberAnimation { duration: 220 } }
        Glyph { name: vlc.playing ? "pause" : "play"; size: 44; color: "#fff"; anchors.centerIn: parent }
        MouseArea { anchors.fill: parent; enabled: player.uiVisible; cursorShape: Qt.PointingHandCursor; onClicked: vlc.togglePlay() }
    }

    // ---- bottom control overlay ----
    Item {
        id: controlsBlock
        anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
        anchors.leftMargin: 56; anchors.rightMargin: 56; anchors.bottomMargin: 40
        height: childContent.height
        z: 15
        opacity: player.uiVisible ? 1 : 0
        visible: opacity > 0
        Behavior on opacity { NumberAnimation { duration: 220 } }

        Column {
            id: childContent
            width: parent.width
            spacing: 22

            // scrubber
            Row {
                width: parent.width
                spacing: 20
                // While a seek is only proposed this clock reads the TARGET, in the accent colour — the
                // whole point is to see where you are about to land before anything happens.
                Text { text: player.fmt(player.scrubbing ? player.scrubMs : vlc.positionMs)
                       color: player.scrubbing ? Theme.accent : "#eef1f7"
                       font.family: Theme.font; font.weight: 700; font.pixelSize: 19; width: 92; anchors.verticalCenter: parent.verticalCenter }
                Item {
                    width: parent.width - 92 - 92 - 40
                    height: 32
                    anchors.verticalCenter: parent.verticalCenter
                    // Focusable on a remote (its own grid line): thicker bar + bigger knob while focused, and
                    // ←/→ scrub. Before this the scrubber was mouse-only — there was no way to seek.
                    readonly property bool seekFoc: player.isFoc("seek")
                    Rectangle {
                        id: barTrack
                        anchors.verticalCenter: parent.verticalCenter
                        width: parent.width; height: parent.seekFoc || player.scrubbing ? 11 : 7; radius: 5
                        color: parent.seekFoc || player.scrubbing ? Qt.rgba(1, 1, 1, 0.32) : Qt.rgba(1, 1, 1, 0.2)
                        Behavior on height { NumberAnimation { duration: 140 } }
                        Rectangle { width: parent.width * player.frac; height: parent.height; radius: 5; color: Theme.accent }
                        // Where playback actually still is, kept visible during a proposal so the jump can
                        // be judged against it (and so «отмена» has an obvious destination).
                        Rectangle {
                            visible: player.scrubbing && vlc.durationMs > 0
                            width: 3; height: parent.height; radius: 2; color: Qt.rgba(1, 1, 1, 0.85)
                            x: Math.max(0, barTrack.width * (vlc.positionMs / Math.max(1, vlc.durationMs)) - 1.5)
                        }
                    }
                    Rectangle {
                        id: knob
                        width: parent.seekFoc || player.scrubbing ? 30 : 22; height: width; radius: width / 2; color: "#fff"
                        anchors.verticalCenter: parent.verticalCenter
                        x: barTrack.width * player.frac - width / 2
                        border.color: parent.seekFoc || player.scrubbing ? Theme.accent : Theme.alpha(Theme.accent, 0.5); border.width: 5
                        Behavior on width { NumberAnimation { duration: 140 } }
                    }
                    Rectangle {
                        visible:player.scrubbing && player.shownPreviewSecond>=0 && seekThumb.status!==Image.Error
                        width:224;height:142;y:-190;radius:8;color:"#e6101012";clip:true
                        x:Math.max(0,Math.min(barTrack.width-width,knob.x+knob.width/2-width/2))
                        Image { id:seekThumb; anchors.fill:parent; anchors.bottomMargin:23; asynchronous:true; retainWhileLoading:true
                            onStatusChanged: if (status===Image.Ready) player.shownPreviewSecond=player.previewSecond
                            fillMode:Image.PreserveAspectFit
                            source:player.scrubbing && player.previewSecond>=0 && player.streamInfo.previewUrl ?
                                player.streamInfo.previewUrl+player.previewSecond : "" }
                        Text { anchors.horizontalCenter:parent.horizontalCenter;anchors.bottom:parent.bottom;anchors.bottomMargin:2
                            text:player.fmt(Math.max(0,player.shownPreviewSecond)*1000);color:"white";font.pixelSize:15 }
                    }
                    // The pending jump, riding above the knob: how far it goes and how to take it. It is
                    // the only thing that tells the user the position has NOT been applied yet.
                    Rectangle {
                        visible: player.scrubbing
                        height: 34; radius: 17
                        width: deltaRow.width + 26
                        color: Qt.rgba(0.03, 0.035, 0.055, 0.88)
                        border.color: Theme.alpha(Theme.accent, 0.65); border.width: 2
                        y: -42
                        x: Math.max(0, Math.min(barTrack.width - width, knob.x + knob.width / 2 - width / 2))
                        Row {
                            id: deltaRow
                            anchors.centerIn: parent; spacing: 9
                            Text { text: player.fmtDelta(player.scrubDeltaMs); color: Theme.accent
                                   font.family: Theme.font; font.weight: 800; font.pixelSize: 17; anchors.verticalCenter: parent.verticalCenter }
                            Text { text: "ОК — перейти"; color: Theme.text3
                                   font.family: Theme.font; font.weight: 700; font.pixelSize: 14; anchors.verticalCenter: parent.verticalCenter }
                        }
                    }
                    MouseArea {
                        anchors.fill: parent; cursorShape: Qt.PointingHandCursor
                        hoverEnabled: true; onEntered: player.focusOn("seek")
                        // A click on the bar is one deliberate, precise act — it applies at once (and
                        // discards whatever the arrows had proposed).
                        onClicked: (m) => { player.cancelScrub(); vlc.seekFraction(Math.max(0, Math.min(1, m.x / width))) }
                    }
                }
                Text { text: player.fmt(vlc.durationMs); color: Theme.text2; font.family: Theme.font; font.weight: 700; font.pixelSize: 19; width: 92; horizontalAlignment: Text.AlignRight; anchors.verticalCenter: parent.verticalCenter }
            }

            // transport
            Item {
                width: parent.width
                height: 72
                Row {
                    anchors.left: parent.left; anchors.verticalCenter: parent.verticalCenter
                    spacing: 16
                    CtrlBtn { icon: "rewind10"; label: "−10"; focused: player.isFoc("rew"); onHoverEntered: player.focusOn("rew"); onClicked: { player.focusOn("rew"); player.jumpNow(-10000) } }
                    Rectangle {
                        readonly property bool foc: player.isFoc("play")
                        width: 72; height: 72; radius: 36; color: Theme.accent
                        border.color: foc ? "#fff" : "transparent"; border.width: foc ? 4 : 0
                        scale: foc ? 1.06 : 1.0
                        Behavior on scale { NumberAnimation { duration: 160 } }
                        Glyph { name: vlc.playing ? "pause" : "play"; size: 32; color: Theme.accentInk; anchors.centerIn: parent }
                        MouseArea { anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onEntered: player.focusOn("play"); onClicked: { player.focusOn("play"); vlc.togglePlay() } }
                    }
                    CtrlBtn { icon: "forward10"; label: "+10"; focused: player.isFoc("ff"); onHoverEntered: player.focusOn("ff"); onClicked: { player.focusOn("ff"); player.jumpNow(10000) } }
                    Rectangle { visible: player.canNext; width: 1; height: 40; color: Qt.rgba(1, 1, 1, 0.14); anchors.verticalCenter: parent.verticalCenter }
                    CtrlBtn { visible: player.canNext; icon: "skipForward"; label: player.hasNextMovie ? (filmQueue.busy ? "Проверяем источник…" : "Следующий фильм") : player.hasNext ? "След. серия" : "След. клип"; focused: player.isFoc("next"); onHoverEntered: player.focusOn("next"); onClicked: { player.focusOn("next"); player.goNext() } }
                }
                Row {
                    anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter
                    spacing: 14
                    PillToggle {
                        visible: filmQueue.available
                        icon: "listPlus"; label: "Коллекция"
                        sub: "Фильм " + (filmQueue.index + 1) + " из " + filmQueue.parts.length
                        focused: player.isFoc("collection")
                        onHoverEntered: player.focusOn("collection")
                        onClicked: { player.focusOn("collection"); filmPlaylist.open() }
                    }
                    // «Серии» — the show's page, opened on the season being watched. Series only.
                    PillToggle {
                        visible: player.isSeries
                        icon: "listPlus"; label: "Серии"
                        sub: player.isSeries ? ("Сезон " + (entry.s || 1)) : ""
                        active: false
                        focused: player.isFoc("series")
                        onHoverEntered: player.focusOn("series")
                        onClicked: { player.focusOn("series"); player.goToSeries() }
                    }
                    PillToggle {
                        visible: player.isMusicClip
                        icon: "music"; label: "Музыка"
                        sub: player.swapping ? "Ищем…" : "Только звук"
                        focused: player.isFoc("song")
                        onHoverEntered: player.focusOn("song")
                        onClicked: { player.focusOn("song"); player.toSong() }
                    }
                    PillToggle {
                        visible: player.canRecognize
                        icon: "audioLines"; label: "Трек"
                        sub: player.recognizeBusy ? "Слушаю…" : "Что играет?"
                        active: player.recognizeBusy || player.recognizePopShown
                        focused: player.isFoc("recognize")
                        onHoverEntered: player.focusOn("recognize")
                        onClicked: { player.focusOn("recognize"); player.recognizeCurrentSong(0) }
                    }
                    PillToggle {
                        visible: player.hasYouTubeDetails
                        icon: "chevronDown"; label: "О видео"
                        focused: player.isFoc("youtubeDetails")
                        onHoverEntered: player.focusOn("youtubeDetails")
                        onClicked: player.showYouTubeDetails()
                    }
                    // Everything else — озвучка, субтитры, качество, источник, скорость… — one panel away.
                    PillToggle { visible: !KidsMode.active; icon: "settings"; label: "Настройки"; sub: player.settingsSub; active: player.extrasOpen || player.pop !== ""; focused: player.isFoc("more"); onHoverEntered: player.focusOn("more"); onClicked: { player.focusOn("more"); player.openExtras() } }
                }
            }
        }

        // dub/subs/quality popover
        Menu {
            visible: player.pop !== ""
            z: 30
            width: player.pop === "dub" ? 380 : 260
            x: parent.width - width
            y: -(implicitHeight + 16) + childContent.height - 72
            items: player.popItems(player.pop)
            value: player.pop === "dub" ? String(vlc.audioTrack)
                 : player.pop === "subs" ? player.subsCurId
                   : player.currentQualityId
            hoverIdx: player.popIdx
            note: player.pop === "dub" ? (player.sampleActive ? "← Вернуть · ОК оставить" : "→ Сравнить 5 с") : player.pop === "subs" ? "Субтитры" : "Качество видео"
            onHoverIdxChanged: if (visible && hoverIdx>=0) player.popIdx=hoverIdx
            onSelected: (id) => {
                player.applyPop(player.pop, id)
                player.closePop(false)
            }
        }
        Btn {
            visible:player.pop==="dub" && player.dubItems.length>1
            x:parent.width-width; y:childContent.height-70; z:31
            text:player.sampleActive ? "Вернуть прежнюю дорожку" : "Сравнить · 5 с"
            onClicked:player.sampleActive ? player.endSample(false) : player.audition(player.popIdx)
        }

    }

    Loader {
        id: youtubePanel
        active: player.youtubeDetailsOpen
        z: 28
        anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
        anchors.leftMargin: 56; anchors.rightMargin: 56; anchors.bottomMargin: 34
        sourceComponent: YouTubePlayerPanel {
            entry: player.entry
            onDismiss: player.hideYouTubeDetails()
            onOpenChannel: (item) => player.openYouTubeChannel(item)
            onPlayRecommendation: (item) => {
                player.saveProgress(true)
                player.hideYouTubeDetails()
                player.playYouTubeRecommendation(item)
            }
        }
    }

    // ---- digital-stream song recognition pill + result card --------------------------------------
    Rectangle {
        z: 22
        visible: player.recognizeBusy && !player.pip && !player.ambient
        anchors.right: parent.right; anchors.rightMargin: 56
        anchors.top: parent.top; anchors.topMargin: 112
        height: 54; width: recBusyRow.implicitWidth + 40; radius: 27
        color: Qt.rgba(0.055, 0.062, 0.095, 0.92)
        border.color: Theme.alpha(Theme.accent, 0.65); border.width: 2
        Row {
            id: recBusyRow
            anchors.centerIn: parent
            spacing: 12
            Glyph { name: "audioLines"; size: 22; color: Theme.accent; anchors.verticalCenter: parent.verticalCenter }
            Text {
                text: "Узнаём, что за трек играет…"
                color: Theme.text1; font.family: Theme.font; font.weight: 700; font.pixelSize: 18
                anchors.verticalCenter: parent.verticalCenter
            }
        }
    }

    Loader {
        property bool built: false
        active: built || player.recognizePopShown
        onLoaded: Qt.callLater(function () { built = true })
        z: 23
        anchors.right: parent.right; anchors.rightMargin: 56
        anchors.bottom: parent.bottom; anchors.bottomMargin: player.uiVisible ? 236 : 72
        Behavior on anchors.bottomMargin { NumberAnimation { duration: Theme.motionMs(220); easing.type: Easing.OutCubic } }
        sourceComponent: Rectangle {
            visible: player.recognizePopShown
            width: 540
            height: recCol.implicitHeight + 36
            radius: 20
            color: Qt.rgba(0.065, 0.072, 0.105, 0.95)
            border.color: Theme.alpha(Theme.accent, 0.50); border.width: 1.5
            MouseArea { anchors.fill: parent }

            Column {
                id: recCol
                x: 20; y: 18
                width: parent.width - 40
                spacing: 16

                Row {
                    width: parent.width
                    spacing: 16
                    Rectangle {
                        width: 108; height: 108; radius: 14; clip: true
                        color: "#171a26"
                        border.color: Qt.rgba(1, 1, 1, 0.12)
                        Glyph {
                            anchors.centerIn: parent; name: "music"; size: 42; color: Theme.alpha(Theme.accent, 0.55)
                            visible: recCover.status !== Image.Ready
                        }
                        Image {
                            id: recCover
                            anchors.fill: parent
                            source: player.recognizeResult ? String(player.recognizeResult.cover || player.recognizeResult.ytMusicPoster || "") : ""
                            sourceSize: Qt.size(240, 240)
                            fillMode: Image.PreserveAspectCrop
                            asynchronous: true; smooth: true; mipmap: true
                        }
                    }
                    Column {
                        width: parent.width - 108 - 16
                        anchors.verticalCenter: parent.verticalCenter
                        spacing: 5
                        Row {
                            spacing: 8
                            Glyph { name: "audioLines"; size: 15; color: Theme.accent; anchors.verticalCenter: parent.verticalCenter }
                            Text {
                                text: "РАСПОЗНАН ТРЕК"
                                color: Theme.accent; font.family: Theme.font; font.weight: 800; font.pixelSize: 13
                                font.letterSpacing: 1.2
                            }
                        }
                        Text {
                            width: parent.width
                            text: player.recognizeResult ? String(player.recognizeResult.title || "") : ""
                            color: "#ffffff"; font.family: Theme.font; font.weight: 800; font.pixelSize: 24
                            maximumLineCount: 2; wrapMode: Text.Wrap; elide: Text.ElideRight
                        }
                        Text {
                            width: parent.width
                            visible: text !== ""
                            text: player.recognizeResult ? String(player.recognizeResult.artist || "") : ""
                            color: Theme.text2; font.family: Theme.font; font.weight: 600; font.pixelSize: 18
                            elide: Text.ElideRight
                        }
                        Text {
                            width: parent.width
                            visible: text !== ""
                            text: {
                                if (!player.recognizeResult) return ""
                                var p = []
                                if (player.recognizeResult.album) p.push(player.recognizeResult.album)
                                if (player.recognizeResult.year) p.push(player.recognizeResult.year)
                                if (player.recognizeResult.genre) p.push(player.recognizeResult.genre)
                                return p.join(" · ")
                            }
                            color: Theme.text3; font.family: Theme.font; font.weight: 500; font.pixelSize: 14
                            elide: Text.ElideRight
                        }
                    }
                }

                Row {
                    width: parent.width
                    spacing: 10
                    Repeater {
                        model: player.recognizeActions
                        delegate: Rectangle {
                            required property var modelData
                            required property int index
                            readonly property bool primary: modelData.id === "open"
                            readonly property bool foc: player.recognizeIdx === index
                            width: primary ? Math.round(parent.width * 0.48)
                                           : Math.floor((parent.width - Math.round(parent.width * 0.48) - 10 * (player.recognizeActions.length - 1))
                                                        / Math.max(1, player.recognizeActions.length - 1))
                            height: 48; radius: 12
                            color: primary ? Theme.accent : (foc ? Qt.rgba(1, 1, 1, 0.16) : Qt.rgba(1, 1, 1, 0.08))
                            border.color: foc ? "#ffffff" : (primary ? "transparent" : Qt.rgba(1, 1, 1, 0.14))
                            border.width: foc ? 3 : 1
                            Text {
                                anchors.centerIn: parent
                                text: modelData.text
                                color: primary ? Theme.accentInk : Theme.text1
                                font.family: Theme.font; font.weight: 700; font.pixelSize: 16
                            }
                            MouseArea {
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onEntered: player.recognizeIdx = index
                                onClicked: { player.recognizeIdx = index; player.runRecognizeAction(modelData.id) }
                            }
                        }
                    }
                }
            }
        }
    }

    // ---- next-episode popup ----
    Loader {   // built the first time it shows (04.11.2026: not part of every player's open)
        property bool built: false
        active: built || (player.nextPopShown)
        onLoaded: Qt.callLater(function () { built = true })
        z: 20
        anchors.right: parent.right; anchors.rightMargin: 56
        anchors.bottom: parent.bottom; anchors.bottomMargin: 240
        sourceComponent: Rectangle {
            visible: player.nextPopShown
            width: 384
            height: nxCol.implicitHeight + 32
            radius: 18
            color: Qt.rgba(0.071, 0.078, 0.11, 0.92)
            border.color: Qt.rgba(1, 1, 1, 0.12)

            Column {
                id: nxCol
                x: 16; y: 16
                width: parent.width - 32
                spacing: 14

                Row {
                    width: parent.width
                    spacing: 16
                    Rectangle {
                        width: 132; height: 74; radius: 10; clip: true
                        ArtRect {
                            anchors.fill: parent
                            c0: player.t.g0 !== undefined ? player.t.g0 : "#222"
                            c1: player.t.g1 !== undefined ? player.t.g1 : "#666"
                            angle: (player.t.ga !== undefined ? player.t.ga : 135) + 100
                            // The card used to be the bare gradient: nothing ever fed ArtRect a picture, so
                            // «обложки не грузятся» here while the home screen showed them fine. Same chain as
                            // the «Продолжить» cards — the next episode's own still (16:9, fills the box),
                            // else the show's poster cropped to its top (faces); the gradient stays beneath
                            // while it loads or when both fail. Both URLs are gateway-proxied, like the
                            // ones the home screen loads.
                            cropTop: true
                            posterUrl: player.hideNextDetails ? "" : (player.nextTarget !== null && player.nextTarget.still !== undefined
                                        && player.nextTarget.still !== "" && !player.nextStillFailed)
                                       ? player.nextTarget.still : player.tPoster
                            onLoadFailed: player.nextStillFailed = true
                        }
                        Rectangle { anchors.fill: parent; color: Qt.rgba(0, 0, 0, 0.25) }
                        Glyph { name: "play"; size: 22; color: "#fff"; anchors.centerIn: parent }
                    }
                    Column {
                        width: parent.width - 132 - 16
                        spacing: 4
                        Text {
                            // No countdown on an unverified target — nothing is going to happen on its own.
                            text: (Settings.autoNext && player.nextVerified)
                                  ? ("СЛЕДУЮЩАЯ СЕРИЯ ЧЕРЕЗ " + player.cd(player.nextInMs)) : "СЛЕДУЮЩАЯ СЕРИЯ"
                            color: Theme.accent; font.family: Theme.font; font.weight: 800; font.pixelSize: 13; font.letterSpacing: 0.3
                        }
                        Text {
                            text: player.nextTarget !== null ? ("S" + player.nextTarget.s + ":E" + player.nextTarget.e) : ""
                            color: "#fff"; font.family: Theme.font; font.weight: 800; font.pixelSize: 18
                        }
                        Text {
                            width: parent.width
                            text: player.hideNextDetails ? (Math.ceil(Catalog.episodeSeconds(String(player.entry.id),player.nextTarget.s,player.nextTarget.e)/60) || "—")+" мин" : "«" + player.nextName + "»"
                            color: Theme.text2; font.family: Theme.font; font.weight: 500; font.pixelSize: 14
                            elide: Text.ElideRight
                        }
                        Text {
                            width:parent.width; maximumLineCount:2; elide:Text.ElideRight; wrapMode:Text.WordWrap
                            visible:!player.hideNextDetails && text!==""
                            text:player.nextTarget && !player.hideNextDetails ? player.nextTarget.description : ""
                            color:Theme.text3; font.pixelSize:13
                        }
                    }
                }

                Row {
                    width: parent.width
                    spacing: 10
                    Rectangle {
                        width: (parent.width - 10) / 2; height: 46; radius: 11
                        color: Theme.accent
                        border.color: player.nextIdx === 0 ? "#fff" : "transparent"
                        border.width: player.nextIdx === 0 ? 2 : 0
                        Row {
                            anchors.centerIn: parent; spacing: 8
                            Glyph { name: "play"; size: 18; color: Theme.accentInk; anchors.verticalCenter: parent.verticalCenter }
                            Text { text: player.hideNextDetails ? "Показать подробности" : "Смотреть"; color: Theme.accentInk; font.family: Theme.font; font.weight: 700; font.pixelSize: 16; anchors.verticalCenter: parent.verticalCenter }
                        }
                        MouseArea { anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onEntered: player.nextIdx = 0; onClicked: player.nextCardOk() }
                    }
                    Rectangle {
                        width: (parent.width - 10) / 2; height: 46; radius: 11
                        color: Qt.rgba(1, 1, 1, 0.08)
                        border.color: player.nextIdx === 1 ? Theme.accent : Qt.rgba(1, 1, 1, 0.14)
                        border.width: player.nextIdx === 1 ? 2 : 1
                        Text { anchors.centerIn: parent; text: "Отмена"; color: "#eef1f7"; font.family: Theme.font; font.weight: 700; font.pixelSize: 16 }
                        MouseArea { anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onEntered: player.nextIdx = 1; onClicked: player.dismissNext() }
                    }
                }
            }
        }
    }

    // ---- buffering overlay (only after ~3s of no video, hidden once playback starts) ----
    Rectangle {
        anchors.fill: parent
        visible: player.loadingShown
        color: Qt.rgba(0.031, 0.035, 0.055, 0.72)
        Column {
            anchors.centerIn: parent
            spacing: 24
            Item {
                anchors.horizontalCenter: parent.horizontalCenter
                width: 72; height: 72
                Canvas {
                    anchors.fill: parent
                    onPaint: {
                        var c = getContext("2d")
                        c.clearRect(0, 0, 72, 72)
                        c.lineWidth = 3; c.lineCap = "round"
                        c.strokeStyle = "rgba(255,255,255,0.15)"
                        c.beginPath(); c.arc(36, 36, 32, 0, 2 * Math.PI); c.stroke()
                        c.strokeStyle = "#ff7a18"
                        c.beginPath(); c.arc(36, 36, 32, -Math.PI / 2, Math.PI * 0.1); c.stroke()
                    }
                }
                RotationAnimator on rotation { from: 0; to: 360; duration: 1000; loops: Animation.Infinite; running: player.loadingShown }
            }
            Text { anchors.horizontalCenter: parent.horizontalCenter; text: player.gatewayRecovering ? "Шлюз недоступен, переключаемся…" : player.opening ? "Ищем источник…" : "Ссылка получена, загружаем видео…"; color: "#f4f6fb"; font.family: Theme.font; font.weight: 700; font.pixelSize: 24 }
            Text { anchors.horizontalCenter: parent.horizontalCenter; text: player.gatewayRecovering ? "Подключаем прямой источник" : player.opening ? "Проверяем доступные копии" : (vlc.bufferingPercent>0 && vlc.bufferingPercent<100 ? "Буфер "+vlc.bufferingPercent+"%" : "Ждём первый кадр"); color: Theme.text3; font.family: Theme.font; font.weight: 500; font.pixelSize: 16 }
        }
    }

    // ---- error overlay ----
    // Not while a retry is being resolved: the status is still the failed attempt's until play().
    Loader {   // built the first time it shows (04.11.2026: not part of every player's open)
        property bool built: false
        active: built || (vlc.status === "error" && !player.opening && !player.gatewayRecovering && !player.ambient && !player.kv3d)
        onLoaded: Qt.callLater(function () { built = true })
        anchors.fill: parent
        sourceComponent: Rectangle {
            anchors.fill: parent
            visible: vlc.status === "error" && !player.opening && !player.gatewayRecovering && !player.ambient && !player.kv3d
            color: Qt.rgba(0.031, 0.035, 0.055, 0.88)
            Column {
                anchors.centerIn: parent
                spacing: 0
                Rectangle {
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: 80; height: 80; radius: 24
                    color: Theme.alpha(Theme.error, 0.14); border.color: Theme.alpha(Theme.error, 0.3)
                    Glyph { name: "alert"; size: 38; color: Theme.error; anchors.centerIn: parent }
                }
                Item { width: 1; height: 28 }
                // Streams.resolve() carries the gateway's own diagnosis (retryable) on failure — a
                // rate-limited/blocked-momentarily source (503) reads as "try again shortly" instead of
                // the terminal "unavailable" wording, so a transient hiccup no longer looks identical to
                // "this title genuinely isn't there" (the original complaint this fix targets).
                Text { anchors.horizontalCenter: parent.horizontalCenter
                       text: player.videoUrl !== "" ? "Не удалось воспроизвести"
                             : player.needsUmediaBrowser ? "Umedia просит подтвердить доступ"
                             : (player.streamInfo.retryable ? "Источник временно недоступен" : "Источник недоступен")
                       color: "#f4f6fb"; font.family: Theme.font; font.weight: 800; font.pixelSize: 30 }
                Item { width: 1; height: 12 }
                // Honest diagnosis: a non-empty videoUrl means the gateway DID resolve a stream, so the
                // failure is the client reaching/decoding it (network, VPN/proxy intercepting the CDN, or
                // codec) — not "content deleted". An empty url means no source returned a stream; retryable
                // distinguishes a transient condition (rate-limit/network blip) from a genuine 404/403.
                Text { anchors.horizontalCenter: parent.horizontalCenter; horizontalAlignment: Text.AlignHCenter; width: Math.min(parent.width, 640); wrapMode: Text.WordWrap
                       text: player.videoUrl !== ""
                             ? "Ссылка получена, но поток не открылся — проверьте интернет и, если включён VPN/прокси, доступ к источнику через него"
                             : player.needsUmediaBrowser
                               ? (player.canVerifyHere && player.verificationResult === "retry"
                                  ? "После возврата Umedia снова запросила проверку для плеера."
                                  : player.canVerifyHere && player.verificationResult === "unavailable"
                                    ? "Окно проверки на телевизоре недоступно."
                                    : player.canVerifyHere
                                      ? "Откройте проверку здесь. Когда закончите, нажмите «Готово, продолжить»."
                                      : player.streamInfo.watchLocalCopy ? "Если появится сохранённая копия, просмотр продолжится здесь."
                                      : "Сервис пока не выдал видео. Доступ можно проверить кнопкой «Повторить».")
                                 + (player.recoveryPositionMs > 0 ? " Позиция просмотра — "
                                    + player.fmt(Math.floor(player.recoveryPositionMs / 1000) * 1000).replace(/^0:/, "") + "." : "")
                             : (player.streamInfo.retryable
                                ? "Источник сейчас перегружен или временно ограничивает доступ — попробуйте повторить через минуту"
                                : ((player.t.source !== undefined ? player.t.source : "Источник") + " не вернул ссылку — источник недоступен или контент удалён"))
                       color: Theme.text2; font.family: Theme.font; font.weight: 500; font.pixelSize: 18 }
                Item { width: 1; height: 40 }
                Row {
                    anchors.horizontalCenter: parent.horizontalCenter
                    spacing: 16
                    Repeater {
                        model:player.errorActions
                        delegate:Btn { required property var modelData; required property int index
                            variant:index===0?"primary":"secondary"; text:modelData.text; focused:player.errIdx===index
                            onClicked:{player.errIdx=index;player.errorAction(modelData.id)} }
                    }
                }
            }
        }
    }

    // ---- skip-intro button (#14): during the title sequence / recap the gateway found, or for the
    // first ~90 s of a series episode while nothing is known; also the «Заставка пропущена» toast ----
    Rectangle {
        visible: (player.inIntroWindow && player.uiVisible && player.pop === "" && !player.extrasOpen)
                 || (player.skipToast !== "" && !player.pip)
        z: 16                                                  // above the bottom control overlay (z:15)
        anchors.right: parent.right; anchors.bottom: parent.bottom
        anchors.rightMargin: 40; anchors.bottomMargin: 240     // clear the control band (400 with the audio band, until 19.10)
        width: skipRow.implicitWidth + 36; height: 48; radius: 12
        // Reachable on a remote as its own grid line (see `grid`) — it floats above the control block,
        // so it is the line the highlight reaches by pressing Up from the scrubber, matching the eye.
        readonly property bool skipFoc: player.isFoc("skip")
        color: skipFoc ? Theme.alpha(Theme.accent, 0.22) : Qt.rgba(0, 0, 0, 0.66)
        border.color: skipFoc ? "#fff" : Qt.rgba(1, 1, 1, 0.25); border.width: skipFoc ? 3 : 1
        scale: skipFoc ? 1.06 : 1.0
        Behavior on scale { NumberAnimation { duration: 160 } }
        Row {
            id: skipRow; anchors.centerIn: parent; spacing: 10
            Glyph { name: player.skipToast !== "" ? player.toastIcon : "skipForward"; size: 20; color: "#eef1f7"; anchors.verticalCenter: parent.verticalCenter }
            Text {
                text: player.skipToast !== "" ? player.skipToast
                      : player.introButton
                color: "#eef1f7"; font.family: Theme.font; font.weight: 700; font.pixelSize: 16; anchors.verticalCenter: parent.verticalCenter
            }
        }
        MouseArea { anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                    onEntered: if (player.inIntroWindow) player.focusOn("skip")
                    onClicked: if (player.inIntroWindow) player.skipIntro() }
    }

    // ---- A-B loop badge (#16) ----
    Loader {   // built the first time it shows (04.11.2026: not part of every player's open)
        property bool built: false
        active: built || (player.abA >= 0)
        onLoaded: Qt.callLater(function () { built = true })
        anchors.top: parent.top; anchors.left: parent.left; anchors.topMargin: 24; anchors.leftMargin: 24
        sourceComponent: Rectangle {
            visible: player.abA >= 0 && !player.pip
            width: abRow.implicitWidth + 24; height: 34; radius: 8
            color: Qt.rgba(0, 0, 0, 0.6); border.color: Theme.accent; border.width: 1
            Row {
                id: abRow; anchors.centerIn: parent; spacing: 6
                Glyph { name: "rotateCcw"; size: 15; color: Theme.accent; anchors.verticalCenter: parent.verticalCenter }
                Text { text: player.abB < 0 ? "A установлена (нажмите B)" : "Повтор A–B"; color: "#eef1f7"
                       font.family: Theme.font; font.weight: 700; font.pixelSize: 13; anchors.verticalCenter: parent.verticalCenter }
            }
        }
    }

    // ---- extras panel (#10 speed, #11 chapters, #12 sleep, #13 normalize, #15 sub-scale, #16 A-B) ----
    // Opened with 'M' or the gear-less hotkeys; dpad-navigated like the subs/quality popups. Mouse too.
    Loader {   // built the first time it shows (04.11.2026: not part of every player's open)
        property bool built: false
        active: built || (player.extrasOpen)
        onLoaded: Qt.callLater(function () { built = true })
        anchors.fill: parent
        z: 25                       // modal: above bottom controls (z:15) + next-ep popup (z:20)
        sourceComponent: Rectangle {
            anchors.fill: parent
            visible: player.extrasOpen
            color: Qt.rgba(0.02, 0.02, 0.04, 0.55)
            MouseArea { anchors.fill: parent; onClicked: player.extrasOpen = false }
            Rectangle {
                anchors.right: parent.right; anchors.top: parent.top; anchors.bottom: parent.bottom
                width: 400
                color: Qt.rgba(0.07, 0.08, 0.11, 0.98); border.color: Qt.rgba(1, 1, 1, 0.1); border.width: 1
                Column {
                    anchors.fill: parent; anchors.margins: 28; spacing: 8
                    Text { text: "Настройки"; color: "#f4f6fb"; font.family: Theme.font; font.weight: 800; font.pixelSize: 22 }
                    Item { width: 1; height: 8 }
                    Repeater {
                        model: player.extrasRows   // the visible rows, in their order (chapters / skip only when they apply)
                        delegate: Rectangle {
                            required property int modelData
                            readonly property int index: modelData
                            width: 344; height: 56; radius: 11
                            color: player.extrasIdx === index ? Theme.alpha(Theme.accent, 0.16) : Qt.rgba(1, 1, 1, 0.05)
                            border.color: player.extrasIdx === index ? Theme.accent : Qt.rgba(1, 1, 1, 0.1); border.width: 1
                            Text {
                                anchors.left: parent.left; anchors.leftMargin: 16; anchors.verticalCenter: parent.verticalCenter
                                text: player.extraLabel(index); color: "#eef1f7"; font.family: Theme.font; font.weight: 600; font.pixelSize: 16
                            }
                            Text {
                                anchors.right: parent.right; anchors.rightMargin: 16; anchors.verticalCenter: parent.verticalCenter
                                text: player.extraValue(index); color: Theme.accent; font.family: Theme.font; font.weight: 800; font.pixelSize: 16
                            }
                            MouseArea {
                                anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                                onEntered: player.extrasIdx = index
                                onClicked: { player.extrasIdx = index; player.extraAct(index, 0) }
                            }
                        }
                    }
                    // Keyboard hotkey legend removed by request.
                }
            }
        }
    }

    // ---- inline transport components ----
    // Kids screen time: «Осталось 5 минут» / «Эту серию досмотрим» in the corner for a few seconds.
    Rectangle {
        id: kidsToast
        function show() { visible = true; kidsToastOff.restart() }
        visible: false
        z: 880
        anchors.right: parent.right; anchors.top: parent.top; anchors.margins: 60
        height: 120; width: toastCol.implicitWidth + 150; radius: 40
        color: Qt.rgba(0.055, 0.063, 0.15, 0.92)
        border.color: Qt.rgba(1, 1, 1, 0.14)
        Glyph { name: "wxSun"; size: 52; color: "#ffd23f"; x: 36; anchors.verticalCenter: parent.verticalCenter }
        Column {
            id: toastCol
            x: 108; anchors.verticalCenter: parent.verticalCenter
            spacing: 4
            Text {
                text: player.kidsLastEp ? "Время вышло" : "Осталось 5 минут"
                color: "#ffffff"; font.family: Theme.font; font.pixelSize: 36; font.weight: 800
            }
            Text {
                text: player.kidsLastEp ? "Эту серию досмотрим — и всё на сегодня" : "Потом мультики закончатся"
                color: Qt.rgba(1, 1, 1, 0.8); font.family: Theme.font; font.pixelSize: 22; font.weight: 700
            }
        }
        Timer { id: kidsToastOff; interval: 9000; onTriggered: kidsToast.visible = false }
    }

    // Kids mode's break (goNext): opaque over the picture — the video plane beneath shows nothing.
    Loader {   // built the first time it shows (04.11.2026: not part of every player's open)
        property bool built: false
        active: built || (player.kidsBreak)
        onLoaded: Qt.callLater(function () { built = true })
        anchors.fill: parent
        z: 900
        sourceComponent: Rectangle {
            visible: player.kidsBreak
            anchors.fill: parent
            gradient: Gradient {
                GradientStop { position: 0.0; color: "#2b2470" }
                GradientStop { position: 0.6; color: "#0f1130" }
            }
            MouseArea { anchors.fill: parent; onClicked: player.back() }
            Column {
                anchors.centerIn: parent
                spacing: 22
                KidsFox { size: 150; anchors.horizontalCenter: parent.horizontalCenter }
                Text {
                    anchors.horizontalCenter: parent.horizontalCenter
                    text: "Перерыв!"
                    color: "#ffffff"; font.family: Theme.font; font.pixelSize: 76; font.weight: 800
                }
                Text {
                    anchors.horizontalCenter: parent.horizontalCenter
                    text: "Пора размяться! Мультики будут " + KidsMode.breakLeftText + "."
                    color: Qt.rgba(1, 1, 1, 0.8); font.family: Theme.font; font.pixelSize: 32; font.weight: 700
                }
                Item { width: 1; height: 24 }
                Rectangle {
                    anchors.horizontalCenter: parent.horizontalCenter
                    height: 78; width: okTxt.implicitWidth + 72; radius: 39
                    color: "#ffd23f"
                    Text { id: okTxt; anchors.centerIn: parent; text: "OK — к мультикам"; color: "#2a1d00"
                           font.family: Theme.font; font.pixelSize: 28; font.weight: 800 }
                }
            }
        }
    }

    component CtrlBtn: Item {
        property string icon: ""
        property string label: ""
        property bool focused: false
        signal clicked()
        signal hoverEntered()
        implicitWidth: cbRow.implicitWidth + 36
        width: implicitWidth; height: 56
        scale: focused ? 1.06 : 1.0
        Behavior on scale { NumberAnimation { duration: 160 } }
        Rectangle {
            anchors.fill: parent; radius: Theme.rBtn
            color: parent.focused ? Theme.alpha(Theme.accent, 0.22) : Qt.rgba(1, 1, 1, 0.08)
            border.color: parent.focused ? "#fff" : Qt.rgba(1, 1, 1, 0.12); border.width: parent.focused ? 3 : 1
        }
        Row {
            id: cbRow
            anchors.centerIn: parent; spacing: 10
            Glyph { name: parent.parent.icon; size: 24; color: parent.parent.focused ? Theme.accent : "#eef1f7"; anchors.verticalCenter: parent.verticalCenter }
            Text { text: parent.parent.label; color: "#eef1f7"; font.family: Theme.font; font.weight: 700; font.pixelSize: 16; anchors.verticalCenter: parent.verticalCenter }
        }
        MouseArea { anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: parent.clicked(); onEntered: parent.hoverEntered() }
    }

    component PillToggle: Item {
        property string icon: ""
        property string label: ""
        property string sub: ""
        property bool active: false
        property bool focused: false
        signal clicked()
        signal hoverEntered()
        implicitWidth: ptRow.implicitWidth + 40
        width: implicitWidth; height: 56
        scale: focused ? 1.06 : 1.0
        Behavior on scale { NumberAnimation { duration: 160 } }
        Rectangle {
            anchors.fill: parent; radius: Theme.rBtn
            // A 1px accent border meant BOTH "focused" and "on" — the pills were the two controls the
            // user could not tell the highlight was sitting on. White ring = focus, accent = on.
            color: parent.focused ? Theme.alpha(Theme.accent, 0.22)
                 : (parent.active ? Theme.alpha(Theme.accent, 0.14) : Qt.rgba(1, 1, 1, 0.08))
            border.color: parent.focused ? "#fff" : (parent.active ? Theme.accent : Qt.rgba(1, 1, 1, 0.12))
            border.width: parent.focused ? 3 : 1
        }
        Row {
            id: ptRow
            anchors.centerIn: parent; spacing: 12
            Glyph { name: parent.parent.icon; size: 22; color: parent.parent.active ? Theme.accent : "#eef1f7"; anchors.verticalCenter: parent.verticalCenter }
            Column {
                anchors.verticalCenter: parent.verticalCenter; spacing: 1
                Text { text: parent.parent.parent.label; color: Theme.text3; font.family: Theme.font; font.weight: 600; font.pixelSize: 12 }
                Text { text: parent.parent.parent.sub; color: parent.parent.parent.active ? Theme.accent : "#eef1f7"; font.family: Theme.font; font.weight: 700; font.pixelSize: 16 }
            }
        }
        MouseArea { anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: parent.clicked(); onEntered: parent.hoverEntered() }
    }
    Btn {
        visible: Haiku.filmMuted; z: 15
        anchors.right: parent.right; anchors.top: parent.top; anchors.margins: 24
        text: "Микрофон выключен"; icon: "mic"
        onClicked: Haiku.filmMuted = false
    }

    Rectangle {
        anchors.fill: parent; visible: player.askToFinish; color: "#e6101420"; z: 80
        Column {
            anchors.centerIn: parent; spacing: 22
            Text { text:"Время на сегодня закончилось";color:Theme.text1;font.pixelSize:40;font.family:Theme.font }
            Btn { text:"Досмотреть эту серию · PIN";focused:true
                onClicked:finishPin.open("finishEpisode",{id:entry.id,s:entry.s,e:entry.e,session:player.childSession}) }
            Btn { text:"На главную";onClicked:{player.askToFinish=false;player.back()} }
        }
    }
    MoviePlaylist {
        id: filmPlaylist
        anchors.fill: parent; z: 70
        movies: filmQueue
        inPlayer: true
        onVisibleChanged: {
            if (visible) player.hideUi()
            else if (player.ready && filmQueue.available) player.wake()
        }
    }
    PinPad {
        id:finishPin; anchors.fill:parent; z:82
        onAccepted: {player.askToFinish=false;player.kidsLastEp=true;player.mediaKey(Qt.Key_MediaPlay)}
    }

}
