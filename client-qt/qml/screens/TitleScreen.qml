import QtQuick
import App

Item {
    id: title
    focus: true
    // Hidden TitleScreen must not expose dozens of off-screen episode cards to Android Accessibility
    // (QAccessibleQuickWindow::rootItems stalled the GUI thread on 65-ep seasons right as PlayerScreen opened).
    Accessible.ignored: !title.visible

    signal back()
    signal openPlayer(var entry)
    signal openTitle(string id)
    signal openWanted(string id)   // «Желаемое» with this title in focus (its download is under way)
    signal openTrailer(var item)   // YouTube trailer from TMDB (plays in PlayerScreen with noSave: true)

    property string tid: "breakingbad"
    // Assigning `undefined` to a string property is REFUSED by Qt — it logs a warning and leaves the
    // previous value on screen. That is why an unknown title showed the last title this screen ever
    // rendered (at startup: the featured card, «Во все тяжкие») instead of showing nothing: a blank
    // page is honest, another show's name is not.
    readonly property string tName: (t.title !== undefined) ? t.title : ""
    // …and the same guard for every other field this page prints. tName got it when the bug was first
    // understood; these did not, so opening a title the catalog does not know (arrived from search, or
    // from the player handing over a umedia show) left the PREVIOUS title's year, age rating, runtime
    // and synopsis on screen — silently, since Qt only logs a warning. The device log shows this firing
    // in every session («Unable to assign [undefined] to QString», TitleScreen.qml:481/485/487/493).
    // `> 0` as well as defined: an unknown year is stored as 0, and printing a bare «0» next to the
    // rating reads as a real (wrong) value rather than as missing data.
    readonly property string tYear:    (t.year !== undefined && t.year > 0) ? String(t.year) : ""
    readonly property string tAge:     (t.age     !== undefined) ? t.age : ""
    readonly property string tRuntime: (t.runtime !== undefined) ? t.runtime : ""
    readonly property string tDesc:    (t.desc    !== undefined) ? t.desc : ""
    property string _seriesOverview: ""
    property string _trailerKey: ""
    property string _trailerTitle: ""
    property string _trailerLang: ""
    property var _trailers: []
    readonly property string seriesInfoKey: isSeries ? (_imdbId !== "" ? _imdbId : posterKey) : ""
    readonly property string displayDesc: {
        if (isSeries && _seriesOverview !== ""
                && (tDesc === "" || (typeof Tmdb !== "undefined" && Tmdb.isStubDescription(tDesc))))
            return _seriesOverview
        return tDesc
    }
    onSeriesInfoKeyChanged: if (visible) _fetchSeriesInfo()
    function _fetchSeriesInfo() {
        if (!isSeries || typeof Tmdb === "undefined" || !Tmdb.enabled) return
        if (seriesInfoKey === "") return
        if ((t.title === undefined || t.title === "") && _imdbId === "") return
        Tmdb.fetchSeriesInfo(seriesInfoKey, t.title !== undefined ? t.title : "",
                             t.year !== undefined ? t.year : 0, _imdbId)
    }
    function watchTrailer() {
        if (!hasTrailer) return
        var fallbacks = []
        for (var i = 0; i < _trailers.length; i++) {
            var tr = _trailers[i]
            if (tr && tr.key && String(tr.key) !== _trailerKey)
                fallbacks.push({ key: String(tr.key), title: String(tr.title || ""), lang: String(tr.lang || "") })
        }
        openTrailer({ id: _trailerKey,
                      title: tName !== "" ? (tName + " — Трейлер") : "Трейлер",
                      poster: displayPoster,
                      channel: _trailerTitle,
                      fallbacks: fallbacks })
    }
    // Gradient placeholder. Same failure, uglier: an undefined colour leaves the PREVIOUS card's
    // colours, and an undefined angle makes `ga - 20` NaN, which takes ArtRect's canvas down with
    // «createLinearGradient(): Incorrect arguments» — so the placeholder does not draw at all.
    // The defaults match the ones ContinueCard.qml:56 and Poster.qml:71 already use.
    readonly property color tG0: (t.g0 !== undefined) ? t.g0 : "#222"
    readonly property color tG1: (t.g1 !== undefined) ? t.g1 : "#666"
    readonly property real  tGa: (t.ga !== undefined) ? t.ga : 120
    // Reading Catalog.revision is what makes this binding re-run when the catalog learns about `tid`
    // AFTER we first asked (the player handing over a show that isn't in the catalog). Without it the
    // page kept the empty answer from the first read and showed nothing — see Catalog::revision.
    readonly property var t: Catalog.revision >= 0 ? Catalog.title(tid) : ({})
    readonly property bool isSeries: t.type === "series"
    MovieCollection {
        id: films
        eligible: title.visible && title.t.type === "movie"
        filmId: title.tid
        filmName: title.tName
        year: Number(title.tYear)
        imdbId: title._imdbId
        onPlay: entry => { playlist.close(); title.openPlayer(entry) }
    }
    property int season: 1
    // For a multi-source title the chip shows the chosen offer (or "Авто"); otherwise the title's source.
    property string source: multiSource ? (chosenSrc === "" ? "Авто" : srcLabel(chosenSrc))
                                         : (t.source !== undefined ? t.source : "Umedia")
    property string dub: t.dub !== undefined ? t.dub : "LostFilm"
    property string menu: ""        // "" | "source" | "dub"
    property int menuIdx: 0
    property var eps: []
    // #1 cover backfill on the DETAIL screen: the hero poster + backdrop bind to the source poster,
    // but IMDb-chart cards (and other sources) often have none — the grid backfills from TMDB via
    // Poster.qml, the detail screen did not, so e.g. «Бэтмен» showed a blank hero. Fetch a TMDB cover
    // by the tconst and use it as the fallback. Keyed on imdbId so deliveries can't cross titles.
    property string _tmdbPoster: ""
    readonly property string posterKey: (t.imdbId !== undefined && t.imdbId !== "") ? t.imdbId
                                         : (tid + "#" + (t.title !== undefined ? t.title : "") + "|" + (t.year !== undefined ? t.year : 0))
    readonly property string sourcePoster: t.poster || ""
    property string failedSourcePoster: ""
    readonly property string displayPoster: sourcePoster !== failedSourcePoster ? sourcePoster : _tmdbPoster
    onPosterKeyChanged: { _tmdbPoster = ""; if (visible) _backfillPoster() }
    onSourcePosterChanged: if (visible) _backfillPoster()
    function _backfillPoster() {
        if (typeof Tmdb === "undefined" || !Tmdb.enabled) return
        if (sourcePoster !== failedSourcePoster && sourcePoster !== "") return
        if (_tmdbPoster !== "") return
        if ((t.title === undefined || t.title === "") && (t.imdbId === undefined || t.imdbId === "")) return
        Tmdb.fetchPoster(posterKey, t.title !== undefined ? t.title : "", t.year !== undefined ? t.year : 0,
                         t.imdbId !== undefined ? t.imdbId : "", isSeries)
    }
    function _sourcePosterFailed() {
        if (sourcePoster === "" || failedSourcePoster === sourcePoster) return
        failedSourcePoster = sourcePoster
        _backfillPoster()
    }
    property var contEp: ({ s: 1, e: 1, resume: false })
    property bool inList: false   // is this title in the user's "Моё" watchlist
    // «Желаемое» (src/Wanted.h, the gateway's list): a title with no source — not on umedia, not on the
    // HDD — can be wished for; on the PC a release of it is then picked and downloaded onto the HDD, and
    // the title turns playable from there. Torrents stopped being a playback source on 2026-10-23.
    property var want: ({})   // this title's entry on that list, {} = not on it
    readonly property bool wanted: want.id !== undefined
    readonly property string wantState: wanted ? (want.state || "wanted") : ""
    function _wantRefresh() { want = Wanted.item(tid) }
    function _gb(b) {   // «640 МБ», «7,4 ГБ»
        b = b || 0
        if (b < 1073741824) return Math.round(b / 1048576) + " МБ"
        return (Math.round(b / 107374182.4) / 10).toString().replace(".", ",") + " ГБ"
    }
    readonly property string wantLabel:
        wantState === "" ? "В желаемое"
      : wantState === "starting" ? "Готовим загрузку…"
      : wantState === "downloading" ? ("На HDD · " + Math.floor((want.progress || 0) * 100) + "%")
      : wantState === "done" ? "Скачано на HDD"
      : wantState === "error" ? "Загрузка не удалась"
      : "В желаемом"
    readonly property string wantIcon:
        wantState === "" ? "heart"
      : (wantState === "starting" || wantState === "downloading") ? "download"
      : wantState === "done" ? "check" : wantState === "error" ? "alert" : "heartFill"
    readonly property string wantHint:
        wantState === "" ? (resolving ? "Проверяем, нет ли фильма в Umedia…"
                                       : "Этого нет ни в Umedia, ни на HDD. Добавьте в «Желаемое» — на ПК выберете раздачу и скачаете её на HDD.")
      : wantState === "wanted" ? "В «Желаемом». Раздачу выбирают на ПК: Моё → Желаемое — и фильм скачается на HDD."
      : wantState === "starting" ? ("Раздача «" + (want.release || "") + "» добавлена, ждём список файлов.")
      : wantState === "downloading" ? ("Качается на HDD: " + _gb(want.bytes) + " из " + _gb(want.total) + ". Как докачается — появится кнопка «Смотреть».")
      : wantState === "done" ? "Скачано на HDD — появится в каталоге после его обновления (обычно минута-две)."
      : ("Загрузка не удалась: " + (want.error || "причина неизвестна") + ". На ПК можно выбрать другую раздачу.")
    // A film the catalog calls «нет источника» may be on umedia after all: the catalog build asks umedia's
    // search about only a handful of chart films, and «Игра в имитацию» was there all along (2026-10-23).
    // The page asks the gateway's film matcher once per opening (Catalog.requestResolve →
    // /api/title/resolve); if it is there, the card turns playable on the spot and «Смотреть» appears.
    property string _resolveAsked: ""
    property bool resolving: false
    function _askResolve() {
        if (avail || isSeries || tid === "" || _resolveAsked === tid) return
        _resolveAsked = tid
        resolving = true
        Catalog.requestResolve(tid)
    }
    Connections {
        target: Catalog
        function onTitleResolved(id, available) { if (id === title.tid) title.resolving = false }
    }
    // OK on the wish button: add / take off the list; while a download runs (or once it landed) it
    // opens «Желаемое» instead — taking a title off the list from the sofa would also cancel its download.
    function pressWant() {
        if (wantState === "starting" || wantState === "downloading" || wantState === "done") { openWanted(tid); return }
        if (wanted) { Wanted.remove(tid); return }
        var m = Object.assign({}, t)
        m.id = tid
        Wanted.add(m)
    }
    // A umedia series opened from SEARCH carries only a placeholder (seasons=1, generic «Серия N»
    // episodes) because browsing every search hit up front is too slow. On open + season switch we
    // pull the REAL season count + that season's episodes from the gateway (Catalog.umediaSeries
    // merges them into the catalog), so the season tabs + episode thumbnails become correct.
    property int _umSeasons: 0
    // Set only when the gateway CONFIRMS (HTTP 404) the current season doesn't exist for this title —
    // as opposed to "haven't heard back yet" / a transient failure, which must keep showing whatever
    // eps already has (iter 19: never treat a still-resolving title as confirmed-empty). Reset before
    // every resolve so a prior season's not-found doesn't bleed into a freshly-selected season while
    // its own request is still in flight.
    property bool _seasonNotFound: false
    // The show's tconst from wherever it is known (the id itself, the catalog entry, or the gateway's
    // series reply for a bare umedia ref). Drives the TMDB lookups and their provenance check.
    readonly property string _imdbId: Catalog.revision >= 0 ? Catalog.imdbIdFor(tid) : ""
    // A umedia SEARCH result carries a live cat_id in its id; a canonical imdb_<tconst> id (the
    // cross-source merge's merged-identity card) has no cat_id but may still be backed by a real
    // umedia offer server-side — Catalog.requestSeries resolves that id -> ref on the gateway (same
    // offers/idToRef chain playback already uses), so gate on EITHER form instead of cat_id= alone.
    // Compute the check INLINE each call — a readonly-property binding cached a stale false (the &&
    // short-circuited before registering tid as a dependency, so it never re-evaluated).
    // ASYNCHRONOUS (Catalog.requestSeries → onSeriesReady below). This was Catalog.umediaSeries, a
    // nested event loop of up to 12 s (4 s on the TV) on every title open and season switch — the
    // page could not be scrolled or left while the season tree was walked — and it had no direct-mode
    // path at all, so with the PC off a show's page listed eight fabricated «Серия N». requestSeries
    // asks umedia itself in direct mode.
    function _resolveUmedia() {
        _askResolve()
        if (tid.indexOf("cat_id=") < 0 && tid.indexOf("imdb_") !== 0) { _fillFromTmdb(); return }
        _seasonNotFound = false
        Catalog.requestSeries(tid, season, _imdbId, t.poster !== undefined ? t.poster : "")
    }
    // A listing for THIS title and season landed (asked for here, or by Home/the player).
    function _applySeries(seasons, notFound) {
        if (seasons > 0) _umSeasons = seasons
        _seasonNotFound = notFound === true
        // Skip the fake-placeholder fallback for a confirmed-404 season — mergedEpisodes() ->
        // Catalog.episodes() would otherwise fabricate 8 generic "Серия N" episodes with no real
        // data (the same pattern iter 19 eliminated for a different trigger). Any other outcome
        // (success, or still-unresolved/timeout) keeps the existing behavior unchanged.
        _setEps((isSeries && avail) ? (_seasonNotFound ? [] : mergedEpisodes()) : [])   // re-read now that the real episodes are merged in
        // The listing is what makes «Продолжить» able to tell "next episode" from "show finished" —
        // recompute it here, or the button keeps whatever it guessed before the resolve landed.
        contEp = continueEntry()
        // The gateway may have named the tconst of a bare umedia ref: keep it with the history too,
        // so the continue card and a later direct-mode session know the show.
        if (_imdbId !== "") ProgressStore.rememberImdbId(tid, _imdbId)
        _fillFromTmdb()
    }
    // TMDB (via the relay) fills ONLY what the gateway left empty: a missing still, or a label that
    // is no name at all («Сверхъестественное s09e01 LostFilm», «Серия 3»). With the gateway up it
    // usually has nothing to do. Keep its fill-in for the current identity and season so changes to
    // playback progress can redraw the episode list without dropping its names and stills.
    property string _episodeMetaKey: ""
    property var _episodeStills: ({})
    property var _episodeNames: ({})
    function _fillFromTmdb() {
        if (!isSeries || t.sourceEpisodeOrder || typeof Tmdb === "undefined" || !Tmdb.enabled || eps.length === 0) return
        var gap = false
        for (var i = 0; i < eps.length && !gap; i++)
            gap = (eps[i].still === undefined || eps[i].still === "") || Tmdb.isPlaceholderEpisodeName(eps[i].title || "")
        if (!gap) return
        Tmdb.fetchSeasonStills(tid, t.title !== undefined ? t.title : "",
                               t.year !== undefined ? t.year : 0, _imdbId, season)
    }
    // The embedded demo's `seasons` are decorative, hence its cap; a real catalog's count is used as
    // is. In direct mode umedia answers for one season at a time and never with a count, so the tabs
    // reach at least the season being shown (a show opened from «Продолжить» on season 9).
    readonly property int seasonCount: _umSeasons > 0 ? _umSeasons
                                       : Math.max(Math.min(t.seasons !== undefined ? t.seasons : 0,
                                                           Catalog.origin === "embedded" ? 5 : 99),
                                                  UmediaDirect.active ? season : 0)
    readonly property bool avail: t.available === undefined || t.available === true   // IMDb-discovery titles with no source are not playable
    // «Скачать» (an offline copy on the PC) means nothing for a title that already plays FROM the PC's HDD.
    readonly property bool canDl: avail && t.source !== "local"
    readonly property bool hasTrailer: isSeries && _trailerKey !== "" && !KidsMode.active && !UmediaDirect.active && AudioTools.available
    readonly property int trailerCell: avail ? (canDl ? 3 : 2) : 1
    readonly property int listCell: (avail ? (canDl ? 3 : 2) : 1) + (hasTrailer ? 1 : 0)   // the «В список» button's place in row 0
    // Kids mode (docs/27-kids-mode.md, the plan's mockup 8): what the child sees of this title — «Можно детям» (allowed
    // by a grown-up or by the rule) or «Разрешить детям» — after «В список»; OK changes it with the kids PIN. Shown
    // once there is a kids profile and the gateway knows the title.
    readonly property bool kidsBtn: KidsMode.configured && !KidsMode.active && avail && String(tid).indexOf("ytv_") !== 0
    property string kidsVerdict: ""
    readonly property bool kidsShown: kidsBtn && kidsVerdict !== ""
    readonly property bool kidsSees: kidsVerdict === "allow" || kidsVerdict === "auto"
    readonly property int kidsCell: listCell + 1
    function loadKids() { kidsVerdict = ""; if (kidsBtn) KidsMode.loadVerdict(tid) }
    function toggleKids() {
        pinPad.open("decide", { id: tid, decision: kidsSees ? "deny" : "allow", name: t.title !== undefined ? t.title : "" })
    }
    Connections {
        target: KidsMode
        function onVerdictLoaded(id, verdict) { if (id === title.tid) title.kidsVerdict = verdict }
        function onDecided(id, ok, verdict) { if (ok && id === title.tid) title.kidsVerdict = verdict }
    }

    // Cross-source offers of a merged canonical card (R1): [{source, id, quality, dub}]. When a title is
    // available from >1 source the "Источник видео" chip lets the user pick one; "" = Авто (server's best
    // offer). The pick is passed to the player as entry.src so /api/streams resolves that source —
    // watch-progress still keys on the canonical id, so cross-source "continue" is unaffected.
    readonly property var offers: t.offers !== undefined ? t.offers : []
    readonly property bool multiSource: offers.length > 1
    property string chosenSrc: Settings.sourceFor(tid,offers, "")   // "" = Авто (best); else a source name present in offers
    function srcLabel(s) {
        return ({ jellyfin: "Jellyfin", emby: "Emby", plex: "Plex", local: "HDD", umedia: "Umedia",
                  xtream: "IPTV", dlna: "DLNA", subsonic: "Subsonic" })[s] || s
    }
    // Build the play entry, attaching the chosen source for a multi-source title.
    property var revealedEpisodes: ({})
    function hiddenEpisode(ep) {
        return Settings.hideEpisodeSpoilers && !ep.watched && !(ep.progress>0) && !revealedEpisodes[tid+"|"+season+"|"+ep.n]
    }
    function pickEpisode(ep) {
        if (hiddenEpisode(ep)) {
            const next=Object.assign({},revealedEpisodes)
            next[tid+"|"+season+"|"+ep.n]=true
            revealedEpisodes=next
        } else openPlayer(playArgs({id:tid,s:season,e:ep.n}))
    }
    function playArgs(b) { if (multiSource && chosenSrc !== "") b.src = chosenSrc; return b }
    // «Смотреть с начала»: a series from its first episode; a film from 0:00 of the film itself. It used to be s1e1 for a
    // film too — the player took the film for a series («Серии» led to an empty episode page, the label read «Сезон 1 ·
    // Серия 1») and kept its position under s1e1, beside the film's own s0e0 history (06.11.2026).
    function fromStartArgs() { return isSeries ? { id: tid, s: 1, e: 1 } : { id: tid, fromStart: true } }

    // Offline download state (matches the play key: a movie resolves at s=0,e=0; a series at contEp).
    readonly property int dlS: isSeries ? contEp.s : 0
    readonly property int dlE: isSeries ? contEp.e : 0
    property string dlStatus: "none"   // "none" | "downloading" | "done" | "error"
    // Asked asynchronously (Catalog.requestDownloadStatus → onDownloadStatusReady below). The blocking
    // Catalog.downloadStatus sat in a nested event loop — up to ~4 s on the TV with the PC slow or
    // off — 300 ms after every title open, i.e. right when the user starts moving on the page.
    // `_dlLocal`: the user pressed «Скачать»/«Скачано» since the ask; a late answer must not undo it.
    property bool _dlLocal: false
    // The button's episode moved (the season listing landed, or progress changed): the status held is
    // another episode's — or, right after a title change, another TITLE's. Forget it and ask again; an
    // answer dropped as stale above is never re-asked otherwise, and the page kept «Скачано» from the
    // previous title (pressing it removed a download that does not exist).
    onDlSChanged: _dlMoved()
    onDlEChanged: _dlMoved()
    function _dlMoved() {
        dlStatus = "none"
        _dlLocal = false
        if (visible) dlDefer.restart()
    }
    function refreshDl() {
        _dlLocal = false
        if (!avail) { dlStatus = "none"; return }
        Catalog.requestDownloadStatus(tid, dlS, dlE)
    }
    function doDownload() {
        _dlLocal = true
        if (dlStatus === "done") { Catalog.removeDownload(tid, dlS, dlE); dlStatus = "none"; return }
        Catalog.download(tid, dlS, dlE, t.title !== undefined ? t.title : "")
        dlStatus = "downloading"
    }

    // Genre-overlap "similar titles" (movies fill their lower half with this shelf). The primary genre
    // is weighted highest (first listed = most defining), same media type gets a bonus, and ties break
    // on IMDb rating so the strongest matches surface first.
    // Gated on `visible`: this screen exists from startup, and computeSimilar() walks the WHOLE
    // catalog (Catalog.search("") converts every title to JS) — doing that for an unseen screen was
    // pure startup cost. Refreshed from the single onVisibleChanged handler below and on tid change.
    property var similarList: []
    // Coalesced through Qt.callLater: opening a title flips `visible` AND `tid` in one go (search and
    // Home switch the screen first, then the id), and each used to rebuild the list — two whole-catalog
    // conversions per open, the first one for the PREVIOUS title. callLater runs it once, afterwards.
    // Computed once per title and catalog revision (03.11.2026): back from the player (or any re-show) it is the same
    // list, and a series shows no similar shelf at all — both converted the whole catalog to JS on the TV's GUI
    // thread for nothing.
    property string _similarKey: ""
    function _refreshSimilar() {
        if (!title.visible) return
        var k = title.tid + "|" + Catalog.revision
        if (k === title._similarKey) return
        title._similarKey = k
        similarList = title.isSeries ? [] : computeSimilar()
    }
    function computeSimilar() {
        var gw = {}                                   // genre -> position weight (first genre matters most)
        var gs = t.genres !== undefined ? t.genres : []
        for (var i = 0; i < gs.length; i++) gw[gs[i]] = (i === 0 ? 3 : (i === 1 ? 2 : 1))
        var all = Catalog.search("")
        var scored = []
        for (var j = 0; j < all.length; j++) {
            var o = all[j]
            if (o.id === tid) continue
            var sc = 0
            var og = o.genres !== undefined ? o.genres : []
            for (var k = 0; k < og.length; k++) if (gw[og[k]] !== undefined) sc += gw[og[k]]
            if (sc <= 0) continue
            if (o.type === t.type) sc += 2           // same kind (movie/series) is more "similar"
            scored.push({ sc: sc, r: (o.imdb !== undefined ? o.imdb : 0), t: o })
        }
        scored.sort(function (a, b) { return (b.sc - a.sc) || (b.r - a.r) })
        var out = []
        for (var m = 0; m < scored.length && m < 6; m++) out.push(scored[m].t)
        return out
    }

    // Merge REAL watch progress over the catalog's demo episode flags.
    // latestForEpisode, NOT get: history is keyed per DUB (and per profile), so an episode watched
    // with «Track 1» is stored under `id:s:e:Track 1:p:Зритель`. get(tid, season, n) asks for the
    // bare `id:s:e` key, which nothing ever writes — it always came back empty, hasReal stayed false
    // and this whole function returned `base` untouched. Result: not a single watched tick or
    // progress bar in the episode list, however much of the season you had seen. Same call shape as
    // PlayerScreen.qml:375, which had it right.
    // One call for the whole season (04.11.2026): episodeStates = latestForEpisode of every episode at once, with
    // its isWatched verdict. Was latestForEpisode per episode, twice — each a walk over the whole history: with
    // ~330 entries opening a series stalled the TV's GUI thread for most of a second.
    function mergedEpisodes() {
        var base = Catalog.episodes(tid, season)
        var st = ProgressStore.episodeStates(tid, season, Settings.profileName)
        var hasReal = false
        for (var i = 0; i < base.length; i++) {
            var s0 = st[base[i].n]
            if (s0 !== undefined && s0.progress !== undefined) { hasReal = true; break }
        }
        if (!hasReal)
            return base
        // latest not-finished entry for this title+season = "current". Finished = ProgressStore's one
        // "effectively watched" rule, the same one the continue row and «Продолжить» use — a tick
        // here and a «Далее» on Home can no longer disagree about the same episode.
        // recentFor = this title's part of recent(50): the same window, without 50 maps for JS to skip.
        var curN = -1, curProg = 0
        var rec = ProgressStore.recentFor(tid, 50, Settings.profileName)
        for (var r = 0; r < rec.length; r++) {
            var it = rec[r]
            if (it.s === season && !ProgressStore.isWatched(it)) { curN = it.e; curProg = it.progress; break }
        }
        var out = []
        for (var j = 0; j < base.length; j++) {
            var ep = Object.assign({}, base[j])
            var p = st[ep.n]
            ep.watched = p !== undefined && p.progress !== undefined && p.watched === true
            ep.current = ep.n === curN
            ep.progress = ep.current ? curProg : 0
            out.push(ep)
        }
        return out
    }
    function continueEntry() {
        // Prefer real watch progress (resume = a genuine "Continue"). The NEWEST entry for this
        // title decides — walking past it to an older unfinished one used to send «Продолжить» a
        // whole episode BACKWARDS once you finished one (S6E12 done → the button offered S6E11).
        var rec = ProgressStore.recentFor(tid, 50, Settings.profileName)   // this title's part of recent(50)
        for (var i = 0; i < rec.length; i++) {
            var r = rec[i]
            if (r.s === undefined || r.progress === undefined) continue
            // Effectively watched (in the credits, or within max(3 min, 5 %) of the end) = done:
            // continue means the NEXT episode from 00:00, exactly like the «Продолжить просмотр» card
            // on Home — both ask ProgressStore.isWatched, so they cannot disagree.
            var done = ProgressStore.isWatched(r)
            if (!done) return { s: r.s, e: r.e, resume: true }
            // resume:true = the button keeps naming the episode («Продолжить S6:E13»); the show IS
            // in progress even though this particular episode starts at 00:00. Only a CONFIRMED
            // episode though (guessed === undefined): this is the screen's default-focused button, so
            // offering an episode that merely ought to exist means OK lands on the error overlay.
            var nx = (r.s > 0) ? Catalog.nextEpisode(tid, r.s, r.e) : null
            if (nx && nx.e !== undefined && nx.guessed !== true) return { s: nx.s, e: nx.e, resume: true }
            break   // nothing after it (show finished): fall through to the defaults below
        }
        // Else honor a catalog-marked "current" episode (demo data), if any.
        var base = Catalog.episodes(tid, 1)
        for (var j = 0; j < base.length; j++)
            if (base[j].current === true)
                return { s: 1, e: base[j].n, resume: true }
        // Nothing watched yet → start from the beginning (no phantom "Continue S1:E4").
        return { s: 1, e: 1, resume: false }
    }
    // A show the catalog does not hold — a umedia ref from the watch history, reached through the TV
    // launcher's «continue» tile (Main.qml opens the title page for a link without an episode) or
    // any other path that hands over just the id — rendered as a blank page: no name, no episode
    // list. The history entry carries the display metadata (and the tconst, when known); teach the
    // catalog from it, exactly as the player does before it opens this page (goToSeries).
    function _adoptFromHistory() {
        if (tid === "" || t.title !== undefined) return
        var rec = ProgressStore.recentFor(tid, 1000, Settings.profileName)   // was recent(1000): every entry into JS
        for (var i = 0; i < rec.length; i++) {
            var r = rec[i]
            if (r.title === undefined || r.title === "") continue
            var stub = { "id": tid, "title": r.title,
                         "poster": r.poster !== undefined ? r.poster : "",
                         "year": r.year !== undefined ? r.year : 0,
                         "imdbId": r.imdbId !== undefined ? r.imdbId : "",
                         "type": r.type !== undefined && r.type !== "" ? r.type : "series" }
            // The history keeps no source. An audio id names its own by its prefix, and Main.qml picks
            // the player from it (isAudioEntry): stamped «Umedia», a YouTube Music album opened from
            // «Продолжить» was swapped into the video player as soon as this page adopted it.
            if (!/^(ytm|subsonic|music|podcast|abs)_/.test(tid)) stub["source"] = "Umedia"
            Catalog.rememberTitle(stub)
            return
        }
    }
    // A new `eps` used to rebuild every episode card via Repeater(JS array). Now `epModel` (ListModel) is
    // patched in-place on progress/TMDB updates and only synced while this screen is visible — zero delegate
    // churn on return from PlayerScreen or when TMDB stills land during playback.
    ListModel { id: epModel }
    property bool _epModelDirty: false
    function _syncEpModel(list) {
        var n = list ? list.length : 0
        function rowObj(ep) {
            return {
                epN: ep.n !== undefined ? Number(ep.n) : 0,
                epTitle: ep.title !== undefined ? String(ep.title) : "",
                epDur: ep.dur !== undefined ? String(ep.dur) : "",
                epStill: ep.still !== undefined ? String(ep.still) : "",
                epPoster: ep.poster !== undefined ? String(ep.poster) : "",
                epOverview: String(ep.overview || ep.desc || ""),
                epWatched: ep.watched === true,
                epCurrent: ep.current === true,
                epProgress: ep.progress !== undefined ? Number(ep.progress) : 0,
                epGa: ep.ga !== undefined ? Number(ep.ga) : 120
            }
        }
        var sameOrder = epModel.count === n
        for (var i = 0; sameOrder && i < n; i++) {
            if (epModel.get(i).epN !== Number(list[i].n || 0)) sameOrder = false
        }
        if (sameOrder) {
            var keys = ["epTitle", "epDur", "epStill", "epPoster", "epOverview", "epWatched", "epCurrent", "epProgress", "epGa"]
            for (var j = 0; j < n; j++) {
                var cur = epModel.get(j)
                var nxt = rowObj(list[j])
                for (var k = 0; k < keys.length; k++) {
                    var key = keys[k]
                    if (cur[key] !== nxt[key]) epModel.setProperty(j, key, nxt[key])
                }
            }
            return
        }
        if (epModel.count > n) epModel.remove(n, epModel.count - n)
        for (var m = 0; m < n; m++) {
            var o = rowObj(list[m])
            if (m < epModel.count) epModel.set(m, o)
            else epModel.append(o)
        }
    }
    function _episodeKey() { return tid + "|" + _imdbId + "|" + season }
    function _setEps(list) {
        if (!t.sourceEpisodeOrder && _episodeMetaKey === _episodeKey()) {
            list = list.map(function(ep) {
                var patch = {}
                var still = _episodeStills[ep.n]
                var name = _episodeNames[ep.n]
                if (!ep.still && still) patch.still = still
                if (name && Tmdb.isPlaceholderEpisodeName(ep.title || "")) patch.title = name
                return Object.keys(patch).length ? Object.assign({}, ep, patch) : ep
            })
        }
        if (JSON.stringify(list) !== JSON.stringify(eps)) {
            eps = list
            _epModelDirty = true
        }
        if (title.visible && _epModelDirty) {
            _epModelDirty = false
            _syncEpModel(eps)
        }
    }
    // Coalesced (03.11.2026): opening a title flips `visible` (with the PREVIOUS tid) and then `tid`, which refreshes
    // at once; closing the player flips `visible` and then saves the position (ProgressStore.changed). Each of these
    // refreshed the whole page. Now a re-show or a progress change asks for one deferred refresh, and a tid change
    // in between makes it moot (its own refresh ran).
    property int _tidSeq: 0
    property int _shownSeq: -1
    function _refreshShown() { if (title.visible && title._shownSeq === title._tidSeq) title.refresh() }
    function _askRefresh() { title._shownSeq = title._tidSeq; Qt.callLater(title._refreshShown) }
    function refresh() {
        _histRev = ProgressStore.revisionFor(tid, 50, Settings.profileName)
        _adoptFromHistory()
        // No episode list for a title with no source (an IMDb discovery hit): whatever the catalog
        // would list there is invented, and every row of it would try to play.
        _setEps((isSeries && avail && !_seasonNotFound) ? mergedEpisodes() : [])
        contEp = continueEntry()
        inList = Watchlist.has(tid)
        _wantRefresh()
    }
    // UMP_SEASON is a verification hook (see main.cpp): jump straight to a given season on launch —
    // e.g. one past a title's last real season, to reach the confirmed-404 empty state for a
    // screenshot without scripting click navigation through the season tabs first. Applied before
    // the first _resolveUmedia() so that call already resolves the requested season.
    // _resolveUmedia() used to BLOCK ~2.5s+ in a nested event loop (Catalog.umediaSeries). Calling it
    // inline from onTidChanged meant the freshly-opened page couldn't paint until the resolve finished
    // — so opening a series from SEARCH showed the PREVIOUS/default title (the featured card, an empty
    // «Во все тяжкие») for those seconds, which read as "выдало другой сериал, ещё и пустой". It is
    // asynchronous now; the short deferral stays because it coalesces the burst of tid/season/visible
    // changes a navigation produces into one request.
    // Both timers gate on `visible`: this screen is instantiated at startup even though the user is
    // looking at Home, and these two calls used to block the GUI thread (season tree ~4s, download
    // status ~4s). Both are asynchronous now, but asking for an unseen screen is still wasted work.
    Timer { id: resolveDefer; interval: 250; onTriggered: if (title.visible) title._resolveUmedia() }
    Timer { id: dlDefer; interval: 300; onTriggered: if (title.visible) title.refreshDl() }
    Component.onCompleted: {
        if (typeof initSeason !== "undefined" && initSeason !== "") {
            var s = parseInt(initSeason, 10)
            if (!isNaN(s) && s > 0) season = s
        }
        refresh(); _backfillPoster()
        if (title.visible) { _fetchSeriesInfo(); dlDefer.restart(); resolveDefer.restart() }
    }
    // Opened for real (or re-shown): now do the expensive work.
    onVisibleChanged: if (visible) { DebugRelay.mark("title-open " + tid); _askRefresh(); _backfillPoster(); _fetchSeriesInfo(); Qt.callLater(title._refreshSimilar); dlDefer.restart(); resolveDefer.restart(); if (!avail) Wanted.refresh(); loadKids() }
    // The wish button's state follows the gateway's list; while a download for this title runs, ask
    // every few seconds so its percentage moves on screen.
    Connections { target: Wanted; function onChanged() { title._wantRefresh() } }
    Timer {
        interval: 4000; repeat: true
        running: title.visible && !title.avail
                 && (title.wantState === "starting" || title.wantState === "downloading" || title.wantState === "done")
        onTriggered: Wanted.refresh()
    }
    // Clear eps on every title change so a previous show's episode rows (incl. their TMDB stills)
    // can never linger while the new title's data loads — see the stills-leak fix below.
    onTidChanged: { _tidSeq++; if (visible) DebugRelay.mark("title-open " + tid); menu = ""; pinPad.opened = false; loadKids(); season = 1; dpad.set(0, 0); eps = []; epModel.clear(); _epModelDirty = false; epGrid.contentY = 0; _umSeasons = 0; _seasonNotFound = false; failedSourcePoster = ""; _seriesOverview = ""; _trailerKey = ""; _trailerTitle = ""; _trailerLang = ""; _trailers = []; dlStatus = "none"; _dlLocal = false; refresh(); _backfillPoster(); if (visible) { _fetchSeriesInfo(); Qt.callLater(title._refreshSimilar) } dlDefer.restart(); resolveDefer.restart() }
    // `eps` is computed from `avail` only in refresh()/_applySeries(). Direct mode marks every title
    // without a umedia ref unavailable (a Jellyfin/local series opens with no episodes, rightly); when
    // the PC comes back `avail` turns true, and the list must follow — nothing else recomputes it.
    // Deferred and checked: a title change flips `avail` too, and onTidChanged has refreshed already.
    onAvailChanged: if (visible) Qt.callLater(title._availFlipped)
    function _availFlipped() {
        if (!visible) return
        const want = isSeries && avail
        if (want === (eps.length > 0)) return   // already consistent
        if (want && _seasonNotFound) return     // a confirmed-empty season stays empty
        refresh()
    }
    onSeasonChanged: { _seasonNotFound = false; epGrid.contentY = 0; refresh(); resolveDefer.restart() }
    Connections {
        target: typeof Tmdb !== "undefined" ? Tmdb : null
        function onPosterReady(key, url) { if (key === title.posterKey && url !== "") title._tmdbPoster = url }
        function onSeriesInfoReady(key, info) {
            if (!title.isSeries || key !== title.seriesInfoKey) return
            var prevTrailer = title.hasTrailer
            title._seriesOverview = (info && info.overview !== undefined) ? String(info.overview) : ""
            title._trailerKey = (info && info.trailerKey !== undefined) ? String(info.trailerKey) : ""
            title._trailerTitle = (info && info.trailerTitle !== undefined) ? String(info.trailerTitle) : ""
            title._trailerLang = (info && info.trailerLang !== undefined) ? String(info.trailerLang) : ""
            title._trailers = (info && info.trailers !== undefined && info.trailers.length !== undefined) ? info.trailers : []
            if (!prevTrailer && title.hasTrailer && dpad.r === 0 && dpad.c >= title.trailerCell)
                dpad.set(0, dpad.c + 1)
        }
        function onSeasonStillsReady(titleId, imdbId, s, stills, names) {
            if (title.t.sourceEpisodeOrder) return
            // Provenance-locked: a delivery only applies to the title/imdbId/season it was fetched
            // for. Without the imdbId check, two series with identical placeholder episode numbers
            // (n=1..8) would swap stills on a fast navigation (e.g. Breaking Bad → Supernatural).
            if (titleId !== title.tid || s !== title.season) return
            if (imdbId !== title._imdbId) return
            if (title._episodeMetaKey !== title._episodeKey()) {
                title._episodeMetaKey = title._episodeKey()
                title._episodeStills = {}
                title._episodeNames = {}
            }
            title._episodeStills = Object.assign({}, title._episodeStills, stills)
            title._episodeNames = Object.assign({}, title._episodeNames, names)
            if (title.visible) title._setEps(title.eps)
            else title._epModelDirty = true
        }
    }
    // Only while the page is on screen (perf-audit-2026-11-03 P6), as KidsTitleScreen does: under the
    // player every pause, seek save and episode end rebuilt the whole episode list of a page nobody
    // could see. `visible` follows Main.qml's current screen (`win.screen === "title"`), so it is false
    // under the full-screen player; with the PiP mini-player the page is on screen and keeps updating.
    // Coming back, onVisibleChanged above refreshes it once.
    // And only when the change can show here (04.11.2026): revisionFor moves with this title's entries and with
    // which of them sit in the recent(50) window this page reads. Another title's save — the music player's next
    // track while this page is open — leaves it, and the page, as they were.
    property string _histRev: ""
    Connections {
        target: ProgressStore
        function onChanged() {
            if (title.visible && ProgressStore.revisionFor(title.tid, 50, Settings.profileName) !== title._histRev)
                title._askRefresh()
        }
    }
    // Same reason as in _resolveUmedia(): a season listing that lands asynchronously (asked for by
    // Home or the player) can turn a guessed «Продолжить» into a confirmed one — or into "finished".
    Connections {
        target: Catalog
        function onSeriesReady(id, season, seasons, notFound) {
            if (id !== title.tid) return
            if (seasons > 0) title._umSeasons = seasons
            if (season === title.season) {
                if (title.visible) title._applySeries(seasons, notFound)
                else { title._seasonNotFound = notFound === true; title._epModelDirty = true }
            } else if (title.visible) {
                title.contEp = title.continueEntry()
            }
        }
        // Only the answer for what this page shows now (title AND the episode the button acts on).
        function onDownloadStatusReady(id, s, e, status) {
            if (id !== title.tid || s !== title.dlS || e !== title.dlE || title._dlLocal) return
            title.dlStatus = status
        }
    }
    Connections { target: Watchlist; function onChanged() { title.inList = Watchlist.has(title.tid) } }
    // Direct mode switching on (or off) changes who answers the listing request. The one fired when the
    // page opened went to a gateway that was already gone — it times out and nobody asks again, so the
    // page stayed without episodes for good (the probe needs ~5 s to declare the PC off; the page asks
    // after 250 ms). Ask again through whichever path is live now.
    Connections {
        target: UmediaDirect
        function onActiveChanged() { if (title.visible) resolveDefer.restart() }
    }

    function epRowLens() {
        var a = []
        for (var i = 0; i < eps.length; i += 2) a.push(Math.min(2, eps.length - i))
        return a
    }
    function rowLens() {
        // Row 0 cells: available = play / from-start / download / watchlist (4); unavailable = «В желаемое»
        // + watchlist (2), so D-pad focus never lands on a dead "Недоступно" play button.
        var top = (avail ? (canDl ? 4 : 3) : 2) + (hasTrailer ? 1 : 0) + (kidsShown ? 1 : 0)
        // An unplayable series shows no season tabs or episodes (see refresh()), so no rows for them.
        if (isSeries && !avail)
            return [top, 2]
        if (isSeries)
            return [top, 2, seasonCount].concat(epRowLens())
        const choices = films.available ? 3 : 2
        return similarList.length > 0 ? [top, choices, similarList.length] : [top, choices]
    }
    function menuItems() {
        if (menu === "source") {
            if (multiSource) {
                var arr = [{ id: "", name: "Авто (лучший)", sub: srcLabel(offers[0].source) }]
                for (var i = 0; i < offers.length; i++)
                    arr.push({ id: offers[i].source, name: srcLabel(offers[i].source),
                               sub: (offers[i].quality !== undefined && offers[i].quality !== "") ? offers[i].quality : "" })
                return arr
            }
            return Catalog.sources().map(function (s) { return { id: s, name: s, sub: s === title.t.source ? "рекомендуется" : "" } })
        }
        return Catalog.dubs().map(function (d) { return { id: d.name, name: d.name, sub: d.source, other: d.id !== "umedia" } })
    }
    function openMenu(which) {
        var items, cur
        if (which === "source") {
            if (multiSource) { items = menuItems().map(function (m) { return m.id }); cur = chosenSrc }
            else { items = Catalog.sources().map(function (s) { return s }); cur = source }
        } else { items = Catalog.dubs().map(function (d) { return d.name }); cur = dub }
        menuIdx = Math.max(0, items.indexOf(cur))
        menu = which
    }
    function selectMenu(id) {
        if (menu === "source") { if (multiSource) { Settings.setShowSource(tid,id); chosenSrc=Qt.binding(function(){return Settings.sourceFor(tid,offers,"")}) } else source = id }
        else { dub = id; Settings.setShowAudio(tid,id) }
        menu = ""
    }

    function isFoc(r, c) { return menu === "" && dpad.r === r && dpad.c === c }

    function activate(r, c) {
        if (r === 0) {
            if (!avail) {
                if (c === 0) pressWant()
                else if (c === trailerCell && hasTrailer) watchTrailer()
                else Watchlist.toggle(tid, Catalog.title(tid))
                return
            }   // no source: wish / trailer / list
            if (c === 0) {
                // Diagnostics for «a history series opened as a film» (s0e0 → 404 after a voice
                // «включи …», 15.10.2026): what the page believed when the main button was pressed.
                DebugRelay.log("title play: tid=" + tid + " title=" + (t.title !== undefined ? t.title : "<none>")
                               + " type=" + (t.type !== undefined ? t.type : "<none>") + " isSeries=" + isSeries
                               + " cont=s" + contEp.s + "e" + contEp.e)
                openPlayer(playArgs(isSeries ? { id: tid, s: contEp.s, e: contEp.e } : { id: tid }))
            }
            else if (c === 1) openPlayer(playArgs(fromStartArgs()))
            else if (c === 2 && canDl) doDownload()
            else if (c === trailerCell && hasTrailer) watchTrailer()
            else if (c === listCell) Watchlist.toggle(tid, Catalog.title(tid))
            else if (c === kidsCell && kidsShown) toggleKids()
        } else if (r === 1) {
            if (c === 2) { playlist.open(); return }
            if (c === 0) menu === "source" ? menu = "" : openMenu("source")
            else menu === "dub" ? menu = "" : openMenu("dub")
        } else if (r === 2 && isSeries) {
            if (!avail) return
            season = c + 1
        } else if (r === 2 && !isSeries) {
            if (similarList[c]) openTitle(similarList[c].id)
        } else {
            if (!avail) return        // never start playback of a title with no source
            var idx = (r - 3) * 2 + c
            if (eps[idx]) pickEpisode(eps[idx])
        }
    }

    Dpad {
        id: dpad
        rowsFn: title.rowLens
        active: title.menu === ""
        onRChanged: epGrid.ensureFocusedRow()
        onActivated: (r, c) => title.activate(r, c)
        onBack: title.menu !== "" ? title.menu = "" : title.back()
    }
    // Phone web-remote D-pad (#38): mirror the key handler (incl. the open-menu mode) so a casted title
    // page is navigable from the phone the same way the keyboard drives it.
    function remoteKey(dir) {
        var m = { up: Qt.Key_Up, down: Qt.Key_Down, left: Qt.Key_Left,
                  right: Qt.Key_Right, ok: Qt.Key_Return, back: Qt.Key_Escape }
        var k = m[dir]; if (k === undefined) return
        if (playlist.visible) { playlist.handle(k); return }
        if (pinPad.handleKey({ key: k, isAutoRepeat: false })) return
        if (title.menu !== "") {
            var items = title.menuItems()
            if (k === Qt.Key_Down) title.menuIdx = Math.min(items.length - 1, title.menuIdx + 1)
            else if (k === Qt.Key_Up) title.menuIdx = Math.max(0, title.menuIdx - 1)
            else if (k === Qt.Key_Return) { if (items[title.menuIdx]) title.selectMenu(items[title.menuIdx].id) }
            else if (k === Qt.Key_Escape) title.menu = ""
            return
        }
        dpad.handle(k)
    }
    Keys.onPressed: (e) => {
        if (playlist.visible) { playlist.handle(e.key); e.accepted = true; return }
        if (pinPad.handleKey(e)) { e.accepted = true; return }
        if (title.menu !== "") {
            var items = title.menuItems()
            if (e.key === Qt.Key_Down) { title.menuIdx = Math.min(items.length - 1, title.menuIdx + 1); e.accepted = true }
            else if (e.key === Qt.Key_Up) { title.menuIdx = Math.max(0, title.menuIdx - 1); e.accepted = true }
            else if (e.key === Qt.Key_Return || e.key === Qt.Key_Enter || e.key === Qt.Key_Select) { if (items[title.menuIdx]) title.selectMenu(items[title.menuIdx].id); e.accepted = true }
            else if (e.key === Qt.Key_Escape || e.key === Qt.Key_Backspace || e.key === Qt.Key_Back) { title.menu = ""; e.accepted = true }
            return
        }
        if (dpad.handle(e.key)) e.accepted = true
    }

    Rectangle { anchors.fill: parent; color: Theme.bgBase }

    // ---- backdrop ----
    Item {
        anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top
        height: 700
        // maxDecodeWidth: a portrait poster sliced to a 1920×700 strip, under a dark overlay (ArtRect).
        ArtRect {
            anchors.fill: parent; maxDecodeWidth: 960; c0: title.tG0; c1: title.tG1
            angle: title.tGa - 20; grain: 0.07; vignette: 0.32
            posterUrl: title.displayPoster
            onLoadFailed: title._sourcePosterFailed()
        }
        Rectangle {
            anchors.fill: parent
            gradient: Gradient {
                orientation: Gradient.Horizontal
                GradientStop { position: 0.0; color: Qt.rgba(0.035, 0.039, 0.063, 0.94) }
                GradientStop { position: 0.42; color: Qt.rgba(0.035, 0.039, 0.063, 0.55) }
                GradientStop { position: 1.0; color: Qt.rgba(0.035, 0.039, 0.063, 0.2) }
            }
        }
        Rectangle {
            anchors.fill: parent
            gradient: Gradient {
                GradientStop { position: 0.0; color: Qt.rgba(0.035, 0.039, 0.063, 0.35) }
                GradientStop { position: 0.28; color: "transparent" }
                GradientStop { position: 0.82; color: Qt.rgba(0.035, 0.039, 0.063, 0.85) }
                GradientStop { position: 1.0; color: Theme.bgBase }
            }
        }
    }

    // ---- back button ----
    Rectangle {
        x: 56; y: 34; z: 10
        height: 52; width: backRow.implicitWidth + 38; radius: 999
        color: Qt.rgba(0.03, 0.035, 0.055, 0.55)
        border.color: Qt.rgba(1, 1, 1, 0.12)
        Row {
            id: backRow
            anchors.centerIn: parent; spacing: 10
            Glyph { name: "arrowLeft"; size: 22; color: Theme.text1; anchors.verticalCenter: parent.verticalCenter }
            Text { text: "Назад"; color: Theme.text1; font.family: Theme.font; font.weight: 700; font.pixelSize: 17; anchors.verticalCenter: parent.verticalCenter }
        }
        MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: title.back() }
    }

    // dim layer to close an open menu by clicking outside
    MouseArea {
        anchors.fill: parent
        visible: title.menu !== ""
        onClicked: title.menu = ""
        z: 25
    }

    // ---- content ----
    Item {
        anchors.fill: parent
        anchors.topMargin: 150
        anchors.leftMargin: 64
        anchors.rightMargin: 64

        Row {
            id: headRow
            spacing: 44
            width: parent.width

            // poster
            Rectangle {
                width: 252; height: 378; radius: 18; clip: true
                border.color: Qt.rgba(1, 1, 1, 0.08)
                ArtRect {
                    anchors.fill: parent; c0: title.tG0; c1: title.tG1; angle: title.tGa
                    posterUrl: title.displayPoster
                    onLoadFailed: title._sourcePosterFailed()
                }
                Rectangle {
                    anchors.fill: parent
                    gradient: Gradient {
                        GradientStop { position: 0.55; color: "transparent" }
                        GradientStop { position: 1.0; color: Qt.rgba(0, 0, 0, 0.6) }
                    }
                }
                Text {
                    anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
                    anchors.margins: 16
                    text: title.tName; color: "#fff"; font.family: Theme.font; font.weight: 800; font.pixelSize: 24
                    wrapMode: Text.WordWrap
                }
            }

            // info
            Column {
                width: parent.width - 252 - 44
                spacing: 16

                Text {
                    width: parent.width
                    text: title.tName; color: "#f6f8fc"
                    font.family: Theme.font; font.weight: 800; font.pixelSize: 60; font.letterSpacing: -1.5
                    wrapMode: Text.WordWrap
                }

                Row {
                    spacing: 22
                    RatingPill { kind: "tmdb"; value: title.t.tmdb !== undefined ? title.t.tmdb : 0; anchors.verticalCenter: parent.verticalCenter }
                    RatingPill { kind: "imdb"; value: title.t.imdb !== undefined ? title.t.imdb : 0; votes: title.t.imdbVotes !== undefined ? title.t.imdbVotes : 0; anchors.verticalCenter: parent.verticalCenter }
                    Rectangle { visible: (title.t.tmdb > 0) || (title.t.imdb > 0); width: 1; height: 20; color: Qt.rgba(1, 1, 1, 0.18); anchors.verticalCenter: parent.verticalCenter }
                    Text { text: title.tYear; color: "#d3d8e2"; font.family: Theme.font; font.weight: 600; font.pixelSize: 17; anchors.verticalCenter: parent.verticalCenter }
                    Rectangle {
                        // No empty frame when the age rating is unknown (a show the page learned from
                        // the watch history, a search hit) — an empty box reads as a rendering glitch.
                        visible: title.tAge !== ""
                        height: 26; width: ageT.implicitWidth + 18; radius: 6; color: "transparent"
                        border.color: Qt.rgba(1, 1, 1, 0.22); anchors.verticalCenter: parent.verticalCenter
                        Text { id: ageT; anchors.centerIn: parent; text: title.tAge; color: Theme.text2; font.family: Theme.font; font.weight: 700; font.pixelSize: 14 }
                    }
                    Text { text: title.tRuntime; color: "#d3d8e2"; font.family: Theme.font; font.weight: 600; font.pixelSize: 17; anchors.verticalCenter: parent.verticalCenter }
                    Text { text: title.t.genres ? title.t.genres.join(" · ") : ""; color: Theme.text2; font.family: Theme.font; font.weight: 500; font.pixelSize: 17; anchors.verticalCenter: parent.verticalCenter }
                }

                Text {
                    visible: title.displayDesc !== ""
                    width: Math.min(820, parent.width)
                    text: title.displayDesc; color: Theme.text2
                    font.family: Theme.font; font.weight: 500; font.pixelSize: 19; lineHeight: 1.38
                    wrapMode: Text.WordWrap
                    maximumLineCount: 4
                    elide: Text.ElideRight
                }

                Row {
                    spacing: 16
                    // Playable: two play buttons (cells 0,1). Unavailable: hidden, replaced by a clear
                    // non-focusable "Нет источника" chip so D-pad focus never lands on a dead control.
                    Btn {
                        visible: title.avail
                        variant: "primary"; icon: "play"
                        text: (title.isSeries && title.contEp.resume) ? ("Продолжить S" + title.contEp.s + ":E" + title.contEp.e) : "Смотреть"
                        focused: title.isFoc(0, 0)
                        onHoverEntered: dpad.set(0, 0)
                        onClicked: { dpad.set(0, 0); title.openPlayer(title.playArgs(title.isSeries ? { id: title.tid, s: title.contEp.s, e: title.contEp.e } : { id: title.tid })) }
                    }
                    Btn {
                        visible: title.avail
                        variant: "secondary"; icon: "rotateCcw"; text: "Смотреть с начала"
                        focused: title.isFoc(0, 1)
                        onHoverEntered: dpad.set(0, 1)
                        onClicked: { dpad.set(0, 1); title.openPlayer(title.playArgs(title.fromStartArgs())) }
                    }
                    Rectangle {
                        visible: !title.avail
                        height: 52; radius: 12; width: naT.implicitWidth + 40
                        color: Qt.rgba(1, 1, 1, 0.05); border.color: Qt.rgba(1, 1, 1, 0.14)
                        anchors.verticalCenter: parent.verticalCenter
                        Text {
                            id: naT; anchors.centerIn: parent; text: "Пока нет источника"
                            color: Theme.text2; font.family: Theme.font; font.weight: 700; font.pixelSize: 16
                        }
                    }
                    Btn {
                        visible: title.canDl
                        variant: "ghost"
                        icon: title.dlStatus === "done" ? "check" : (title.dlStatus === "downloading" ? "clock" : "download")
                        text: title.dlStatus === "done" ? "Скачано" : (title.dlStatus === "downloading" ? "Загрузка…" : "Скачать")
                        focused: title.isFoc(0, 2)
                        onHoverEntered: dpad.set(0, 2)
                        onClicked: { dpad.set(0, 2); title.doDownload() }
                    }
                    Btn {
                        visible: !title.avail
                        variant: title.wantState === "" ? "primary" : "secondary"
                        icon: title.wantIcon
                        text: title.wantLabel
                        focused: title.isFoc(0, 0)
                        onHoverEntered: dpad.set(0, 0)
                        onClicked: { dpad.set(0, 0); title.pressWant() }
                    }
                    Btn {
                        visible: title.hasTrailer
                        variant: (title.avail && !title.contEp.resume) ? "secondary" : "ghost"
                        icon: "video"
                        text: "Трейлер"
                        focused: title.isFoc(0, title.trailerCell)
                        onHoverEntered: dpad.set(0, title.trailerCell)
                        onClicked: { dpad.set(0, title.trailerCell); title.watchTrailer() }
                    }
                    Btn {
                        variant: "ghost"
                        icon: title.inList ? "check" : "listPlus"
                        text: title.inList ? "В списке" : "В список"
                        focused: title.isFoc(0, title.listCell)
                        onHoverEntered: dpad.set(0, title.listCell)
                        onClicked: { dpad.set(0, title.listCell); Watchlist.toggle(title.tid, Catalog.title(title.tid)) }
                    }
                    Btn {
                        visible: title.kidsShown
                        variant: "ghost"
                        icon: title.kidsSees ? "check" : "baby"
                        text: title.kidsSees ? "Можно детям" : "Разрешить детям"
                        focused: title.isFoc(0, title.kidsCell)
                        onHoverEntered: dpad.set(0, title.kidsCell)
                        onClicked: { dpad.set(0, title.kidsCell); title.toggleKids() }
                    }
                }

                // What «Желаемое» means for THIS title right now (no source / on the list / downloading…).
                Text {
                    visible: !title.avail
                    width: Math.min(760, parent.width)
                    text: title.wantHint
                    color: title.wantState === "error" ? Theme.error : Theme.text3
                    font.family: Theme.font; font.weight: 500; font.pixelSize: 16; lineHeight: 1.3
                    wrapMode: Text.WordWrap
                }

                // source / dub chips
                Item {
                    width: parent.width
                    height: 56
                    Row {
                        id: chipsRow
                        spacing: 14
                        SelectChip {
                            id: srcChip
                            // For a merged card this picks which source streams (Jellyfin/Emby/Plex/…); the
                            // multi-source count is shown so the choice reads as meaningful, not decorative.
                            label: title.multiSource ? ("Источник · " + title.offers.length) : "Источник видео"
                            value: title.multiSource ? title.source : title.srcLabel(title.source); icon: "plug"
                            focused: title.isFoc(1, 0)
                            onHoverEntered: dpad.set(1, 0)
                            onClicked: { dpad.set(1, 0); title.menu === "source" ? title.menu = "" : title.openMenu("source") }
                        }
                        SelectChip {
                            id: dubChip
                            label: "Озвучка"; value: title.dub === "local" ? "из файла" : title.dub; icon: "audioLines"; accentValue: true
                            focused: title.isFoc(1, 1)
                            onHoverEntered: dpad.set(1, 1)
                            onClicked: { dpad.set(1, 1); title.menu === "dub" ? title.menu = "" : title.openMenu("dub") }
                        }
                        SelectChip {
                            visible: films.available
                            label: "Коллекция"
                            value: "Все фильмы  ·  " + films.parts.length
                            icon: "listPlus"; accentValue: true
                            focused: title.isFoc(1, 2)
                            onHoverEntered: dpad.set(1, 2)
                            onClicked: { dpad.set(1, 2); playlist.open() }
                        }
                        Row {
                            anchors.verticalCenter: parent.verticalCenter
                            spacing: 8
                            // Multi-source: explain the source picker. Single-source (legacy): the dub note.
                            Rectangle { width: 7; height: 7; radius: 4; color: Theme.accent; anchors.verticalCenter: parent.verticalCenter }
                            Text {
                                width: 220
                                text: title.multiSource
                                      ? "Этот фильм есть в нескольких источниках — выберите, откуда смотреть"
                                      : "Звук берётся из другого источника, чем видео"
                                color: Theme.text3; font.family: Theme.font; font.weight: 500; font.pixelSize: 14
                                wrapMode: Text.WordWrap; anchors.verticalCenter: parent.verticalCenter
                            }
                        }
                    }

                    // dropdown menu
                    Menu {
                        visible: title.menu !== ""
                        z: 40
                        y: 56 + 12
                        x: title.menu === "source" ? 0 : 268
                        width: title.menu === "source" ? 300 : 340
                        items: title.menuItems()
                        value: title.menu === "source" ? (title.multiSource ? title.chosenSrc : title.source) : title.dub
                        hoverIdx: title.menuIdx
                        note: title.menu === "source"
                              ? (title.multiSource ? "Откуда брать видеопоток (прогресс общий)" : "Откуда брать видеопоток")
                              : "Аудио может быть из другого источника"
                        onSelected: (id) => title.selectMenu(id)
                    }
                }
            }
        }

        // ---- similar titles (movies only) ----
        Column {
            anchors.left: parent.left; anchors.right: parent.right
            anchors.top: headRow.bottom; anchors.topMargin: 40
            visible: !title.isSeries && title.similarList.length > 0
            spacing: 18
            Text { text: "Похожее"; color: "#f2f4f9"; font.family: Theme.font; font.weight: 800; font.pixelSize: 26 }
            Row {
                spacing: 22
                Repeater {
                    model: title.isSeries ? [] : title.similarList
                    delegate: Poster {
                        required property var modelData
                        required property int index
                        t: modelData
                        w: 196
                        focused: title.isFoc(2, index)
                        onHoverEntered: dpad.set(2, index)
                        onClicked: { dpad.set(2, index); title.openTitle(modelData.id) }
                    }
                }
            }
        }

        // ---- episodes ----
        Item {
            anchors.left: parent.left; anchors.right: parent.right
            anchors.top: headRow.bottom; anchors.topMargin: 40
            anchors.bottom: parent.bottom
            visible: title.isSeries && title.avail

            Row {
                id: seasonTabs
                spacing: 12
                width: parent.width
                Text { id: seriesLbl; text: "Серии"; color: "#f2f4f9"; font.family: Theme.font; font.weight: 800; font.pixelSize: 26; anchors.verticalCenter: parent.verticalCenter; rightPadding: 10 }
                // Horizontally scrollable so a long-running show (e.g. Supernatural's 15 seasons) isn't
                // capped — drag or wheel through the season chips. The selected chip auto-scrolls in.
                Flickable {
                    id: seasonFlick
                    width: parent.width - seriesLbl.width - seasonTabs.spacing
                    height: 52
                    anchors.verticalCenter: parent.verticalCenter
                    contentWidth: seasonChips.width
                    clip: true
                    flickableDirection: Flickable.HorizontalFlick
                    boundsBehavior: Flickable.StopAtBounds
                    // Keep the active season visible when it changes via keyboard/episode navigation.
                    function ensureVisible(itemX, itemW) {
                        if (itemX < contentX) contentX = Math.max(0, itemX - 24)
                        else if (itemX + itemW > contentX + width) contentX = Math.min(Math.max(0, contentWidth - width), itemX + itemW - width + 24)
                    }
                    Row {
                        id: seasonChips
                        height: parent.height
                        spacing: 12
                        Repeater {
                            model: title.seasonCount
                            delegate: Rectangle {
                                id: chip
                                required property int index
                                readonly property int s: index + 1
                                readonly property bool sel: title.season === s
                                anchors.verticalCenter: parent.verticalCenter
                                height: 44; width: seasonLbl.implicitWidth + 40; radius: 11
                                color: sel ? Theme.accent : Qt.rgba(1, 1, 1, 0.06)
                                border.color: sel ? Theme.accent : (title.isFoc(2, index) ? Theme.accent : Qt.rgba(1, 1, 1, 0.1))
                                border.width: title.isFoc(2, index) ? 2 : 1
                                scale: Settings.reduceMotion ? 1 : title.isFoc(2, index) ? 1.06 : 1.0
                                Behavior on scale { NumberAnimation { duration: Theme.motionMs(160); easing.type: Easing.OutCubic } }
                                onSelChanged: if (sel) seasonFlick.ensureVisible(x, width)
                                Component.onCompleted: if (sel) seasonFlick.ensureVisible(x, width)
                                Text { id: seasonLbl; anchors.centerIn: parent; text: "Сезон " + s; color: sel ? Theme.accentInk : Theme.text2; font.family: Theme.font; font.weight: 700; font.pixelSize: 16 }
                                MouseArea { anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onEntered: dpad.set(2, index); onClicked: { title.season = s; dpad.set(2, index) } }
                            }
                        }
                    }
                }
            }

            GridView {
                id: epGrid
                anchors.top: seasonTabs.bottom; anchors.topMargin: 18
                anchors.left: parent.left; anchors.right: parent.right; anchors.rightMargin: -36
                anchors.bottom: parent.bottom
                clip: true
                flickableDirection: Flickable.VerticalFlick
                boundsBehavior: Flickable.StopAtBounds
                bottomMargin: 24
                // Virtualized 2-column grid: width includes the trailing 36px column gutter so floor(width/cellWidth) == 2
                // exactly, while each card draws at cellWidth - 36 (pixel-identical to the old Grid with columnSpacing: 36).
                cellWidth: Math.max(100, Math.floor(width / 2))
                cellHeight: 151
                cacheBuffer: 320
                Accessible.ignored: !title.visible
                model: epModel
                // Keep the focused episode in view when navigating by keyboard (works even before its delegate builds).
                function ensureVisible(itemY, itemH) {
                    if (itemY < contentY) contentY = Math.max(0, itemY - 16)
                    else if (itemY + itemH > contentY + height) contentY = Math.min(Math.max(0, contentHeight - height), itemY + itemH - height + 16)
                }
                function ensureFocusedRow() {
                    if (dpad.r >= 3 && title.isSeries && title.avail) ensureVisible((dpad.r - 3) * cellHeight, 145)
                }
                delegate: Item {
                    id: ep
                    required property int index
                    required property int epN
                    required property string epTitle
                    required property string epDur
                    required property string epStill
                    required property string epPoster
                    required property string epOverview
                    required property bool epWatched
                    required property bool epCurrent
                    required property real epProgress
                    required property real epGa
                    width: epGrid.cellWidth
                    height: epGrid.cellHeight
                    readonly property bool foc: title.isFoc(3 + Math.floor(index / 2), index % 2)
                    readonly property bool concealed: title.hiddenEpisode({ n: epN, watched: epWatched, progress: epProgress })
                    Accessible.ignored: !title.visible
                    Accessible.role: title.visible ? Accessible.Button : Accessible.NoRole
                    Accessible.name: "Сезон " + title.season + ", серия " + epN + ". " + (concealed ? "Показать подробности" : epTitle)
                    Accessible.focusable: title.visible && title.avail
                    Accessible.focused: ep.foc
                    Accessible.onPressAction: if (title.avail && index >= 0 && index < title.eps.length) title.pickEpisode(title.eps[index])
                    onFocChanged: if (foc) epGrid.ensureVisible(y, 145)

                    Item {
                        width: Math.max(0, epGrid.cellWidth - 36)
                        height: 145
                        scale: Settings.reduceMotion ? 1 : ep.foc ? 1.02 : 1.0
                        Behavior on scale { NumberAnimation { duration: Theme.motionMs(160); easing.type: Easing.OutCubic } }

                        Rectangle {
                            anchors.fill: parent
                            radius: 16
                            color: ep.foc ? Theme.alpha(Theme.accent, 0.08) : (ep.epCurrent ? Qt.rgba(1, 1, 1, 0.04) : "transparent")
                            border.color: ep.foc ? Theme.accent : "transparent"
                            border.width: ep.foc ? 2 : 0
                        }
                        Row {
                            anchors.fill: parent; anchors.margins: 14
                            spacing: 22
                            Rectangle {
                                width: 208; height: 117; radius: 11; clip: true
                                anchors.verticalCenter: parent.verticalCenter
                                ArtRect {
                                    anchors.fill: parent; c0: title.tG0; c1: title.tG1
                                    angle: ep.epGa
                                    posterUrl: ep.concealed ? "" : ep.epStill
                                    fallbackUrls: ep.concealed ? [] : [ep.epPoster, title.displayPoster]
                                }
                                Rectangle { anchors.fill: parent; color: Qt.rgba(0, 0, 0, 0.25) }
                                Rectangle {
                                    anchors.centerIn: parent; width: 46; height: 46; radius: 23
                                    color: Qt.rgba(0.03, 0.035, 0.055, 0.5)
                                    Glyph { name: "play"; size: 20; color: "#fff"; anchors.centerIn: parent }
                                }
                                Rectangle {
                                    visible: ep.epWatched
                                    anchors.right: parent.right; anchors.top: parent.top; anchors.margins: 8
                                    width: 24; height: 24; radius: 12; color: Qt.rgba(0.03, 0.035, 0.055, 0.7)
                                    Glyph { name: "check"; size: 15; color: Theme.accent; anchors.centerIn: parent }
                                }
                                ProgressBar {
                                    visible: ep.epCurrent
                                    anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom; anchors.margins: 8
                                    barHeight: 4; value: ep.epProgress
                                }
                            }
                            Column {
                                anchors.verticalCenter: parent.verticalCenter
                                width: parent.width - 208 - 22
                                spacing: 5
                                Row {
                                    spacing: 12
                                    Text { text: ("0" + ep.epN).slice(-2); color: ep.foc ? Theme.accent : Theme.text3; font.family: Theme.font; font.weight: 800; font.pixelSize: 22 }
                                    Text { text: ep.concealed ? "Серия " + ep.epN + " · ОК для подробностей" : ep.epTitle; color: Theme.text1; font.family: Theme.font; font.weight: 700; font.pixelSize: 20; elide: Text.ElideRight; width: parent.parent.width - 50 }
                                }
                                Row {
                                    spacing: 12
                                    Glyph { name: "clock"; size: 15; color: Theme.text3; anchors.verticalCenter: parent.verticalCenter }
                                    Text { text: ep.epDur; color: Theme.text3; font.family: Theme.font; font.weight: 500; font.pixelSize: 15; anchors.verticalCenter: parent.verticalCenter }
                                    Text { visible: ep.epWatched; text: "· Просмотрено"; color: Theme.text4; font.family: Theme.font; font.pixelSize: 15; anchors.verticalCenter: parent.verticalCenter }
                                    Text { visible: ep.epCurrent; text: "· Продолжить"; color: Theme.accent; font.family: Theme.font; font.weight: 700; font.pixelSize: 15; anchors.verticalCenter: parent.verticalCenter }
                                }
                                Text {
                                    visible: !ep.concealed && text !== ""
                                    width: parent.width; maximumLineCount: 1; elide: Text.ElideRight
                                    text: ep.concealed ? "" : ep.epOverview
                                    color: Theme.text3; font.pixelSize: 13
                                }
                            }
                        }
                        MouseArea {
                            anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                            onEntered: dpad.set(3 + Math.floor(ep.index / 2), ep.index % 2)
                            onClicked: {
                                dpad.set(3 + Math.floor(ep.index / 2), ep.index % 2)
                                if (title.avail && ep.index >= 0 && ep.index < title.eps.length) title.pickEpisode(title.eps[ep.index])
                            }
                        }
                    }
                }
                // Confirmed 404 for this season (gateway says it doesn't exist) — say so plainly
                // instead of leaving a blank grid, which reads as broken rather than "no data here".
                Text {
                    visible: title.eps.length === 0 && title._seasonNotFound
                    anchors.horizontalCenter: parent.horizontalCenter
                    anchors.top: parent.top; anchors.topMargin: 40
                    text: "Для этого сезона нет серий"
                    color: Theme.text3; font.family: Theme.font; font.weight: 600; font.pixelSize: 17
                }
            }
        }
    }

    MoviePlaylist { id: playlist; anchors.fill: parent; z: 400; movies: films }

    // «Разрешить детям» / «Скрыть от детей»: the kids PIN.
    PinPad { id: pinPad; anchors.fill: parent; z: 500 }
}
