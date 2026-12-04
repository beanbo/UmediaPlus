import QtQuick
import App

Item {
    id: home
    focus: true

    signal openTitle(string id)
    signal openPlayer(var entry)
    signal openSearch()
    // Desktop type-to-search: a printable key on Home opens search with that text already typed.
    signal openSearchWith(string text)
    signal openSettings()
    // A YouTube card from the «YouTube» tab (a video, a channel, a playlist): Main.qml opens its page.
    signal openYouTube(var item)
    // …or plays a video straight away («Смотреть» in the long-OK menu): Back from the player returns to Home.
    // «Желаемое» (WantedScreen) with this title in focus.
    signal openWanted(string id)
    signal openKidsSettings()   // «Настройки детского режима» (KidsSettingsScreen), from «Кто смотрит»

    // «Музыка» and «Приложения» (2026-10, the launcher): appended after «Моё». Everything right of
    // the tabs — the OTA pill, search, the gear — is indexed from navKeys.length, not from fixed
    // numbers, so adding a tab moves them together.
    // Kids mode (docs/27-kids-mode.md) keeps the three catalog tabs only — the gateway shuts a kids
    // profile out of YouTube, music, «Желаемое» and the rest anyway, and «Приложения» would open the
    // TV's other apps. No gear either: Settings is the grown-ups'.
    readonly property bool kids: KidsMode.active
    readonly property var navKeys: kids ? ["home", "movies", "series"]
                                        : ["home", "movies", "series", "my", "music", "youtube", "apps"]
    readonly property var navLabels: kids ? ["Главная", "Фильмы", "Сериалы"]
                                          : ["Главная", "Фильмы", "Сериалы", "Моё", "Музыка", "YouTube", "Приложения"]
    property string section: "home"

    // Debug builds on Android: an OTA-update pill right of "Моё" (downloads the fresh APK from the
    // gateway, opens the installer). When present it takes nav index 4 and shifts search/gear/avatar.
    //
    // Shown only when there is something to install. It used to sit here permanently, which meant the
    // only way to learn whether a new build existed was to press it and sit through a download that
    // usually ended in «Уже последняя версия». Updater checks the public release quietly at startup, and
    // this row appears when the answer is yes. `busy` keeps it on screen for the duration of the
    // download — the pill's own label is the progress line, and losing it mid-download would also
    // shift searchIdx/gearIdx under the user's focus. Settings keeps its update row unconditionally:
    // that is where you go to ask the question on purpose.
    readonly property bool updaterOn: Updater.available && !kids
                                      && (Updater.updateAvailable || Updater.busy)
    readonly property int searchIdx: navKeys.length + (updaterOn ? 1 : 0)
    readonly property bool gearOn: !kids
    readonly property int gearIdx: gearOn ? searchIdx + 1 : -1
    // The profile button, last in the top bar: «Кто смотрит» for a grown-up, «Взрослым» (PIN) in kids mode.
    readonly property int profileIdx: searchIdx + (gearOn ? 2 : 1)
    // «Приложения»: a grid of tiles, appCols to a row; D-pad rows 1.. are the grid's rows.
    readonly property int appCols: 6
    readonly property int appRowCount: Math.ceil(Launcher.apps.length / appCols)
    function appAt(row, col) { return Launcher.apps[row * appCols + col] }

    // Hero banner OFF by request (2026-08-02): the huge featured card above «Продолжить просмотр»
    // wasn't earning its screen space. All hero plumbing stays behind this switch — flip to true to
    // bring it back; the Dpad skips its (then-empty) row automatically via nextRow().
    readonly property bool showHero: false
    readonly property var featured: Catalog.title(Catalog.featuredId())
    readonly property bool hasFeatured: featured && featured.id !== undefined
    readonly property bool featuredPlayable: hasFeatured && featured.available !== false
    // #3 "new season" hero: for a SERIES featured, pull the latest-season air date + a 16:9 backdrop from
    // TMDB. "НОВЫЙ СЕЗОН" shows only when that season aired within ~1 month; the wide banner uses the
    // landscape backdrop when found (else the poster). Degrades to a plain "СЕРИАЛ"/"ФИЛЬМ" eyebrow.
    property var _newSeason: ({})
    readonly property string _heroLandscape: (_newSeason.landscapeUrl !== undefined && _newSeason.landscapeUrl !== "") ? _newSeason.landscapeUrl : ""
    readonly property bool _isNewSeason: _newSeason.isRecent === true && _heroLandscape !== ""
    function _checkNewSeason() {
        _newSeason = ({})
        if (!showHero) return                       // hero hidden → its backdrop fetch is dead weight
        if (!hasFeatured || featured.type !== "series") return
        if (typeof Tmdb === "undefined" || !Tmdb.enabled) return
        Tmdb.fetchLatestSeason(featured.id, featured.title || "", featured.year || 0, featured.imdbId || "")
    }
    onFeaturedChanged: _checkNewSeason()
    Connections {
        target: typeof Tmdb !== "undefined" ? Tmdb : null
        function onLatestSeasonReady(key, info) { if (home.hasFeatured && key === home.featured.id) home._newSeason = info }
    }
    property var continueCandidates: buildContinue()
    readonly property var continueList: continueCandidates.slice(0, 12)
    readonly property var homeContinueList: continueCandidates.filter(function (card) {
        return !home._isYouTubeVideo(card.id)
    }).slice(0, 12)
    readonly property var visibleContinueList: section === "home" ? homeContinueList : continueList
    // «Продолжить» on screen goes through a diffing model (03.11.2026): continueList is rebuilt wholesale on every
    // catalog revision, progress save and season listing, and as a JS-array model each new array made the strip
    // destroy and re-create all its cards — new texts, new images — which on the way back from the player or the
    // video screensaver the render thread then had to lay out and upload while the GUI thread waited for it
    // (glyph nodes created in sync: 497 ms of «saver closed → Home» on the emulator). An identical row is now
    // not even reassigned (_setContinue), and a changed one updates only the cards that changed (ShelfModel:
    // key = the title, sig = what the card shows).
    ShelfModel { id: continueModel }
    ShelfModel { id: homeResumeModel }
    property string _continueSig: ""
    function _cardSigOf(c) {
        return [c.id, c.s, c.e, c.next, c.ep, c.progress, c.left, c.title, c.poster, c.still, c.year, c.type].join("\u0001")
    }
    function _setContinue(list) {
        var sig = list.map(home._cardSigOf).join("\u0002")
        if (sig === home._continueSig) return
        home._continueSig = sig
        home.continueCandidates = list
    }
    // Personalized "Потому что вы смотрели" rows (history-driven, from the gateway) prepended to the
    // server's catalog rows — same {key,title,items} shape, so they render below "Продолжить" with no
    // extra rendering code. Empty (→ rows == homeRows) on cold-start or when the gateway is off.
    property var recRows: []
    // ---- Home follows the catalog only while it is on screen (perf-audit-2026-11-03 P1) ----
    // Every catalog change (a season listing, a title the player or search taught the catalog, a
    // resolve, a reload) used to rebuild ALL of Home's shelves at once — ~2 s of the TV's GUI thread —
    // even while Home sat hidden under a title page or the player, i.e. exactly while the user was
    // doing something else there. Now a hidden Home only notes that it is stale and catches up once,
    // when it is shown again; and a rebuild that would draw the same shelves is skipped altogether
    // (see _rebuildShelves). `visible` is the right test: Main.qml derives it from the current screen
    // (`win.screen === "home"`, not under search, not kids mode), so it is false under the title page
    // and the player; with the PiP mini-player over it Home really is on screen.
    // catRev is Home's own view of Catalog.revision for the catalog-derived bindings below (titles and
    // episodes are Q_INVOKABLEs, so a binding over them needs SOME property to re-run on); only its
    // changes matter, not its value.
    property int catRev: 0
    property bool _catStale: false
    // Each shelf = the row as the catalog / the recommendations give it ({key, title, items}) plus
    // `cards`: the titles resolved ONCE from the row's own `items` ids. The shelf delegate used to call
    // Catalog.rowItems(key), which only searches the catalog's own homeRows — recommendation rows come
    // from a different endpoint and are not in there, so they rendered as a bare heading with no cards.
    // Resolving from `items` is also the single source shared by rowLens() and activate(), which
    // previously disagreed with what was drawn. A delegate takes its cards by its own row's key, from the
    // store _applyRows fills in the same step as the model (_homeCards): with two bindings (rows, then
    // rowCards derived from rows) a delegate created for the new rows could read the previous rowCards
    // first and build its strip twice.
    // Direct mode shows the shelves of the catalog cached from the gateway's last projection
    // (whats-missing #9 — it used to drop them all, leaving «Продолжить» and nothing else), minus
    // every card the TV cannot play on its own: a card that looks playable and then fails is worse
    // than no card, so the cards leave out whatever Catalog reports unavailable there. The ten-title
    // embedded demo is still never shown in direct mode — it is not this user's catalog.
    property var shelves: []
    // The catalog's music rows (YouTube Music, Subsonic, local music, podcasts — musicKeys) resolved the same way, but
    // NOT on «Главная» (the owner, 06.11.2026: «Убери YT Music с главной»): they are the «Музыка» tab's
    // (_musicShelfRows). Before, «YouTube Music» sat second on Home among the films.
    property var musicLib: []
    property var _shelfSig: ""         // a var: the string stays a JS value, no QString copy per compare
    property var displayShelves: []
    readonly property int continueRow: 2 + Math.max(0, displayShelves.findIndex(function(r) { return r.key === "_continue" }))
    property string whyText: ""
    Timer { id: whyTimer; interval: 8000; onTriggered: home.whyText = "" }
    function explainShelf(row) {
        if (!row) return
        var k = row.key
        whyText = k === "random" ? "Случайный выбор дня среди фильмов с оценкой от 6."
            : k === "popular" ? "Много зрительских голосов и высокая оценка IMDb."
            : k === "available" ? "Доступно для просмотра и высоко оценено зрителями IMDb."
            : k === "gems" ? "Высокая оценка при сравнительно небольшом числе голосов."
            : k === "series_fresh" ? "В истории этого профиля ещё нет этого сериала."
            : k.indexOf("genre_") === 0 ? "Совпадает с жанром сегодняшней полки."
            : k.indexOf("decade_") === 0 ? "Год выпуска попадает в выбранное десятилетие."
            : k.indexOf("imdb") >= 0 ? "Входит в соответствующую подборку IMDb."
            : "Источник рекомендации · " + row.title
        whyTimer.restart()
    }
    readonly property var rows: shelves
    readonly property var rowCards: shelves.map(function (s) { return s.cards })
    // Everything a card shows or decides by (Poster.qml), as one string per card.
    function _cardSig(t) {
        return [t.id, t.title, t.poster, t.year, t.imdb, t.available, t.source, t.type, t.imdbId,
                t.g0, t.g1, t.ga, t.runtime, (t.genres !== undefined && t.genres.length > 0) ? t.genres[0] : "",
                t.desc].join("\u0001")
    }
    readonly property string diskNotice: Wanted.reachable && !kids ? Wanted.hddStatusText : ""
    onDiskNoticeChanged: if (_built) _shelvesChanged()
    Timer { interval: 30000; repeat: true; running: home.visible && !home.kids && Wanted.hddConfigured; onTriggered: Wanted.refresh() }

    function _resolveShelves() {
        var direct = UmediaDirect.active
        var src = (!direct || Catalog.origin !== "embedded") ? recRows.concat(Catalog.homeRows()) : []
        var out = [], music = [], sig = [Catalog.origin + "|" + direct, JSON.stringify(Watchlist.shelfOrder())]
        var dismissed = Watchlist.dismissedTitles()
        if (diskNotice && !direct) {
            src = src.filter(function (row) { return row.key !== "myfiles" && row.key !== "recent_local" })
            var disk = { key: "_disk_status", title: "На HDD · " + diskNotice, sig: diskNotice,
                         cards: [{ id: "_disk_status", title: "Проверить папку" }] }
            out.push(disk)
            sig.push(diskNotice)
        }
        for (var i = 0; i < src.length; i++) {
            var r = src[i], ids = (r.items !== undefined) ? r.items : [], cards = []
            var one = [r.key + "\u0001" + r.title]   // this shelf's own signature (shelfModel compares by it)
            for (var j = 0; j < ids.length; j++) {
                var t = Catalog.title(ids[j])
                if (!t || t.id === undefined) continue
                if (["myfiles", "recent_local"].indexOf(r.key) < 0 && Object.prototype.hasOwnProperty.call(dismissed, String(t.id))) continue
                if (direct && t.available === false) continue   // unreachable without the gateway
                cards.push(t)
                one.push(home._cardSig(t))
            }
            var shelfSig = one.join("\u0003")
            sig.push("\u0002" + shelfSig)   // music rows too: their change must reach the «Музыка» tab
            var row = Object.assign({}, r, { cards: cards, sig: shelfSig })
            if (home.musicKeys.indexOf(r.key) >= 0) music.push(row)   // the «Музыка» tab's, not Home's
            else out.push(row)
        }
        return { shelves: out, music: music, sig: sig.join("\u0003") }
    }
    // Most catalog changes do not touch these shelves at all (a season listing, a search hit merged for
    // the title page): the same rows of the same cards. Reassigning `shelves` anyway would make the
    // Repeater destroy and recreate every shelf and its posters, so an identical result is dropped.
    // Returns whether the shelves were replaced.
    function _rebuildShelves() {
        var s = _resolveShelves()
        if (s.sig === _shelfSig) return false
        _shelfSig = s.sig
        musicLib = s.music
        shelves = s.shelves
        // The Repeater shows shelfModel, which only passes on what changed (src/ShelfModel.h): a shelf
        // that gained a card is rebuilt alone, the others keep their delegates, strips and posters.
        var st = _publishHomeBands()
        if (_readyMarked)   // after the first build: what a catalog change actually cost the shelves
            DebugRelay.log("home shelves: " + st.changed + " changed, " + st.inserted + " new, " + st.removed
                           + " gone, " + st.moved + " moved (of " + s.shelves.length + ")")
        _markReady()
        return true
    }
    function _publishHomeBands() {
        var bands = [{key:"_continue", title:"Продолжить просмотр", cards:homeContinueList, sig:homeContinueList.map(home._cardSigOf).join("\u0002")}].concat(shelves)
        var pinned = Watchlist.shelfOrder()
        if (pinned.indexOf("_music") >= 0 && musicLib.length) {
            var lib = musicLib.find(function(r) { return r.cards && r.cards.length })
            if (lib) bands.push({key:"_music", title:"Музыка", cards:lib.cards, sig:lib.sig})
        }
        function rank(r) {
            var i = pinned.indexOf(r.key === "_disk_status" ? "myfiles" : r.key)
            if (r.key === "_continue" && i < 0) return -1
            return i < 0 ? pinned.length : i
        }
        bands.sort(function(a,b) { return rank(a) - rank(b) })
        var old = displayShelves[dpad.r - 2]
        displayShelves = bands
        var st = home._applyRows(shelfModel, bands.map(function (r) { return {key:r.key,label:r.title,list:r.cards,sig:r.sig} }),
                                 home._homeCards, null)
        if (old && section === "home") {
            var at = bands.findIndex(function(r) { return r.key === old.key })
            if (at >= 0 && at + 2 !== dpad.r) dpad.set(at + 2, dpad.c)
        }

        return st
    }
    ShelfModel { id: shelfModel }
    // ---- Every tab's shelves through a ShelfModel (04.11.2026, the TV's stalls on APK 91) ----
    // «Музыка», «YouTube» and «Фильмы»/«Сериалы» bound plain JS arrays to their Repeaters, so any change —
    // a collection played for the first time (2.3 s + 0.5 s of freeing posters on the TV, while the music
    // player was on top), a YouTube row's next page, a catalog change — handed the Repeater a new array and
    // it destroyed and rebuilt every shelf with its strip and posters. Now each tab is a ShelfModel of small
    // rows {key, sig, label}: a changed shelf is one dataChanged (its delegate stays, its strip takes the new
    // cards), the rest is left alone. The cards stay JS arrays in a per-tab store the delegates look up by
    // the row's key — through the model they would be converted to QVariant and back for every shelf (the
    // Home tab's shelves carried theirs that way until now). The stores are mutated in place, never
    // reassigned: a delegate re-reads its cards when its row's sig changes, and only then.
    ShelfModel { id: tabModel }
    ShelfModel { id: musicModel }
    ShelfModel { id: ytModel }
    property var _homeCards: ({})
    property var _tabCards: ({})
    property var _musicCards: ({})
    property var _ytCards: ({})
    function _listOf(store, shelf) {
        var l = shelf ? store[shelf.key] : undefined
        return l !== undefined ? l : []
    }
    // rows: [{key, label, list[, sig]}] → `model` gets {key, sig, label}, `store` the lists. The key is made
    // unique by its occurrence, as ShelfModel itself would (so the store and the model agree on it). sig =
    // the label + every card's cardSig — or the row's own sig when cardSig is null (Home builds its own).
    // A card's sig is computed once per apply: «Все фильмы» and «Топ» share all their titles.
    function _applyRows(model, rows, store, cardSig) {
        var out = [], seen = ({}), uids = ({}), memo = ({})
        for (var i = 0; i < rows.length; i++) {
            var r = rows[i], k = String(r.key), n = seen[k] || 0
            seen[k] = n + 1
            var uid = n ? k + "#" + n : k
            var sig = r.sig
            if (cardSig !== null) {
                // A list that comes back as the same array (the tab's other shelves when «Недавно слушали»
                // changed, a cached Фильмы tab) keeps the sig it had, on the array itself (lists are never
                // changed in place, and each is only ever signed by one tab's cardSig). Not a WeakMap: V4's
                // crashed in sameValueZero on the emulator (04.11.2026).
                var list = r.list, ls = list._shelfSig
                if (ls === undefined) {
                    var parts = []
                    for (var j = 0; j < list.length; j++) {
                        var c = list[j], mk = c.id + "|" + (c._e !== undefined ? c._e : "") + "|" + (c.kind || "")
                        var cs = memo[mk]
                        if (cs === undefined) { cs = cardSig(c); memo[mk] = cs }
                        parts.push(cs)
                    }
                    ls = parts.join("\u0003")
                    try { Object.defineProperty(list, "_shelfSig", { value: ls }) } catch (e) {}   // not enumerable
                }
                sig = r.label + "\u0003" + ls
            }
            uids[uid] = true
            store[uid] = r.list
            out.push({ key: uid, sig: sig, label: r.label })
        }
        for (var old in store) if (uids[old] !== true) delete store[old]
        return model.apply(out)
    }
    // A shelf delegate is born at y = 0 — its Column places it on the next polish — and the lazy strips
    // below decided "near the viewport" by that y: on every tab switch EVERY shelf's strip was built (146
    // posters for the music tab on the emulator), and after the layout all but the first few were thrown
    // away again. A delegate counts as placed once a positioning pass has run since it was made.
    // Bottom to top: QML incubates the latest request first, so the strips that start loading here fill in
    // from the top shelf down.
    function _placeShelves() {
        var ch = contentCol.children
        for (var i = ch.length - 1; i >= 0; i--) if (ch[i].placed === false) ch[i].placed = true
    }
    // Strips off the D-pad row are built asynchronously (a slice per frame): opening a tab or a shelf coming
    // into view no longer holds the GUI thread for the whole screenful (S1: 2.3 s on the TV). The row the
    // remote is on is always built at once — a Loader made synchronous mid-incubation completes then and
    // there — so focus never lands on a strip that is not there. At startup the first two shelves stay
    // synchronous too: the first frame waits for what it shows (03.11.2026).
    function _asyncStrip(index, blockRow) {
        return dpad.r !== blockRow && (!home._startup || index >= 2)
    }
    // Recommendations, direct mode, the catalog's origin: rebuilt now when Home is on screen, else
    // when it is shown again. Nothing before the first build in Component.onCompleted: recRows'
    // initial `[]` notifies during creation, and that would resolve every shelf twice at startup.
    property bool _built: false
    function _shelvesChanged() {
        if (!_built) return
        if (visible) _rebuildShelves()
        else _catStale = true
    }
    onRecRowsChanged: _shelvesChanged()
    // The catalog changed (or it changed while Home was hidden and Home is back): everything Home
    // derives from it. The tab shelves (Фильмы/Сериалы) are rebuilt for the tab on screen and dropped
    // from the cache for the others; continueList is NOT here — it follows the catalog even while Home
    // is hidden (onRevisionChanged), since KidsHome, the screensaver's «Продолжить» card and the TV
    // launcher's own row read it then.
    function _syncCatalog() {
        _catStale = false
        _tabCache = ({})
        tabRows = tabRowsFor(section)
        catRev++
        refreshMusicRecent(true)
        return _rebuildShelves()
    }
    // Telemetry (P0): the first time Home's shelves are built and on screen, once per process. The
    // catalog's origin tells a cached start from a live one; the time is since Home was created (the
    // QML engine has no process-start clock), which the device log's own timestamps place in the run.
    readonly property double _bornMs: Date.now()
    property bool _readyMarked: false
    // Home is drawn (the mark above went out): Main.qml then builds the next screens in the background.
    readonly property bool ready: _readyMarked
    // The first seconds: shelves off the first screen are built asynchronously (their Loaders); after that, as
    // before — a strip scrolled into view appears at once.
    property bool _startup: true
    Timer { running: home.ready; interval: 3000; onTriggered: home._startup = false }
    function _markReady() {
        if (_readyMarked || !visible || section !== "home" || shelves.length === 0) return
        _readyMarked = true
        var n = 0
        for (var i = 0; i < shelves.length; i++) n += shelves[i].cards.length
        var msg = "home-ready rows=" + shelves.length + " cards=" + n + " origin=" + Catalog.origin
                  + " (" + (Date.now() - _bornMs) + " ms after Home was created)"
        Qt.callLater(function () {   // after the Repeater has built the shelves
            DebugRelay.mark(msg)
            if (typeof umpStartup !== "undefined") umpStartup.markNextFrame("home-frame")   // …and once they are on screen
        })
    }
    // Recommendations arrive asynchronously — the blocking variant froze the first frame for up to
    // 3 s, and re-pulling it on every return to Home froze that too.
    function refreshRecs() { if (!kids) Catalog.requestRecommendations(Settings.profileName) }   // not a kids route
    // Into kids mode or out of it: the other viewer's shelves, tab and recommendations must go at once
    // (Main.qml swaps the profile and the catalog; this is Home's own state).
    onKidsChanged: {
        recRows = []
        pinPad.opened = false; profileMenu.opened = false
        section = "home"
        dpad.set(0, 0)
        flick.contentY = 0
        _setContinue(buildContinue())
        if (!kids) recsDefer.restart()
    }
    Connections {
        target: Catalog
        function onRecommendationsReady(rows) { home.recRows = rows }
        // The catalog changed (startup pull, the projection fetched right after «Обновить каталог», a
        // season listing, a title learned from the player or search). The shelves, tabRows and the
        // music row are assigned imperatively (_syncCatalog), and _tabCache would otherwise hand back
        // pre-rebuild shelves forever. Dropping the cache costs one catalog walk per section, and only
        // on a change — the reason it exists (a walk on every tab switch) is untouched.
        // Hidden, Home only marks itself stale and catches up when shown (onVisibleChanged); the
        // continue row is rebuilt either way (see _syncCatalog).
        function onRevisionChanged() {
            home._setContinue(home.buildContinue())
            if (home.visible) home._syncCatalog()
            else home._catStale = true
        }
        // Part of the shelves' answer (the embedded demo is never shown in direct mode).
        function onOriginChanged() { home._shelvesChanged() }
        // A season listing landed (asked for by askSeries): rebuild so a rolled-over card picks up
        // the real episode name/still — and, at a season boundary, the right episode altogether.
        function onSeriesReady(id, season, seasons) { home._setContinue(home.buildContinue()) }
    }
    Timer { id: recsDefer; running: true; interval: 900; onTriggered: home.refreshRecs() }
    // Tab shelves (Фильмы/Сериалы) cost a full catalog walk + ~10 JS sorts; cache per section.
    property var _tabCache: ({})
    function tabRowsFor(sec) {
        if (_tabCache[sec] === undefined) _tabCache[sec] = buildTabRows()
        return _tabCache[sec]
    }
    // The first build of the shelves happens here, whether Home is on screen or not (it used to be the
    // `rows` binding's first evaluation, at creation — the same moment).
    Component.onCompleted: {
        var t0 = Date.now()
        _continueSig = continueCandidates.map(home._cardSigOf).join("\u0002")
        _syncContinueModel()
        _rebuildShelves(); _built = true; applyInitSection(); tabRows = buildTabRows(); _checkNewSeason(); applyStartFocus()
        // Startup telemetry (03.11.2026): what the shelves of the first screen cost to build.
        DebugRelay.log("home: first shelves built in " + (Date.now() - t0) + " ms")
    }
    onSectionChanged: {
        // Telemetry (04.11.2026): what a tab switch costs until its first frame («home: tab music: on screen N ms
        // later, gui cpu M ms»); the strips that fill in after it are built a slice per frame.
        if (typeof umpStartup !== "undefined") umpStartup.timeNextFrame("home: tab " + section)
        tabRows = tabRowsFor(section)
        if (_built && (section==="home" || section==="my")) {
            _setContinue(buildContinue())
            _syncContinueModel()
        }
        if (section === "my") { Watchlist.sync(); Qt.callLater(home.syncHidden) }
        if (section === "youtube") ytFeed.ensure()
        if (section === "my") Wanted.refresh()
        if (section === "music") refreshMusicRecent(true)
        if (_continueStale && _continueOnScreen()) _catchUpContinue()
        // After every binding has followed the switch (musicRows, ytRows read `section`): the tab left empties
        // its model (one remove), the tab opened fills its own (one insert).
        Qt.callLater(home._syncTabs); Qt.callLater(home._syncMusic); Qt.callLater(home._syncYt)
        _markReady()
    }
    // «YouTube» (docs/25-youtube.md): the account's subscriptions and home feed, asked of the gateway when
    // the tab is shown (and again after a quarter of an hour). Rows {row, label, list} like musicRows.
    property YouTubeFeed ytFeed: YouTubeFeed {}
    // «Понравившаяся музыка» (the owner, 21.10.2026): the YouTube Music likes among the YouTube rows. Taken from
    // the published catalogue — the very list the music player resolves track N against (the gateway's track
    // pin), so a card plays the song it shows; it opens in the MUSIC player (openMusicCard: ytm_ list, track _e),
    // not as a ytv_ video. Nothing is asked of the gateway for it.
    readonly property string ytmLikedRef: "ytm_pl_FEmusic_liked_videos"
    // Built only while the «YouTube» tab is up: up to 200 episode rows of the likes list converted into
    // cards on every catalog change was paid on every tab, for a row only that tab shows.
    readonly property var ytMusicLiked: {
        if (home.catRev < 0 || home.section !== "youtube") return []
        var t = Catalog.title(home.ytmLikedRef)
        if (!t || t.id === undefined || (UmediaDirect.active && t.available === false)) return []
        var eps = Catalog.episodes(t.id, 1), out = []
        for (var i = 0; i < eps.length && out.length < 200; i++) {
            var ep = eps[i]
            if (ep.n === undefined) continue
            var cover = (ep.still !== undefined && ep.still !== "") ? String(ep.still) : String(t.poster || "")
            var sec = ep.durSec !== undefined ? Number(ep.durSec) : 0
            var mm = Math.floor(sec / 60), ss = Math.floor(sec % 60)
            // key: the row's cards are a model of their own (the YouTube strips), and every song has the list's id
            out.push({ kind: "song", key: t.id + ":" + ep.n, id: t.id, ref: t.id, _e: ep.n, source: t.source, type: "movie",
                       title: ep.title !== undefined ? String(ep.title) : "",
                       channel: ep.artist !== undefined ? String(ep.artist) : "",
                       // the list's thumbnails are small: ask YouTube Music's CDN for a size the card shows
                       poster: cover.replace(/(%3D|=)w\d{2,4}-h\d{2,4}/, "$1w320-h320"),
                       length: sec > 0 ? mm + ":" + (ss < 10 ? "0" : "") + ss : "" })
        }
        return out
    }
    // The YouTube rows from the gateway, the music likes after the account's own YouTube rows (likes, «позже»,
    // history, channels — whichever of them comes last), or after the recommendations.
    readonly property var ytRows: {
        var rs = ytFeed.rows, out = [], at = -1
        for (var i = 0; i < rs.length; i++)
            if (["liked", "later", "history", "channels", "home"].indexOf(rs[i].key) >= 0) at = i
        for (var j = 0; j < rs.length; j++) {
            var row = rs[j]
            var cards = row.failed ? row.list.concat([{ kind: "retry", id: row.key,
                title: "Загрузить ещё раз", meta: "YouTube временно недоступен" }]) : row.list
            out.push({ key: row.key, label: row.label, list: cards })
            if (j === at && ytMusicLiked.length > 0)
                out.push({ key: "ytm_liked", label: "Понравившаяся музыка", list: ytMusicLiked })
        }
        if (at < 0 && rs.length > 0 && ytMusicLiked.length > 0)
            out.push({ key: "ytm_liked", label: "Понравившаяся музыка", list: ytMusicLiked })
        for (var k = 0; k < out.length; k++) out[k].row = 1 + k
        return out
    }
    onYtRowsChanged: Qt.callLater(home._syncYt)
    property var _ytApplied: null
    function _ytSig(it) {
        return [it.kind, it.id, it.title, it.poster, it.channel, it.channelThumb, it.meta, it.length, it.count, it._e].join("\u0001")
    }
    function _syncYt() {
        var on = home.section === "youtube", rows = on ? home.ytRows : []
        if (on ? rows === home._ytApplied : ytModel.count === 0) return
        home._ytApplied = on ? rows : null
        home._applyRows(ytModel, rows.map(function (r) { return { key: r.key, label: r.label, list: r.list } }), home._ytCards, home._ytSig)
    }
    // A card of the tab: a song (the music likes) plays in the music player, the rest opens its YouTube page.
    function openYtCard(card) {
        if (!card) return
        if (card.kind === "retry") ytFeed.moreOf(card.id, true)
        else if (card.kind === "song") openMusicCard(card)
        else openYouTube(card)
    }
    // Verification hook: UMP_HOME_SECTION=<nav key> (music, movies, apps…) opens Home on that tab, so a
    // grab can show a tab without anyone clicking it (the top-nav keys are navKeys).
    function applyInitSection() {
        if (typeof initHomeSection === "undefined" || initHomeSection === "") return
        var i = navKeys.indexOf(String(initHomeSection))
        if (i < 0) return
        section = navKeys[i]
        dpad.set(0, i)
        if (section === "apps") Launcher.refresh()
    }

    // Startup focus (user request): land on the FIRST «Продолжить просмотр» card rather than the top
    // nav — that's what a returning viewer reaches for, and the nav row is one Up away. Applied once,
    // only while the highlight is still untouched at its (0,0) default, and only for the first few
    // seconds (the continue row can be rebuilt a moment after launch, when the gateway's progress
    // seed lands) so it can never yank focus out from under someone already navigating.
    property bool _startFocusDone: false
    Timer { id: startFocusWindow; running: true; interval: 3000; onTriggered: home._startFocusDone = true }
    function applyStartFocus() {
        if (_startFocusDone) return
        if (typeof initHomeRow !== "undefined" && initHomeRow !== "") return   // verification hook owns focus
        if (section !== "home" || homeContinueList.length === 0) return
        if (dpad.r !== 0 || dpad.c !== 0) return                               // user already moved
        _startFocusDone = true
        startFocusWindow.stop()
        dpad.set(continueRow, 0)
        scrollToRow(true)
    }
    function updateContinueModel(model,list) {
        model.apply(list.map(function(c) { return Object.assign({key:String(c.id),sig:home._cardSigOf(c)},c) }))
    }
    function _syncContinueModel() {
        updateContinueModel(homeResumeModel,homeContinueList)
        updateContinueModel(continueModel,continueList)
    }
    onHomeContinueListChanged: {
        if (_built) {
            updateContinueModel(homeResumeModel,homeContinueList)
            _publishHomeBands()
            applyStartFocus()
        }
    }
    onContinueListChanged: {
        if (_built) updateContinueModel(continueModel,continueList)
        watchNextDefer.restart()
    }

    // Season listings pulled in the background for a rolled-over card whose next episode was only a
    // guess (an out-of-catalog series has no listing until something asks for one). One request per
    // title+season, ever — a failed resolve must not become a retry loop. The poster lets direct mode
    // recover the umedia ref of a canonical id the catalog does not hold.
    property var _seriesAsked: ({})
    function askSeries(id, s, imdbId, poster) {
        var k = id + "|" + s
        if (_seriesAsked[k] === true) return
        _seriesAsked[k] = true
        Catalog.requestSeries(id, s, imdbId, poster || "")
    }
    function _noName(n) { return typeof Tmdb !== "undefined" ? Tmdb.isPlaceholderEpisodeName(n || "") : !n }

    // #1d77423e: «Продолжить просмотр» is for films and series only — music (YouTube Music, Subsonic,
    // local music, podcasts) belongs in the «Музыка» tab. An id is audio by its ytm_ prefix or by the
    // catalog title's source.
    function _entryIsAudio(id) {
        if (String(id).indexOf("ytm_") === 0) return true
        var tt = Catalog.title(id)
        var src = (tt && tt.source !== undefined) ? tt.source : ""
        return src === "ytmusic" || src === "subsonic" || src === "music" || src === "podcast"
    }
    function _dropAudio(list) {
        var out = []
        for (var i = 0; i < list.length; i++) if (!home._entryIsAudio(list[i].id)) out.push(list[i])
        return out
    }
    function _isYouTubeVideo(id) { return String(id).indexOf("ytv_") === 0 }

    function buildContinue() {
        // Ask for well over the 12 cards we show: recent() now collapses dub variants, but several
        // episodes of ONE show still arrive separately and the seenIds pass below folds them into a
        // single card. Keep scanning until Home has 12 non-YouTube cards even if «Моё» is full.
        // recentPerTitle (04.11.2026): the same window, already folded to one (the newest) row per title in
        // C++ — only those cross into JS.
        var rec = ProgressStore.recentPerTitle(60, Settings.profileName)
        if (!rec.length) return home._dropAudio(Catalog.continueItems())
        var out = []
        var homeCount = 0
        var seenIds = ({})   // one card per TITLE: recent() is newest-first, so the first entry seen
                             // for an id IS its latest-watched episode; further s/e (or dub/profile
                             // variants) of the same show would duplicate the card.
        var hidAny = false
        for (var i = 0; i < rec.length; i++) {
            var r = rec[i]
            if (seenIds[r.id] === true) continue
            seenIds[r.id] = true
            var ytVideo = home._isYouTubeVideo(r.id)
            if (ytVideo && out.length >= 12) continue
            // «Убрать из «Продолжить»» (the long-OK menu): out of the row until it is watched again
            if (ProgressStore.isHiddenFromContinue(r, Settings.profileName)) { hidAny = true; continue }
            var t = Catalog.title(r.id)
            if (!t || t.id === undefined) {
                // Out-of-catalog id (a umedia series opened from search — e.g. «Сверхъестественное» —
                // exists only in that session's merged titles). ProgressStore captured its display
                // metadata at play time; render from that instead of silently dropping the entry.
                if (r.title === undefined || r.title === "") continue   // legacy entry: nothing to show
                t = { id: r.id, title: r.title,
                      poster: r.poster !== undefined ? r.poster : "",
                      type: r.type !== undefined ? r.type : "series",
                      year: r.year !== undefined ? r.year : 0 }
            }
            if (home._entryIsAudio(r.id)) continue   // #1d77423e: music lives in the «Музыка» tab
            // «Моё» and Android Watch Next keep unfinished YouTube videos of at least ten minutes.
            if (ytVideo && ((r.durationMs || 0) < 10 * 60000 || ProgressStore.isWatched(r))) continue
            // The show's tconst: the catalog's, else the one kept with the history (the gateway names
            // it for bare umedia refs), else whatever this session learned. The card hands it to the
            // player, which hands it back to the history and to its own listing requests.
            var imdbId = (t.imdbId !== undefined && t.imdbId !== "") ? t.imdbId
                       : ((r.imdbId !== undefined && r.imdbId !== "") ? r.imdbId : Catalog.imdbIdFor(r.id))
            var isSeries = t.type === "series"
            // Which episode this card points at: the one being watched, or the NEXT one once the
            // watched one is effectively over — ProgressStore.isWatched: in its credits, or within
            // max(3 min, 5 %) of the end. The old fixed 2 minutes resumed Бункер 2½ minutes before the
            // end, inside the credits, where the next-episode card fired at once and auto-advanced
            // into an episode nobody picked (whats-missing #10). Catalog.nextEpisode() crosses the
            // season boundary and reports nothing once a show is over (the card then keeps pointing
            // at the finished episode, exactly as before).
            var tgS = r.s, tgE = r.e, isNext = false, guessed = false
            var remMs = Math.max(0, (r.durationMs || 0) - (r.positionMs || 0))
            if (isSeries && (r.s || 0) > 0 && ProgressStore.isWatched(r)) {
                var nx = Catalog.nextEpisode(r.id, r.s, r.e)
                if (nx && nx.e !== undefined) {
                    tgS = nx.s; tgE = nx.e; isNext = true; guessed = nx.guessed === true
                }
            }
            var epName = "", epStill = ""
            if (isSeries) {
                // Episode name + still frame, best-source-first: the catalog's own episode row (carries
                // the gateway's overlay for catalog titles and this session's resolved series) → the
                // gateway-enriched progress entry (r.ep/r.still — covers a search-opened series on a
                // FRESH launch, when the catalog knows nothing about its ref id) → TMDB below, only
                // for what is still missing. A label that is no name («Серия N» that Catalog.episodes
                // fabricates for an unknown id, the umedia file label) counts as missing.
                var eps = Catalog.episodes(r.id, tgS || 1)
                for (var j = 0; j < eps.length; j++) if (eps[j].n === tgE) {
                    epName = eps[j].title !== undefined ? eps[j].title : ""
                    if (eps[j].still !== undefined) epStill = eps[j].still
                    break
                }
                if (home._noName(epName)) epName = ""
            }
            // The gateway-enriched name (offline episode map) OVERRIDES the catalog one: r.ep is the
            // real episode name whenever the map knows it. Stills have no placeholder problem, so
            // catalog-first stands there. Both describe the WATCHED episode, so they only apply while
            // the card still points at it — on a rolled-over card they would label the next episode
            // with the previous one.
            if (!isNext) {
                if (r.ep !== undefined && r.ep !== "") epName = r.ep
                if (epStill === "" && r.still !== undefined) epStill = r.still
            }
            // Still no name or frame for the episode the card shows. The gateway first: a rolled-over
            // card whose next episode is only a guess asks for that season's listing (it carries both,
            // overlaid). TMDB (the relay) only for what the gateway leaves — or cannot provide: direct
            // mode — and not before the history sync has landed (its answer carries r.ep/r.still).
            if (isSeries && (epName === "" || epStill === "")) {
                if (isNext && guessed && home._seriesAsked[r.id + "|" + tgS] !== true)
                    home.askSeries(r.id, tgS, imdbId, t.poster || "")
                else if (!t.sourceEpisodeOrder && typeof Tmdb !== "undefined" && Tmdb.enabled && (ProgressStore.synced || UmediaDirect.active))
                    Tmdb.fetchSeasonStills(r.id, t.title || "", t.year || 0, imdbId, tgS || 1)
            }
            // A rolled-over card starts at 00:00, so "осталось" is the whole episode — approximated
            // by the length of the one just watched (episodes of a show run to the same length).
            var remMin = Math.max(0, Math.round((isNext ? r.durationMs : remMs) / 60000))
            if (isNext && Settings.hideEpisodeSpoilers) { epName=""; epStill="" }
            out.push({ id: r.id, s: tgS, e: tgE, next: isNext, ep: epName, youtube: ytVideo,
                       progress: isNext ? 0 : r.progress, left: remMin + " мин",
                       title: t.title, g0: t.g0, g1: t.g1, ga: t.ga, poster: t.poster,
                       imdbId: imdbId, still: epStill,
                       // Raw milliseconds alongside the human "осталось": the TV launcher's own
                       // continue row wants a real position/duration pair to draw its progress bar,
                       // and a rolled-over card genuinely starts at zero.
                       posMs: isNext ? 0 : (r.positionMs !== undefined ? r.positionMs : 0),
                       durMs: (r.durationMs !== undefined ? r.durationMs : 0),
                       // Carried so ContinueCard's cover backfill can search the right medium+year
                       // for an entry with no tconst, instead of assuming "series".
                       year: (t.year !== undefined ? t.year : 0), type: (t.type !== undefined ? t.type : "") })
            if (!ytVideo) homeCount++
            if (homeCount >= 12) break
        }
        // (everything left was hidden by hand: an empty row, not the catalog's stand-in cards)
        return (out.length || hidAny) ? out : home._dropAudio(Catalog.continueItems())
    }
    // Real progress change → also forget which listings we already asked for. While the gateway is
    // unreachable (TV on before the PC) requestSeries fails instantly and the ask was latched for the
    // whole session, so a rolled-over card stayed on a GUESSED episode forever, even once the gateway
    // came back. Clearing here and NOT in the seriesReady handler below is what keeps this from
    // looping: a failed answer rebuilds the row once and stops.
    // A history change rebuilds only what it can change (04.11.2026). ProgressStore.entryChanged names the title
    // a save touched ("" = a sync with the gateway: anything may have moved, everything is rebuilt as before).
    // Music (or a ytv_ clip) never shows in «Продолжить» — yet every track of an album played rebuilt the row,
    // from 60 history rows read into JS. Now the row is only marked stale, unless it is on screen; it is rebuilt
    // when it comes on screen, or with the next video save. «Недавно слушали» follows everything but clips.
    // (entryChanged comes with every changed(), so it replaces the changed() handler here.)
    property bool _continueStale: false
    function _continueOnScreen() { return home.visible && (home.section === "home" || home.section === "my") }
    function _catchUpContinue() { home._continueStale = false; home._seriesAsked = ({}); home._setContinue(home.buildContinue()) }
    function _historyChanged(id) {
        var clip = home._isYouTubeVideo(id)
        var audio = id !== "" && !clip && home._entryIsAudio(id)
        if ((audio || clip) && !home._continueOnScreen()) home._continueStale = true
        else home._catchUpContinue()
        if (!clip) home.refreshMusicRecent(false)
    }
    Connections {
        target: ProgressStore
        function onEntryChanged(id) { home._historyChanged(String(id)) }
        // The first sync finished (or failed): gaps may now be filled from TMDB (buildContinue waits
        // for this, so as not to ask for what the gateway's history answer usually carries).
        function onSyncedChanged() { home._continueStale = false; home._setContinue(home.buildContinue()); home.refreshMusicRecent(false) }
    }
    // The same for a switch into (or out of) direct mode: the listings asked for at startup went to a
    // gateway that turned out to be gone, and the latch kept a rolled-over card on its GUESSED episode
    // (a season-3 episode 11 of a ten-episode season, seen 23.09.2026). Ask again via the live path.
    // The shelves change with it too (direct mode drops the cards the TV cannot play by itself).
    Connections {
        target: UmediaDirect
        function onActiveChanged() { home._seriesAsked = ({}); home._setContinue(home.buildContinue()); home.refreshMusicRecent(true); home._shelvesChanged() }
    }

    // Hand «Продолжить» to the television's OWN home row (Android TV watch-next). On a TV the
    // launcher is what people actually look at first, so a series that can only be resumed from
    // inside the app effectively has to be hunted for. Each tile deep-links straight back to the
    // episode. No-op on every other platform.
    //
    // Debounced, and deliberately not hung off ProgressStore.changed directly: that fires on every
    // position save (pause, seek, episode end), and rewriting the launcher's rows several times a
    // minute would be pure churn for a row nobody is looking at while the film is playing.
    function _launcherArt(u) {
        if (u === undefined || u === null || u === "") return ""
        return (typeof Tmdb !== "undefined" && Tmdb.isRelayUrl(u)) ? "" : u
    }
    Timer {
        id: watchNextDefer
        interval: 2500
        onTriggered: {
            var out = []
            for (var i = 0; i < home.continueList.length && i < 10; i++) {
                var c = home.continueList[i]
                if (!c || !c.id) continue
                var isSeries = (c.type === "series") || (c.s || 0) > 0
                out.push({
                    id: c.id,
                    title: c.title !== undefined ? c.title : "",
                    subtitle: c.ep !== undefined ? c.ep : "",
                    // The episode frame reads better than the show's poster on a wide tile, but the
                    // poster is the one that is always there. Never a TMDB-relay URL: its path
                    // carries the relay token, and the launcher's database is outside this app.
                    poster: home._launcherArt(c.still) || home._launcherArt(c.poster),
                    season: c.s || 0, episode: c.e || 0,
                    positionMs: c.posMs || 0, durationMs: c.durMs || 0,
                    // ProgressStore keeps a monotonic seq, not a wall clock, so recency is expressed
                    // as the order this list is already in — which is what the launcher sorts by.
                    lastWatchedMs: Date.now() - i * 60000,
                    movie: !isSeries
                })
            }
            TvHome.publishContinue(out)
        }
    }
    // #2: when TMDB answers, fill the matching continue card's MISSING frame / episode name. Fill-only:
    // a frame the gateway supplied (its cached proxy URL) is never swapped for another download.
    Connections {
        target: typeof Tmdb !== "undefined" ? Tmdb : null
        function onSeasonStillsReady(titleId, imdbId, season, stills, names) {
            if (Catalog.title(titleId).sourceEpisodeOrder) return
            var cur = home.continueCandidates
            if (!cur || !cur.length) return
            var arr = cur.slice(), changed = false
            for (var i = 0; i < arr.length; i++) {
                var e = arr[i]
                if (e.id !== titleId || (e.s || 1) !== season || (e.next && Settings.hideEpisodeSpoilers)) continue
                if (e.imdbId && imdbId && e.imdbId !== imdbId) continue   // provenance: don't cross-apply
                var key = String(e.e), patch = null
                var u = stills[key]
                if (u && (e.still === undefined || e.still === "")) patch = { still: u }
                var nm = (names !== undefined) ? names[key] : undefined
                if (nm && (e.ep === undefined || e.ep === "")) { if (patch === null) patch = {}; patch.ep = nm }
                if (patch !== null) { arr[i] = Object.assign({}, e, patch); changed = true }
            }
            if (changed) home._setContinue(arr)   // only the patched cards change (continueModel)
        }
    }
    // (movieList / seriesList — Catalog.byType() of the whole catalog, twice, on every revision bump —
    // were read by nothing and are gone; the tab shelves walk the catalog in buildTabRows().)

    // Watchlist ("Мой список") — title ids the user added via TitleScreen, resolved to catalog titles.
    property var watchlistTitles: buildWatchlist()
    function buildWatchlist() {
        var out = [], known = []
        var ids = Watchlist.ids()
        for (var i = 0; i < ids.length; i++) {
            var t = Catalog.title(ids[i])
            if (t && t.id !== undefined) { out.push(t); known.push(t) }
            else {
                var old = Watchlist.card(ids[i])
                out.push(Object.assign({}, old, { id: ids[i], title: old.title || ids[i], available: false, _missing: true }))
            }
        }
        if (known.length) Watchlist.rememberCards(known)
        return out
    }
    function openContinue(entry) {
        openPlayer(Object.assign({}, entry, {continueStartMs: DebugRelay.clockMs()}))
    }
    function openSaved(t) {
        if (t._missing) Catalog.rememberTitle(Object.assign({}, t, { source: "", available: false }))
        home.openTitle(t.id)
    }
    function syncHidden() {
        var profile = Settings.profileName, local = ProgressStore.hiddenForProfile(profile), shared = Watchlist.hidden()
        ProgressStore.mergeHidden(profile, shared)
        for (var id in local) if ((shared[id] || 0) < local[id]) Watchlist.hideContinue(id, local[id])
    }
    Connections {
        target: Watchlist
        function onChanged() {
            home.watchlistTitles = home.buildWatchlist()
            Qt.callLater(home.syncHidden)
            home._shelvesChanged()
        }
    }

    // «Желаемое» (src/Wanted.h): the gateway's list of titles no source carries. A card opens the screen
    // where a release is picked and downloaded onto the HDD; the catalog's own card is shown when there is
    // one (its gradient and cover), else the list's copy of the title.
    readonly property var wantedTitles: {
        var rev = home.catRev
        var out = []
        var items = Wanted.items
        for (var i = 0; i < items.length; i++) {
            var w = items[i]
            var t = Catalog.title(w.id)
            if (!t || t.id === undefined)
                t = { id: w.id, title: w.title, poster: w.poster || "", year: w.year || 0, type: w.type || "movie", available: false }
            out.push(t)
        }
        return out
    }

    // Top nav row has 6 D-pad cells: 4 tabs + search + gear. The avatar is a mouse-only decoration
    // (it just opened Settings like the gear — redundant in the focus order), so it's excluded here.
    function rowLens() {
        var navN = profileIdx + 1
        if (section === "apps") {
            var ar = [navN]
            for (var r = 0; r < appRowCount; r++) ar.push(Math.min(appCols, Launcher.apps.length - r * appCols))
            return ar
        }
        if (section === "home") {
            var a = [navN, showHero ? 2 : 0]
            for (var i = 0; i < displayShelves.length; i++) {
                var band = displayShelves[i]
                a.push(band.key === "_continue" ? homeContinueList.length : band.cards.length)
            }
            return a
        }
        if (section === "movies" || section === "series") {
            var a = [navN]   // was a hard-coded 6: with the debug OTA pill present the nav has 7 cells,
                             // and the gear (the last one) was unreachable from these two tabs
            for (var i = 0; i < tabRows.length; i++) a.push(tabRows[i].list.length)
            return a
        }
        if (section === "my") return [navN, continueList.length, watchlistTitles.length, wantedTitles.length]
        if (section === "youtube") {
            var yy = [navN]
            for (var y = 0; y < ytRows.length; y++) yy.push(ytRows[y].list.length)
            return yy
        }
        if (section === "music") {
            var mm = [navN]
            for (var i = 0; i < musicRows.length; i++) mm.push(musicRows[i].list.length)
            return mm
        }
        return [navN]
    }

    function isFoc(r, c) { return dpad.r === r && dpad.c === c }
    function pick(r, c, fn) { dpad.set(r, c); if (fn) fn() }
    // Rating-sorted copy (for the "Топ по рейтингу" shelf) — never mutate the source list.
    function byRating(list) { return list.slice().sort(function (a, b) { return (b.imdb || 0) - (a.imdb || 0) }) }

    // English IMDb genre -> Russian label for the tab category shelves (fallback: show the genre as-is).
    readonly property var _genreRu: ({
        "Drama": "Драма", "Crime": "Криминал", "Comedy": "Комедия", "Action": "Боевик", "Sci-Fi": "Фантастика",
        "Thriller": "Триллер", "Adventure": "Приключения", "Horror": "Ужасы", "Animation": "Анимация",
        "Fantasy": "Фэнтези", "Mystery": "Детектив", "Romance": "Мелодрама", "Documentary": "Документальное",
        "Family": "Семейное", "History": "История", "War": "Военное", "Western": "Вестерн", "Music": "Музыка",
        "Biography": "Биография", "Sport": "Спорт", "Musical": "Мюзикл", "War & Politics": "Война и политика",
        "Sci-Fi & Fantasy": "Фантастика", "Action & Adventure": "Боевик", "Kids": "Детское", "Reality": "Реалити"
    })
    // Group a title list into genre shelves (client-side; titles already carry a `genres` array). Ranked
    // by bucket size, ≥4 items each, capped — gives Фильмы/Сериалы real categories beyond Все/Топ.
    function byGenreRows(list) {
        var buckets = {}, order = []
        for (var i = 0; i < list.length; i++) {
            var gs = list[i].genres || []
            for (var k = 0; k < gs.length; k++) {
                var g = gs[k]; if (!g) continue
                if (!buckets[g]) { buckets[g] = []; order.push(g) }
                buckets[g].push(list[i])
            }
        }
        order.sort(function (a, b) { return buckets[b].length - buckets[a].length })
        var out = []
        for (var j = 0; j < order.length && out.length < 8; j++) {
            var gg = order[j]; if (buckets[gg].length < 4) continue
            out.push({ label: (home._genreRu[gg] !== undefined ? home._genreRu[gg] : gg), list: byRating(buckets[gg]) })
        }
        return out
    }
    // One shared model for the movies/series tab so rowLens(), the Repeater, and activate() all agree
    // on the same rows (else D-pad Enter opens the wrong title). Rebuilt on section change.
    property var tabRows: []
    // #096be90c: a per-day seed (day number XOR profile) so the Фильмы/Сериалы tab reshuffles daily
    // like the home feed, instead of always leading with the same titles — but stays stable within a
    // day so focus/scroll don't jump mid-session. Mulberry32 PRNG + Fisher-Yates.
    function _daySeed() {
        var day = Math.floor(Date.now() / 86400000)
        var p = (typeof Settings !== "undefined" ? Settings.profileName : "") || ""
        var h = 0
        for (var i = 0; i < p.length; i++) h = (Math.imul(h, 31) + p.charCodeAt(i)) | 0
        return (day ^ h) >>> 0
    }
    function _seededShuffle(list, seed) {
        var a = list.slice(), s = seed >>> 0
        function rnd() {
            s = (s + 0x6D2B79F5) | 0
            var t = Math.imul(s ^ (s >>> 15), 1 | s)
            t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t
            return ((t ^ (t >>> 14)) >>> 0) / 4294967296
        }
        for (var i = a.length - 1; i > 0; i--) { var j = Math.floor(rnd() * (i + 1)); var tmp = a[i]; a[i] = a[j]; a[j] = tmp }
        return a
    }
    function buildTabRows() {
        var full = section === "movies" ? Catalog.byType("movie") : section === "series" ? Catalog.byType("series") : []
        if (!full.length) return []
        // #096be90c: daily-rotate so the tab isn't the same every day. «Все» gets a day-shuffled order;
        // «Топ по рейтингу» stays rating-sorted (top is top); the genre shelves rotate which one leads.
        var seed = _daySeed()
        // keys per tab: Фильмы → Сериалы is then the shelves of one tab going and the other's coming (built
        // lazily, a slice per frame), not ten strips refilled in place at once
        var m = [{ row: 1, key: section + ":all", label: (section === "movies" ? "Все фильмы" : "Все сериалы"), list: _seededShuffle(full, seed) },
                 { row: 2, key: section + ":top", label: "Топ по рейтингу IMDb", list: byRating(full) }]
        var gr = byGenreRows(full)
        if (gr.length > 1) { var off = seed % gr.length; gr = gr.slice(off).concat(gr.slice(0, off)) }
        for (var i = 0; i < gr.length; i++) m.push({ row: 3 + i, key: section + ":" + gr[i].label, label: gr[i].label, list: gr[i].list })
        return m
    }
    // Shown through tabModel (see _applyRows): a catalog change on the tab rebuilds only the shelves it changed.
    onTabRowsChanged: Qt.callLater(home._syncTabs)
    property var _tabApplied: null
    function _syncTabs() {
        var on = home.section === "movies" || home.section === "series", rows = on ? home.tabRows : []
        if (on ? rows === home._tabApplied : tabModel.count === 0) return
        home._tabApplied = on ? rows : null
        home._applyRows(tabModel, rows, home._tabCards, home._cardSig)
    }
    // «Музыка» tab: the gateway's music shelves — YouTube Music (InnerTube), a networked music server
    // (Subsonic/Navidrome), local music and podcasts — resolved through the catalog so availability
    // filtering matches the rest of the UI. A binding over rows/rowCards and catRev, so it follows the
    // catalog with no explicit rebuild. Each entry is {row, label, list}, exactly like tabRows.
    // Signed in (docs/24 «Личная музыка»), YouTube Music sends the tab's own shelves (Catalog.musicRows():
    // the liked songs, the account's playlists, its radio, its home feed shelf by shelf, its history) in
    // place of the single «YouTube Music» row; the other sources still come from homeRows. «Недавно
    // слушали» — what this TV played lately — leads either way.
    readonly property var musicKeys: ["ytmusic", "subsonic", "music", "podcasts"]
    // Only while the «Музыка» tab is up — every card of every music shelf resolved on each catalog change
    // was paid on whatever tab was showing (music is most of the catalog).
    readonly property var musicShelves: (home.catRev >= 0 && home.section === "music") ? Catalog.musicRows() : []
    // The catalog's music shelves as cards, apart from «Недавно слушали» (04.11.2026): the history changes that row
    // alone, and every track list resolved again with it (Catalog.episodes of each, into JS) was most of what a
    // collection played cost the tab.
    readonly property var _musicShelfRows: {
        var m = []
        for (var j = 0; j < musicShelves.length; j++) {
            var sh = musicShelves[j]
            var cards = home._cardsOf(sh.items)
            // A shelf that is ONE list of songs (the liked songs, a shelf of quick picks): the list's card,
            // then each of its tracks as a card of its own.
            if (sh.tracks === true && cards.length > 0) cards = cards.concat(home._trackCards(cards[0]))
            if (cards.length > 0) m.push({ key: "ytm:" + (sh.key !== undefined ? sh.key : sh.title), label: sh.title, list: cards })
        }
        for (var i = 0; i < musicLib.length; i++) {
            var lr = musicLib[i]
            if (musicShelves.length > 0 && lr.key === "ytmusic") continue   // the shelves above are it
            if (lr.cards !== undefined && lr.cards.length > 0)
                m.push({ key: "home:" + lr.key, label: lr.title, list: lr.cards })
        }
        return m
    }
    readonly property var musicRows: {
        var m = [], n = 1
        if (musicRecent.length > 0) m.push({ row: n++, key: "recent", label: "Недавно слушали", list: musicRecent })
        for (var i = 0; i < _musicShelfRows.length; i++) {
            var r = _musicShelfRows[i]
            m.push({ row: n++, key: r.key, label: r.label, list: r.list })
        }
        return m
    }
    // What the music tab shows goes through musicModel (see _applyRows): «Недавно слушали» gaining a collection
    // is one changed shelf, not the whole tab rebuilt. Later in the event loop, so the several bindings one
    // change moves (musicRecent, the catalog's rows) reach the model as one apply; nothing while another tab is up.
    onMusicRowsChanged: Qt.callLater(home._syncMusic)
    property var _musicApplied: null
    function _musicCardSig(c) { return home._cardSig(c) + "\u0001" + (c._e !== undefined ? c._e : "") }
    function _syncMusic() {
        var on = home.section === "music", rows = on ? home.musicRows : []
        if (on ? rows === home._musicApplied : musicModel.count === 0) return
        home._musicApplied = on ? rows : null
        home._applyRows(musicModel, rows, home._musicCards, home._musicCardSig)
    }
    function _cardsOf(ids) {
        var out = [], direct = UmediaDirect.active
        for (var i = 0; ids !== undefined && i < ids.length; i++) {
            var t = Catalog.title(ids[i])
            if (!t || t.id === undefined) continue
            if (direct && t.available === false) continue   // unreachable without the gateway
            out.push(t)
        }
        return out
    }
    // A list's tracks as cards: the track's own cover, title and artist, the LIST's id, and `_e` — the
    // card plays the list from that track (openMusicCard), so the queue goes on with the list.
    function _trackCards(list) {
        var eps = Catalog.episodes(list.id, 1), out = []
        for (var i = 0; i < eps.length && out.length < 60; i++) {
            var ep = eps[i]
            if (ep.n === undefined) continue
            // key: a music strip's cards are a model of their own (see the music Repeater), and a track has the list's id
            out.push({ key: list.id + ":" + ep.n, id: list.id, _e: ep.n, source: list.source, type: "movie", available: list.available,
                       title: ep.title !== undefined ? ep.title : "", desc: ep.artist !== undefined ? ep.artist : "",
                       poster: (ep.still !== undefined && ep.still !== "") ? ep.still : (list.poster || ""),
                       g0: list.g0, g1: list.g1, ga: list.ga })
        }
        return out
    }
    function openMusicCard(card) {
        if (!card) return
        if (card._e !== undefined) openPlayer({ id: card.id, s: 1, e: card._e })
        else openTitle(card.id)
    }
    // «Недавно слушали»: the music this TV played lately (the history, newest first), one card per album,
    // playlist or song — as the catalog knows it, or as the history remembers it for one the catalog no
    // longer holds (a shelf the daily refresh replaced, a voice-search hit). Opens like any music card.
    // Built only for the «Музыка» tab (03.11.2026, startup): 120 history rows read into JS at every start and at
    // every position save, for a row no other tab shows. The tab builds it when it is opened.
    property var musicRecent: []
    property string _musicRecentSig: ""
    function buildMusicRecent() {
        var rec = ProgressStore.recentPerTitle(120, Settings.profileName)   // one row per title, as below
        var out = [], seen = ({}), direct = UmediaDirect.active
        for (var i = 0; i < rec.length && out.length < 20; i++) {
            var r = rec[i]
            if (seen[r.id] === true || !home._entryIsAudio(r.id)) continue
            seen[r.id] = true
            var t = Catalog.title(r.id)
            if (!t || t.id === undefined) {
                if (r.title === undefined || r.title === "") continue
                var id = String(r.id)
                t = { id: r.id, title: r.title, poster: r.poster !== undefined ? r.poster : "",
                      type: (r.type !== undefined && r.type !== "") ? r.type : "series",
                      source: id.indexOf("ytm_") === 0 ? "ytmusic" : id.indexOf("subsonic_") === 0 ? "subsonic"
                            : id.indexOf("podcast_") === 0 ? "podcast" : "music" }
            }
            if (direct && t.available === false) continue
            out.push(t)
        }
        return out
    }
    // The history changes with every position save while music plays; the shelves are rebuilt only when
    // the row itself would change (another collection played, the catalog reloaded).
    // Nor while Home is hidden (04.11.2026): the music player is on top of it whenever music plays, and each
    // track's save rebuilt the row there — on the TV the whole tab with it (S2). Caught up when Home is back.
    property bool _musicStale: false
    function refreshMusicRecent(force) {
        if (home.section !== "music") {   // not on screen: rebuilt when the tab is opened (onSectionChanged)
            home._musicRecentSig = ""
            home._musicStale = false
            return
        }
        if (!home.visible) {
            home._musicStale = true
            return
        }
        home._musicStale = false
        var nr = home.buildMusicRecent()
        var sig = nr.map(function (t) { return t.id + "\u0001" + (t.title || "") }).join("\u0002")
        if (!force && sig === home._musicRecentSig) return
        home._musicRecentSig = sig
        home.musicRecent = nr
    }

    function activate(r, c) {
        if (r === 0) {
            if (c < navKeys.length) { section = navKeys[c]; dpad.set(0, c); if (section === "apps") Launcher.refresh(); return }
            if (updaterOn && c === navKeys.length) { Updater.update(); return }
            if (c === searchIdx) { openSearch(); return }
            if (c === profileIdx) { openProfile(); return }
            if (gearOn) openSettings()
            return
        }
        if (section === "home") {
            if (r === 1) {
                if (!hasFeatured) return
                if (c === 0) { if (featuredPlayable) openPlayer({ id: featured.id, s: 1, e: 1 }) }
                else openTitle(featured.id)
            }
            else {
                var band = displayShelves[r - 2]
                if (!band) return
                if (band.key === "_continue") { if (homeContinueList[c]) openContinue(homeContinueList[c]); return }
                var card = band.cards[c]
                if (!card) return
                if (band.key === "_disk_status") Wanted.checkDisk()
                else if (band.key === "_music") openMusicCard(card)
                else openTitle(card.id)
            }
        } else if (section === "movies" || section === "series") {
            var rr = tabRows[r - 1]
            if (rr && rr.list[c]) openTitle(rr.list[c].id)
        } else if (section === "my") {
            if (r === 1 && continueList[c]) openContinue(continueList[c])
            else if (r === 2 && watchlistTitles[c]) openSaved(watchlistTitles[c])
            else if (r === 3 && wantedTitles[c]) openWanted(wantedTitles[c].id)
        } else if (section === "apps") {
            var app = appAt(r - 1, c)
            if (app) Launcher.launch(app.pkg)
        } else if (section === "youtube") {
            var yr = ytRows[r - 1]
            if (yr && yr.list[c]) openYtCard(yr.list[c])
        } else if (section === "music") {
            var mr = musicRows[r - 1]
            if (mr && mr.list[c]) openMusicCard(mr.list[c])
        }
    }

    // Input mode + initial-settle guard so a stray mouse hover (or hover during first layout) can't
    // yank the page / move focus before the user acts. Auto-scroll only follows D-pad/keyboard moves.
    property bool settled: false
    property string lastInput: "key"
    Timer { running: true; interval: 500; onTriggered: home.settled = true }
    // A pointer merely RESTING over the window is not input. Shelves keep streaming in for seconds
    // after launch (and again while scrolling), and a card created under a motionless cursor delivers
    // onEntered exactly like a deliberate hover — which is how the startup focus on «Продолжить
    // просмотр» got yanked down to whatever poster happened to sit under the mouse. The 500 ms
    // `settled` window never covered it, because the shelves load later than that. So hover only
    // counts once the pointer has REALLY moved: the handler below is re-notified with an unchanged
    // scenePosition on every such re-hover (verified: a dozen deliveries, all at the same point), and
    // the window's own startup geometry change shifts that position under a still pointer too — hence
    // both the delta and the `settled` gate.
    property bool mouseMoved: false
    property real _hoverX: -1
    property real _hoverY: -1
    HoverHandler {
        onPointChanged: {
            var p = point.scenePosition
            if (home.settled && home._hoverX >= 0
                && (Math.abs(p.x - home._hoverX) > 2 || Math.abs(p.y - home._hoverY) > 2))
                home.mouseMoved = true
            home._hoverX = p.x; home._hoverY = p.y
        }
    }
    function hoverFocus(r, c) { if (!settled || !mouseMoved) return; lastInput = "mouse"; dpad.set(r, c) }
    function backToTop() { lastInput = "key"; dpad.set(0, 0); flick.contentY = 0 }
    // «Домой» lands on the first «Продолжить» card (or the top bar). A named tab uses normal nav activation.
    function goHomeTab(tab) {
        holdMenu.close(); pinPad.opened = false; profileMenu.opened = false
        home._okDown = false; home._okUsed = false; okHold.stop()
        lastInput = "key"
        const index = navKeys.indexOf(tab || "home")
        if (index > 0) {
            activate(0, index)
            flick.contentY = 0
            return
        }
        if (section !== "home") section = "home"
        if (homeContinueList.length > 0) { dpad.set(continueRow, 0); scrollToRow(true) }
        else { dpad.set(0, 0); flick.contentY = 0 }
    }
    // Phone web-remote D-pad (#38): map a direction to the same dpad nav the keyboard drives (the view
    // auto-scrolls via dpad.onRChanged). "ok" activates the focused card; "back" returns to top.
    function remoteKey(dir) {
        home.lastInput = "key"
        var m = { up: Qt.Key_Up, down: Qt.Key_Down, left: Qt.Key_Left,
                  right: Qt.Key_Right, ok: Qt.Key_Return, back: Qt.Key_Escape }
        if (m[dir] === undefined) return
        // The PIN panel and the profile menu take the phone's keys too while they are open.
        var ev = { key: m[dir], isAutoRepeat: false }
        if (holdMenu.handleKey(ev) || pinPad.handleKey(ev) || profileMenu.handleKey(ev)) return
        dpad.handle(m[dir])
    }
    // Focus memory (#50): the dpad (row,col) is preserved while Home is hidden (the Item isn't unloaded),
    // but the Flickable's scroll can drift. On RETURN to Home (from a title/player), re-scroll so the
    // remembered focus is visible again instead of snapping the user to the top.
    // …and back on the «YouTube» tab after a while: its feed again (ensure() keeps a fresh one).
    // First, though, the catalog changes that landed while Home was hidden (P1 above) — once, however
    // many there were — so scrollToRow finds the rebuilt shelves. Timed for the device log: this is
    // the cost that used to be paid on every change under the title page and the player.
    onVisibleChanged: if (!visible) {
        holdMenu.close(); home._okDown = false; home._okUsed = false; okHold.stop()   // a voice command took the screen mid-hold
    } else {
        // Telemetry (03.11.2026): what coming back to Home costs — after the player, the video screensaver, a page.
        if (typeof umpStartup !== "undefined") umpStartup.timeNextFrame("home: back on screen")
        if (_catStale) {
            var t0 = Date.now()
            var rebuilt = _syncCatalog()
            DebugRelay.mark("home: caught up with the catalog in " + (Date.now() - t0) + " ms"
                            + (rebuilt ? " (shelves rebuilt)" : " (shelves unchanged)"))
        }
        // …and with the history saved meanwhile (music played under the player: «Недавно слушали», the row).
        if (_musicStale) refreshMusicRecent(true)
        if (_continueStale && _continueOnScreen()) _catchUpContinue()
        _markReady()
        Qt.callLater(scrollToRow)
        if (section === "my") { Watchlist.sync(); Qt.callLater(home.syncHidden) }
        if (section === "youtube") ytFeed.ensure()
    }

    // The OTA pill appears (or goes away) asynchronously — the update check answers a few seconds
    // after launch — and row 0 grows/shrinks by one cell with it. rowLens() is a plain function with
    // no change signal, so nothing re-clamps until the next key press: in between, focus sitting on
    // search or the gear would either silently slide onto the neighbouring control or land on a cell
    // that no longer exists and leave the top bar with no highlight at all. Remap explicitly (not
    // just clamp) so focus stays on the SAME control across the flip.
    onUpdaterOnChanged: {
        if (!dpad || dpad.r !== 0 || dpad.c < navKeys.length) return
        dpad.set(0, updaterOn ? dpad.c + 1 : Math.max(navKeys.length, dpad.c - 1))
    }

    Dpad {
        id: dpad
        rowsFn: home.rowLens
        onActivated: (r, c) => home.activate(r, c)
        onBack: home.backToTop()   // home is root — Back returns to top/nav, NOT into Settings
        onRChanged: home.scrollToRow()
    }
    // The profile button: «Кто смотрит» for a grown-up; in kids mode the PIN panel straight away.
    function openProfile() {
        if (kids) pinPad.open("exit")
        else profileMenu.open()
    }
    // Kids mode: holding «Назад» for 2.5 s also opens the PIN panel — the button in the corner is easy
    // to miss for a grown-up who does not know the mode. A short press stays what it was (back to top).
    Timer { id: backHold; interval: 2500; onTriggered: if (home.kids && !pinPad.opened) pinPad.open("exit") }
    Keys.onReleased: (e) => {
        if (e.key === Qt.Key_Back || e.key === Qt.Key_Escape) backHold.stop()
        if (home._isOk(e.key) && !e.isAutoRepeat) {
            if (home._okDown) { home._okDown = false; okHold.stop(); home.activate(dpad.r, dpad.c); e.accepted = true }   // a short OK: the click
            else if (home._okUsed) { home._okUsed = false; e.accepted = true }   // the hold opened the menu: not a click
        }
    }
    Keys.onPressed: (e) => {
        home.lastInput = "key"
        // The long-OK menu, the PIN panel and the profile menu are drawn over Home and take its keys while open.
        if (holdMenu.handleKey(e) || pinPad.handleKey(e) || profileMenu.handleKey(e)) { e.accepted = true; return }
        // OK on a card that has a menu: the click waits for the release, a hold opens the menu (okHold)
        if (home._isOk(e.key) && dpad.active && home._cardAt(dpad.r, dpad.c) !== null) {
            if (!e.isAutoRepeat && !home._okDown) { home._okDown = true; home._okUsed = false; okHold.restart() }
            e.accepted = true
            return
        }
        if (kids && (e.key === Qt.Key_Back || e.key === Qt.Key_Escape) && !e.isAutoRepeat) backHold.restart()
        if (dpad.handle(e.key)) { e.accepted = true; return }
        // Desktop only: start typing anywhere on Home and search opens with that letter. Not on the
        // TV — its remote's digit keys would open search by accident — and not with a modifier held
        // (Ctrl+F has its own shortcut).
        if (Qt.platform.os !== "android" && e.text.length === 1 && e.text.charCodeAt(0) > 32
            && e.text.charCodeAt(0) !== 127
            && !(e.modifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier))) {
            home.openSearchWith(e.text)
            e.accepted = true
        }
    }

    // Mouse wheel / trackpad = move focus ONE category row at a time (mirror Down/Up), instead of the
    // Flickable free-scrolling pixels out of sync with the focused row. Drives dpad.handle, which also
    // triggers scrollToRow() via onRChanged. lastInput must be "key" first or scrollToRow() no-ops.
    WheelHandler {
        target: null
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
        property real _accum: 0
        onWheel: (ev) => {
            home.lastInput = "key"
            _accum += ev.angleDelta.y
            while (_accum <= -120) { dpad.handle(Qt.Key_Down); _accum += 120 }   // one notch = one row
            while (_accum >=  120) { dpad.handle(Qt.Key_Up);   _accum -= 120 }
            ev.accepted = true
        }
    }

    // Verification hook: UMP_HOME_ROW=<n> opens Home focused on shelf n (scrolls to it) for grabs.
    // Deferred via a timer so the shelf Repeater delegates are laid out before we scroll to them.
    Timer {
        id: homeRowHook
        property int ticks: 0
        interval: 250; repeat: true
        running: typeof initHomeRow !== "undefined" && initHomeRow !== ""
        onTriggered: {
            var parts = String(initHomeRow).split(":")    // "row" or "row:col"
            var r = parseInt(parts[0])
            var c = parts.length > 1 ? parseInt(parts[1]) : 0
            if (isNaN(r) || r < 1) { running = false; return }
            for (var i = 0; i < contentCol.children.length; i++) {
                var ch = contentCol.children[i]
                if (ch.visible && ch.blockRow === r) { dpad.set(r, isNaN(c) ? 0 : c); flick.contentY = Math.max(0, ch.y - 20); break }
            }
            if (++ticks >= 16) {   // re-assert ~4s (beat stray hover) then stop — verification only
                running = false
                // UMP_HOME_HOLD=1: the menu; =up|down|left|right: the menu, then that action (a second later)
                if (typeof initHomeHold !== "undefined" && initHomeHold !== "" && home.openHoldMenu() && initHomeHold !== "1")
                    holdHook.start()
            }
        }
    }

    Timer {
        id: holdHook
        interval: 1000
        onTriggered: { var a = holdMenu.actionAt(String(initHomeHold)); if (a !== null) holdMenu.run(a) }
    }

    // force: used by the startup focus, which runs before `settled` — the guard below exists to keep
    // hover and first-layout jitter from scrolling the page, not to block a deliberate move.
    function scrollToRow(force) {
        if (!force && (!settled || lastInput === "mouse")) return   // don't scroll on hover or during first layout
        if (dpad.r <= 1) { flick.contentY = 0; return }
        for (var i = 0; i < contentCol.children.length; i++) {
            var ch = contentCol.children[i]
            if (ch.visible && ch.blockRow === dpad.r) {
                flick.contentY = Math.max(0, ch.y - 20)
                return
            }
        }
    }

    // ---- background ----
    Rectangle {
        anchors.fill: parent
        gradient: Gradient {
            GradientStop { position: 0.0; color: Theme.bgDefault }
            GradientStop { position: 1.0; color: Theme.bgBase }
        }
    }
    Rectangle {
        anchors.fill: parent
        gradient: Gradient {
            orientation: Gradient.Horizontal
            GradientStop { position: 0.5; color: "transparent" }
            GradientStop { position: 1.0; color: Theme.alpha(Theme.navy, 0.45) }
        }
    }

    // ---- top bar (row 0) ----
    Item {
        id: topbar
        x: 64; y: 0
        width: parent.width - 128
        height: 92
        z: 30

        Row {
            anchors.verticalCenter: parent.verticalCenter
            spacing: 52
            Logo {}
            // Kids mode is plain to see from across the room (the kids screen proper is the next stage).
            Rectangle {
                visible: home.kids
                anchors.verticalCenter: parent.verticalCenter
                height: 38; width: kidsChip.implicitWidth + 34; radius: 19
                color: "#ffd23f"
                Text { id: kidsChip; anchors.centerIn: parent; text: "Детский режим"; color: "#2a1d00"
                       font.family: Theme.font; font.pixelSize: 17; font.weight: 800 }
            }
            Row {
                anchors.verticalCenter: parent.verticalCenter
                spacing: 30
                Repeater {
                    model: home.navLabels
                    delegate: Item {
                        required property int index
                        required property string modelData
                        readonly property bool active: home.section === home.navKeys[index]
                        readonly property bool foc: home.isFoc(0, index)
                        width: lblNav.implicitWidth
                        height: 40
                        scale: Settings.reduceMotion ? 1 : foc && !active ? 1.06 : 1.0
                        Behavior on scale { NumberAnimation { duration: Theme.motionMs(180) } }
                        Text {
                            id: lblNav
                            anchors.verticalCenter: parent.verticalCenter
                            text: parent.modelData
                            font.family: Theme.font
                            font.pixelSize: 19
                            font.weight: parent.active ? 800 : 600
                            color: (parent.active || parent.foc) ? Theme.text1 : Theme.text3
                        }
                        Rectangle {
                            visible: parent.active || parent.foc
                            anchors.left: parent.left; anchors.right: parent.right
                            anchors.bottom: parent.bottom; anchors.bottomMargin: 4
                            height: 3; radius: 2
                            color: parent.active ? Theme.accent : Qt.rgba(1, 1, 1, 0.4)
                        }
                        MouseArea {
                            anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                            onEntered: dpad.set(0, parent.index)
                            onClicked: { home.section = home.navKeys[parent.index]; dpad.set(0, parent.index); if (home.section === "apps") Launcher.refresh() }
                        }
                    }
                }
                // Public app update (nav index navKeys.length when present): label doubles as the progress/status line.
                Rectangle {
                    visible: home.updaterOn
                    anchors.verticalCenter: parent.verticalCenter
                    width: updText.implicitWidth + 34; height: 42; radius: 21
                    color: Updater.busy ? Theme.alpha(Theme.accent, 0.20) : Qt.rgba(1, 1, 1, 0.06)
                    border.color: home.isFoc(0, home.navKeys.length) ? Theme.accent : Qt.rgba(1, 1, 1, 0.14)
                    scale: Settings.reduceMotion ? 1 : home.isFoc(0, home.navKeys.length) ? 1.06 : 1.0
                    Behavior on scale { NumberAnimation { duration: Theme.motionMs(180) } }
                    Text {
                        id: updText
                        anchors.centerIn: parent
                        text: Updater.actionLabel
                        font.family: Theme.font; font.pixelSize: 17; font.weight: 700
                        color: home.isFoc(0, home.navKeys.length) ? Theme.accent : Theme.text2
                    }
                    MouseArea {
                        anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                        onEntered: dpad.set(0, home.navKeys.length)
                        onClicked: Updater.update()
                    }
                }
            }
        }

        Row {
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            spacing: 14

            // search box (index searchIdx)
            Rectangle {
                height: 52; width: 360; radius: 999
                color: Qt.rgba(1, 1, 1, 0.07)
                border.color: home.isFoc(0, home.searchIdx) ? Theme.accent : Qt.rgba(1, 1, 1, 0.10)
                scale: Settings.reduceMotion ? 1 : home.isFoc(0, home.searchIdx) ? 1.06 : 1.0
                Behavior on scale { NumberAnimation { duration: Theme.motionMs(180) } }
                Row {
                    anchors.left: parent.left; anchors.leftMargin: 18
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 12
                    Glyph { name: "search"; size: 20; color: home.isFoc(0, home.searchIdx) ? Theme.accent : Theme.text3; anchors.verticalCenter: parent.verticalCenter }
                    Text { text: "Поиск тайтлов, актёров…"; color: Theme.text3; font.family: Theme.font; font.pixelSize: 16; anchors.verticalCenter: parent.verticalCenter }
                }
                MouseArea { anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onEntered: dpad.set(0, home.searchIdx); onClicked: home.openSearch() }
            }
            // settings gear (index gearIdx) — not in kids mode
            Rectangle {
                visible: home.gearOn
                width: 52; height: 52; radius: 999
                color: Qt.rgba(1, 1, 1, 0.07)
                border.color: home.isFoc(0, home.gearIdx) ? Theme.accent : Qt.rgba(1, 1, 1, 0.10)
                scale: Settings.reduceMotion ? 1 : home.isFoc(0, home.gearIdx) ? 1.06 : 1.0
                Behavior on scale { NumberAnimation { duration: Theme.motionMs(180) } }
                Glyph { name: "settings"; size: 22; color: home.isFoc(0, home.gearIdx) ? Theme.accent : Theme.text2; anchors.centerIn: parent }
                MouseArea { anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onEntered: dpad.set(0, home.gearIdx); onClicked: home.openSettings() }
            }
            // The profile button (index profileIdx). The avatar that used to sit here opened Settings like
            // the gear; this one is who is watching: the grown-up's initial, or «Взрослым» in kids mode.
            Rectangle {
                readonly property bool foc: home.isFoc(0, home.profileIdx)
                height: 52; width: home.kids ? kidsLbl.implicitWidth + 64 : 52
                radius: home.kids ? 999 : 14
                color: home.kids ? Qt.rgba(1, 1, 1, 0.05) : Theme.navy
                border.color: foc ? Theme.accent : Qt.rgba(1, 1, 1, home.kids ? 0.14 : 0.10)
                border.width: foc ? 2 : 1
                scale: Settings.reduceMotion ? 1 : foc ? 1.06 : 1.0
                Behavior on scale { NumberAnimation { duration: Theme.motionMs(180) } }
                Text {
                    visible: !home.kids
                    anchors.centerIn: parent
                    text: String(KidsMode.adultName).charAt(0).toUpperCase()
                    color: Theme.text1
                    font.family: Theme.font; font.pixelSize: 22; font.weight: 800
                }
                Row {
                    visible: home.kids
                    anchors.centerIn: parent
                    spacing: 8
                    Glyph { name: "lock"; size: 18; color: parent.parent.foc ? Theme.accent : Theme.text3; anchors.verticalCenter: parent.verticalCenter }
                    Text { id: kidsLbl; text: "Взрослым"; color: parent.parent.foc ? Theme.text1 : Theme.text3
                           font.family: Theme.font; font.pixelSize: 16; font.weight: 600; anchors.verticalCenter: parent.verticalCenter }
                }
                MouseArea { anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                            onEntered: dpad.set(0, home.profileIdx); onClicked: home.openProfile() }
            }
        }
    }

    ProfileMenu {
        id: profileMenu
        anchors.fill: parent
        onEnterKids: KidsMode.enter()
        onSetupKids: pinPad.open("setup")
        onSettingsKids: home.openKidsSettings()
    }
    PinPad {
        id: pinPad
        anchors.fill: parent
    }
    HoldMenu {
        id: holdMenu
        anchors.fill: parent
    }

    // ---- a long OK: the menu around the card (HoldMenu; the owner, 06.11.2026) ----------------------------------------
    // OK on a card used to act on the press. On a card that has a menu it now acts on the RELEASE, and held past
    // okHold.interval it opens the menu instead (that release is then not a click). The top bar, the apps, the music
    // cards — whatever has no menu — act on the press as before. The phone's web remote and Трой's «OK» (remoteKey)
    // send a press with no release: they go straight to dpad.handle, a click as ever.
    property bool _okDown: false        // OK is down on a card: its click waits for the release
    property bool _okUsed: false        // the hold opened the menu: swallow the release
    Timer { id: okHold; interval: 550; onTriggered: home._okHeld() }
    function _isOk(k) { return k === Qt.Key_Return || k === Qt.Key_Enter || k === Qt.Key_Select }
    function _okHeld() {
        if (!home._okDown) return
        home._okDown = false
        home._okUsed = true
        if (!home.openHoldMenu()) home.activate(dpad.r, dpad.c)   // nothing to offer after all: the click
    }
    // What the card at (r, c) is, for the menu: {kind: "continue" | "title" | "yt", card}, or null — no menu there.
    function _cardAt(r, c) {
        if (r <= 0) return null
        if (section === "home") {
            if (r === 1 && hasFeatured) return {kind:"title",card:featured}
            var band = displayShelves[r - 2]
            if (!band) return null
            var card = band.key === "_continue" ? homeContinueList[c] : band.cards[c]
            return card ? {kind:band.key === "_continue" ? "continue" : "title",card:card,band:band} : null
        }
        if (section === "movies" || section === "series") {
            var tr = tabRows[r - 1]
            return (tr && tr.list[c]) ? { kind: "title", card: tr.list[c] } : null
        }
        if (section === "my") {
            if (r === 1) return continueList[c] ? { kind: "continue", card: continueList[c] } : null
            if (r === 2) return watchlistTitles[c] ? { kind: "title", card: watchlistTitles[c] } : null
            return null
        }
        if (section === "youtube") {
            var yr = ytRows[r - 1], it = yr ? yr.list[c] : null
            return (it && it.kind !== "retry" && it.kind !== "song" && it.kind !== "channel" && it.kind !== "playlist") ? { kind: "yt", card: it } : null
        }
        return null
    }
    function _listAction(id) {
        var on = Watchlist.has(String(id))
        return { dir: "right", icon: on ? "check" : "plus", label: on ? "Убрать из «Моего списка»" : "В «Мой список»",
                 run: function () { Watchlist.toggle(String(id), Catalog.title(String(id))) } }
    }
    // «Смотреть» straight from a poster, without its page: a film from where it was left, a series from the episode
    // to go on with (as the continue row picks it: the next one once this one is watched), else from the first.
    function _playAction(t) {
        if (t.type === "series") {
            var rs = ProgressStore.recentFor(String(t.id), 50, Settings.profileName)
            var last = rs.length > 0 ? rs[0] : null
            if (last && (last.s || 0) > 0) {
                var s = last.s, e = last.e
                if (ProgressStore.isWatched(last)) {
                    var nx = Catalog.nextEpisode(String(t.id), s, e)
                    if (nx && nx.e !== undefined) { s = nx.s; e = nx.e }
                }
                return { dir: "up", icon: "play", label: "Смотреть S" + s + ":E" + e,
                         run: function () { home.openPlayer({ id: t.id, s: s, e: e }) } }
            }
            return { dir: "up", icon: "play", label: "Смотреть с 1-й серии", run: function () { home.openPlayer({ id: t.id, s: 1, e: 1 }) } }
        }
        return { dir: "up", icon: "play", label: "Смотреть", run: function () { home.openPlayer({ id: t.id }) } }
    }
    function _holdActions(x) {
        if (x && x.card && x.card.id === "_disk_status") return []
        var a = [], c = x.card
        if (x.kind === "continue") {
            var isSer = c.type === "series" || (c.s || 0) > 0
            a.push({ dir: "up", icon: "listPlus", label: isSer ? "О сериале" : "О фильме", run: function () { home.openTitle(c.id) } })
            a.push({ dir: "down", icon: "trash", label: "Убрать из «Продолжить»", danger: true,
                     run: function () { home.hideContinue(c) } })
            if ((c.progress || 0) > 0.01)
                a.push({ dir: "left", icon: "rotateCcw", label: isSer ? "Серию сначала" : "Сначала",
                         run: function () { var e = Object.assign({}, c); e.fromStart = true; home.openPlayer(e) } })
            if (!home.kids) a.push(home._listAction(c.id))
        } else if (x.kind === "title") {
            if (home.section === "home" && !home.kids && x.band && ["myfiles","recent_local","_music"].indexOf(x.band.key)<0) {
                a.push({dir:"left",icon:"info",label:"Почему здесь?",run:function(){home.explainShelf(x.band)}})
                a.push({ dir: "down", icon: "close", label: "Не предлагать", run: function () { Watchlist.dismiss(String(c.id)) } })
            }
            if (c._missing)
                a.push({dir:"up",icon:"search",label:"Найти снова",run:function(){
                    const title = c.title || c.origTitle || ""
                    if (title) home.openSearchWith(title + (Number(c.year)>0 ? " " + c.year : ""))
                }})
            if (c.available !== false) a.push(home._playAction(c))
            if (!home.kids) a.push(home._listAction(c.id))
        } else if (x.kind === "yt") {
            a.push({ dir: "up", icon: "play", label: "Смотреть", run: function () { home.openYouTube(c) } })
            if (c.channelId)
                a.push({ dir: "right", icon: "video", label: "Канал",
                         run: function () { home.openYouTube({ kind: "channel", id: c.channelId, title: c.channel || "" }) } })
        }
        return a
    }
    // The card item under the ring (a strip's delegate), for where to draw the menu.
    function _stripCard(it, idx, depth) {
        if (!it || depth > 6) return null
        if (it.isCardStrip === true) return it.itemAtIndex(idx)
        for (var i = 0; i < it.children.length; i++) {
            var f = home._stripCard(it.children[i], idx, depth + 1)
            if (f) return f
        }
        return null
    }
    function _focusedCardItem() {
        for (var i = 0; i < contentCol.children.length; i++) {
            var ch = contentCol.children[i]
            if (ch.visible && ch.blockRow === dpad.r) return home._stripCard(ch, dpad.c, 0)
        }
        return null
    }
    function openHoldMenu() {
        var x = home._cardAt(dpad.r, dpad.c)
        if (x === null) return false
        var acts = home._holdActions(x)
        if (acts.length === 0) return false
        var it = home._focusedCardItem()
        var rc = it ? it.mapToItem(home, 0, 0, it.width, it.height) : Qt.rect(home.width / 2 - 200, home.height / 2 - 120, 400, 240)
        DebugRelay.log("home: hold menu on " + x.kind + " " + String(x.card.id || "") + " (" + acts.length + " actions)")
        return holdMenu.open(Qt.rect(rc.x, rc.y, rc.width, rc.height), acts)
    }
    // «Убрать из «Продолжить»»: the row is rebuilt by ProgressStore.entryChanged; the ring stays on the row, or
    // moves to the next one when this was the last card.
    function hideContinue(c) {
        ProgressStore.hideFromContinue(String(c.id), Settings.profileName)
        home.syncHidden()
        Qt.callLater(function () {
            var rs = home.rowLens()
            if (rs[dpad.r] > 0) { dpad.set(dpad.r, dpad.c); return }
            var n = dpad.nextRow(rs, dpad.r, 1)
            if (n === dpad.r) n = dpad.nextRow(rs, dpad.r, -1)
            dpad.set(n, 0)
            home.lastInput = "key"
            home.scrollToRow(true)
        })
    }

    // ---- scrollable content ----
    Flickable {
        id: flick
        anchors.left: parent.left; anchors.leftMargin: 64
        anchors.right: parent.right
        anchors.top: topbar.bottom; anchors.topMargin: 14
        anchors.bottom: parent.bottom
        contentWidth: width
        contentHeight: contentCol.height + 80
        clip: true
        interactive: false            // wheel is handled by the WheelHandler (one row per notch); no free-flick
        // No animation on contentY on purpose. Sliding the viewport for 420 ms means repainting every
        // poster in view on every frame of it, and this TV's GPU does not keep up — the "smooth"
        // scroll arrived as a stutter, which is worse than no movement at all. Category changes now
        // land instantly. (The focus lift on the cards, Poster.qml/ContinueCard.qml, still animates —
        // that is two rectangles, not the whole shelf column.)

        Column {
            id: contentCol
            width: flick.width - 64
            spacing: 0
            onPositioningComplete: home._placeShelves()

            // ===== HOME =====
            // hero (row 1) — gated by home.showHero (currently off, see the property's comment)
            Item {
                property int blockRow: 1
                visible: home.section === "home" && home.showHero
                width: parent.width
                height: visible ? 432 + 40 : 0

                Rectangle {
                    width: parent.width; height: 432; radius: 22; clip: true
                    border.color: Qt.rgba(1, 1, 1, 0.06)
                    ArtRect { anchors.fill: parent; c0: home.featured.g0; c1: home.featured.g1; angle: home.featured.ga + 12; grain: 0.07; vignette: 0.22; posterUrl: home._heroLandscape !== "" ? home._heroLandscape : (home.featured.poster !== undefined ? home.featured.poster : "") }
                    Rectangle {
                        anchors.fill: parent
                        gradient: Gradient {
                            orientation: Gradient.Horizontal
                            GradientStop { position: 0.0; color: Qt.rgba(0.035, 0.039, 0.063, 0.92) }
                            GradientStop { position: 0.42; color: Qt.rgba(0.035, 0.039, 0.063, 0.5) }
                            GradientStop { position: 0.78; color: "transparent" }
                        }
                    }
                    Column {
                        anchors.left: parent.left; anchors.leftMargin: 52
                        anchors.verticalCenter: parent.verticalCenter
                        width: 620
                        spacing: 16
                        Row {
                            spacing: 12
                            Text { text: home.featured.type === "series" ? (home._isNewSeason ? "СЕРИАЛ · НОВЫЙ СЕЗОН" : "СЕРИАЛ") : "ФИЛЬМ"; color: Theme.accent; font.family: Theme.font; font.weight: 800; font.pixelSize: 13; font.letterSpacing: 1.8 }
                            Text { text: home.featured.year; color: Theme.text2; font.family: Theme.font; font.weight: 600; font.pixelSize: 14; anchors.verticalCenter: parent.verticalCenter }
                        }
                        Text { text: home.featured.title; color: "#f6f8fc"; font.family: Theme.font; font.weight: 800; font.pixelSize: 58; font.letterSpacing: -1.7 }
                        Text {
                            width: 560
                            text: (home.featured.desc !== undefined ? home.featured.desc.split(".")[0] + "." : "")
                            color: Theme.text2; font.family: Theme.font; font.weight: 500; font.pixelSize: 18; lineHeight: 1.35
                            wrapMode: Text.WordWrap; maximumLineCount: 3; elide: Text.ElideRight
                        }
                        Row {
                            spacing: 14
                            Btn {
                                variant: "primary"; icon: "play"
                                text: home.featuredPlayable ? "Смотреть" : "Недоступно"
                                opacity: home.featuredPlayable ? 1.0 : 0.45
                                focused: home.isFoc(1, 0)
                                onHoverEntered: home.hoverFocus(1, 0)
                                onClicked: home.pick(1, 0, function () { if (home.featuredPlayable) home.openPlayer({ id: home.featured.id, s: 1, e: 1 }) })
                            }
                            Btn {
                                variant: "secondary"; icon: "chevronRight"; text: "Подробнее"; focused: home.isFoc(1, 1)
                                onHoverEntered: home.hoverFocus(1, 1)
                                onClicked: home.pick(1, 1, function () { if (home.hasFeatured) home.openTitle(home.featured.id) })
                            }
                        }
                    }
                }
            }

            // continue (row 2) — hidden when there's nothing to resume (fresh user). Dpad.nextRow
            // then skips this zero-length row so navigation never lands on an empty shelf.
            // poster rows (row 3+). The Repeater builds every shelf, but each shelf's posters are
            // only instantiated while the shelf is near the viewport: ~20 rows × ~12 cards meant
            // ~250 live poster items (each with its own gradient canvas + textures) fighting for the
            // GUI thread on a TV box. The reserved height keeps the column from jumping as strips
            // load and unload. «Near» is judged only once the Column has placed the shelf (`placed`,
            // _placeShelves), and the strip is built a slice per frame unless the remote is on its row
            // (_asyncStrip) — the same for every tab below. `index >= 0`: a delegate on its way out (its row
            // removed) has index −1, i.e. blockRow 2 here and 0 — the nav row — on the tabs, where the remote
            // usually is: leaving the music tab built every one of its strips synchronously on the way out.
            Repeater {
                model: home.section === "home" ? shelfModel : []
                delegate: Shelf {
                    id: shelfItem
                    required property var shelf          // ShelfModel's one role: {key, sig, label}; the cards are in _homeCards
                    required property int index
                    property int blockRow: 2 + index
                    property bool placed: false
                    readonly property var rowData: shelfItem.shelf.key === "_continue" ? home.homeContinueList : home._listOf(home._homeCards,shelfItem.shelf)
                    readonly property bool nearView: placed && shelfItem.y + shelfItem.height > flick.contentY - flick.height
                                                  && shelfItem.y < flick.contentY + flick.height * 2
                    visible: rowData.length > 0
                    width: contentCol.width
                    title: shelf.label
                    Loader {
                        width: parent.width; height: active ? Math.round(432*9/16) : 0
                        active: shelfItem.shelf.key === "_continue"; visible: active
                        sourceComponent: ContinueStrip {
                            objectName:"home-continue"; width: shelfItem.width; model: homeResumeModel
                            focusedIndex: dpad.r === shelfItem.blockRow ? dpad.c : -1
                            onActivated: (i) => home.pick(shelfItem.blockRow, i, function() { home.activate(shelfItem.blockRow,i) })
                            onHovered: (i) => home.hoverFocus(shelfItem.blockRow,i)
                        }
                    }
                    Btn {
                        visible: shelfItem.shelf.key === "_disk_status"
                        text: "Проверить папку"
                        focused: dpad.r === shelfItem.blockRow
                        onHoverEntered: home.hoverFocus(shelfItem.blockRow, 0)
                        onClicked: Wanted.checkDisk()
                    }
                    Loader {
                        visible: shelfItem.shelf.key !== "_disk_status" && shelfItem.shelf.key !== "_continue"
                        width: parent.width
                        height: visible ? Math.round(232 * 1.5) : 0
                        active: visible && shelfItem.index >= 0 && (shelfItem.nearView || dpad.r === shelfItem.blockRow)
                        asynchronous: home._asyncStrip(shelfItem.index, shelfItem.blockRow)
                        sourceComponent: PosterStrip {
                            width: shelfItem.width
                            model: shelfItem.rowData
                            focusedIndex: dpad.r === shelfItem.blockRow ? dpad.c : -1
                            onActivated: (i) => home.pick(shelfItem.blockRow, i, function () { home.activate(shelfItem.blockRow,i) })
                            onHovered: (i) => home.hoverFocus(shelfItem.blockRow, i)
                        }
                    }
                }
            }

            // ===== MOVIES / SERIES ===== (Все + Топ + genre category shelves, all from the shared tabRows)
            // Lazy like the Home tab's shelves above: a tab of ~10 shelves built every strip (and its
            // first screenful of posters) at once on each switch to it. The strip is created while its
            // shelf is near the viewport or holds the D-pad row; the Loader keeps the strip's height
            // either way, so the column (and scrollToRow's positions) do not move. tabModel holds the
            // shown tab's shelves only (empty on every other tab), as do musicModel and ytModel below.
            Repeater {
                model: tabModel
                delegate: Shelf {
                    id: tabShelf
                    required property var shelf
                    required property int index
                    property int blockRow: 1 + index      // = tabRows[index].row
                    property bool placed: false
                    readonly property var rowList: home._listOf(home._tabCards, shelf)
                    readonly property bool nearView: placed && tabShelf.y + tabShelf.height > flick.contentY - flick.height
                                                  && tabShelf.y < flick.contentY + flick.height * 2
                    width: contentCol.width
                    title: shelf.label
                    Loader {
                        width: parent.width
                        height: Math.round(232 * 1.5)
                        active: tabShelf.index >= 0 && (tabShelf.nearView || dpad.r === tabShelf.blockRow)
                        asynchronous: home._asyncStrip(tabShelf.index, tabShelf.blockRow)
                        sourceComponent: PosterStrip {
                            width: tabShelf.width
                            model: tabShelf.rowList
                            focusedIndex: dpad.r === tabShelf.blockRow ? dpad.c : -1
                            onActivated: (i) => home.pick(tabShelf.blockRow, i, function () { if (tabShelf.rowList[i]) home.openTitle(tabShelf.rowList[i].id) })
                            onHovered: (i) => home.hoverFocus(tabShelf.blockRow, i)
                        }
                    }
                }
            }

            // ===== MUSIC ===== (music catalog shelves: YouTube Music + networked/local music + podcasts)
            // Lazy, the same way and for the same reason as the tab shelves above.
            Repeater {
                model: musicModel
                delegate: Shelf {
                    id: musicShelf
                    required property var shelf
                    required property int index
                    property int blockRow: 1 + index      // = musicRows[index].row
                    property bool placed: false
                    readonly property var rowList: home._listOf(home._musicCards, shelf)
                    readonly property bool nearView: placed && musicShelf.y + musicShelf.height > flick.contentY - flick.height
                                                  && musicShelf.y < flick.contentY + flick.height * 2
                    width: contentCol.width
                    title: shelf.label
                    Loader {
                        width: parent.width
                        height: Math.round(232 * 1.5)
                        active: musicShelf.index >= 0 && (musicShelf.nearView || dpad.r === musicShelf.blockRow)
                        asynchronous: home._asyncStrip(musicShelf.index, musicShelf.blockRow)
                        // The strip's cards as a model of their own, like a YouTube row's: the shelf the history changes
                        // — «Недавно слушали» gaining the collection just played — takes one new card at the front
                        // instead of rebuilding every card it shows (on the way back from the music player).
                        sourceComponent: PosterStrip {
                            width: musicShelf.width
                            readonly property var cards: musicShelf.rowList
                            onCardsChanged: musicCards.apply(cards)
                            Component.onCompleted: musicCards.apply(cards)
                            model: ShelfModel { id: musicCards }      // one role: the delegate's modelData is the card
                            focusedIndex: dpad.r === musicShelf.blockRow ? dpad.c : -1
                            onActivated: (i) => home.pick(musicShelf.blockRow, i, function () { home.openMusicCard(musicShelf.rowList[i]) })
                            onHovered: (i) => home.hoverFocus(musicShelf.blockRow, i)
                        }
                    }
                }
            }

            // ===== YOUTUBE ===== (subscriptions + the home feed; 16:9 cards, the next page at a row's end)
            // Lazy like the shelves above (it built all ~11 rows' strips at once when the feed arrived). A row's
            // cards are a ShelfModel of their own: its next page (nearEnd → ytFeed.moreOf) arrives as inserts at
            // the end, and the strip keeps its cards, its scroll and the ring where they are. With a new array the
            // strip was rebuilt — and before 04.11.2026 the whole tab — with the ring at the end of the row, which
            // asked for the next page again: page after page for as long as the ring stayed there.
            Repeater {
                model: ytModel
                delegate: Shelf {
                    id: ytShelf
                    required property var shelf
                    required property int index
                    property int blockRow: 1 + index      // = ytRows[index].row
                    property bool placed: false
                    readonly property var rowList: home._listOf(home._ytCards, shelf)
                    readonly property bool nearView: placed && ytShelf.y + ytShelf.height > flick.contentY - flick.height
                                                  && ytShelf.y < flick.contentY + flick.height * 2
                    width: contentCol.width
                    title: shelf.label
                    Loader {
                        width: parent.width
                        height: Math.round(384 * 9 / 16) + 96 + 24   // YtStrip's own height
                        active: ytShelf.index >= 0 && (ytShelf.nearView || dpad.r === ytShelf.blockRow)
                        asynchronous: home._asyncStrip(ytShelf.index, ytShelf.blockRow)
                        sourceComponent: YtStrip {
                            width: ytShelf.width
                            readonly property var cards: ytShelf.rowList
                            onCardsChanged: ytCards.apply(cards)
                            Component.onCompleted: ytCards.apply(cards)
                            model: ShelfModel { id: ytCards }      // one role: the delegate's modelData is the card
                            focusedIndex: dpad.r === ytShelf.blockRow ? dpad.c : -1
                            onActivated: (i) => home.pick(ytShelf.blockRow, i, function () { home.openYtCard(ytShelf.rowList[i]) })
                            onHovered: (i) => home.hoverFocus(ytShelf.blockRow, i)
                            onNearEnd: home.ytFeed.moreOf(ytShelf.shelf.key)
                        }
                    }
                }
            }
            // «YouTube» with nothing to show: loading, no account on the PC, or the gateway's error.
            Item {
                visible: home.section === "youtube" && home.ytRows.length === 0
                width: parent.width
                height: 360
                Column {
                    anchors.centerIn: parent
                    spacing: 14
                    Rectangle {
                        anchors.horizontalCenter: parent.horizontalCenter
                        width: 88; height: 88; radius: 24
                        color: Qt.rgba(1, 1, 1, 0.05); border.color: Qt.rgba(1, 1, 1, 0.1)
                        Glyph { name: "video"; size: 38; color: Theme.text3; anchors.centerIn: parent }
                    }
                    Text {
                        anchors.horizontalCenter: parent.horizontalCenter
                        text: home.ytFeed.phase === "signedOut" ? "Лента YouTube появится после входа"
                            : home.ytFeed.phase === "error" ? "YouTube не загрузился" : "Загружаю YouTube…"
                        color: Theme.text1; font.family: Theme.font; font.weight: 800; font.pixelSize: 24
                    }
                    Text {
                        anchors.horizontalCenter: parent.horizontalCenter
                        width: 560; horizontalAlignment: Text.AlignHCenter; wrapMode: Text.WordWrap
                        visible: text !== ""
                        text: home.ytFeed.phase === "signedOut"
                              ? "На ПК не настроен аккаунт YouTube. Поиск работает и без него — кнопка «Поиск» вверху."
                              : home.ytFeed.phase === "error" ? home.ytFeed.error : ""
                        color: Theme.text3; font.family: Theme.font; font.weight: 500; font.pixelSize: 16; lineHeight: 1.35
                    }
                }
            }

            // ===== MY =====
            Shelf {
                property int blockRow: 1
                visible: home.section === "my" && home.continueList.length > 0
                width: parent.width
                title: "Продолжить просмотр"
                ContinueStrip {
                    width: parent.width
                    objectName:"my-continue"
                    model: home.section === "my" ? continueModel : null
                    focusedIndex: (home.section === "my" && dpad.r === 1) ? dpad.c : -1
                    onActivated: (i) => home.pick(1, i, function () { if (home.continueList[i]) home.openContinue(home.continueList[i]) })
                    onHovered: (i) => home.hoverFocus(1, i)
                }
            }

            // "Мой список" (watchlist, row 2 in "my")
            Shelf {
                property int blockRow: 2
                visible: home.section === "my" && home.watchlistTitles.length > 0
                width: parent.width
                title: "Мой список"
                PosterStrip {
                    width: parent.width
                    model: home.section === "my" ? home.watchlistTitles : []
                    focusedIndex: dpad.r === 2 ? dpad.c : -1
                    onActivated: (i) => home.pick(2, i, function () { if (home.watchlistTitles[i]) home.openSaved(home.watchlistTitles[i]) })
                    onHovered: (i) => home.hoverFocus(2, i)
                }
            }

            // «Желаемое» (row 3 in "my"): what no source carries; a card opens the HDD-download screen.
            Shelf {
                property int blockRow: 3
                visible: home.section === "my" && home.wantedTitles.length > 0
                width: parent.width
                title: Wanted.activeCount > 0 ? ("Желаемое · качается на HDD: " + Wanted.activeCount) : "Желаемое"
                PosterStrip {
                    width: parent.width
                    model: home.section === "my" ? home.wantedTitles : []
                    focusedIndex: dpad.r === 3 ? dpad.c : -1
                    onActivated: (i) => home.pick(3, i, function () { if (home.wantedTitles[i]) home.openWanted(home.wantedTitles[i].id) })
                    onHovered: (i) => home.hoverFocus(3, i)
                }
            }


            // ===== APPS ===== (rows 1..: the grid, appCols tiles a row)
            Repeater {
                model: home.section === "apps" ? home.appRowCount : 0
                delegate: Item {
                    id: appRow
                    required property int index
                    property int blockRow: 1 + index
                    width: contentCol.width
                    height: 236
                    Row {
                        y: 18
                        spacing: 28
                        Repeater {
                            model: Math.min(home.appCols, Launcher.apps.length - appRow.index * home.appCols)
                            delegate: Item {
                                id: tileItem
                                required property int index
                                readonly property var app: home.appAt(appRow.index, index)
                                readonly property bool foc: home.isFoc(appRow.blockRow, index)
                                width: 262; height: 200
                                scale: Settings.reduceMotion ? 1 : foc ? 1.08 : 1.0
                                z: foc ? 2 : 1
                                Behavior on scale { NumberAnimation { duration: Theme.motionMs(180); easing.type: Easing.OutCubic } }
                                Rectangle {
                                    id: tileBox
                                    width: parent.width; height: 148; radius: 18; clip: true
                                    color: Qt.rgba(1, 1, 1, 0.06)
                                    border.width: tileItem.foc ? 3 : 1
                                    border.color: tileItem.foc ? Theme.accent : Qt.rgba(1, 1, 1, 0.08)
                                    Image {
                                        anchors.fill: tileItem.app && tileItem.app.banner ? parent : undefined
                                        anchors.centerIn: tileItem.app && tileItem.app.banner ? undefined : parent
                                        width: tileItem.app && tileItem.app.banner ? parent.width : 96
                                        height: tileItem.app && tileItem.app.banner ? parent.height : 96
                                        source: tileItem.app ? tileItem.app.tileUrl : ""
                                        fillMode: Image.PreserveAspectFit
                                        asynchronous: true
                                        smooth: true
                                    }
                                }
                                Text {
                                    anchors.top: tileBox.bottom; anchors.topMargin: 12
                                    width: parent.width; horizontalAlignment: Text.AlignHCenter; elide: Text.ElideRight
                                    text: tileItem.app ? tileItem.app.label : ""
                                    color: tileItem.foc ? Theme.text1 : Theme.text2
                                    font.family: Theme.font; font.pixelSize: 18; font.weight: tileItem.foc ? 700 : 500
                                }
                                MouseArea {
                                    anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                                    onEntered: home.hoverFocus(appRow.blockRow, tileItem.index)
                                    onClicked: if (tileItem.app) Launcher.launch(tileItem.app.pkg)
                                }
                            }
                        }
                    }
                }
            }
            Item {
                visible: home.section === "apps" && Launcher.apps.length === 0
                width: parent.width
                height: 300
                Text {
                    anchors.centerIn: parent
                    text: "Собираю список приложений…"
                    color: Theme.text3; font.family: Theme.font; font.pixelSize: 22
                }
            }

            // «Музыка» empty state — no music shelf in the catalog. A blank tab reads as a broken one: on
            // 2026-10-16 the gateway was still serving a catalog cached before YouTube Music existed, and
            // the tab just showed nothing. Say what is missing and what brings it back.
            Item {
                visible: home.section === "music" && home.musicRows.length === 0
                width: parent.width
                height: 360
                Column {
                    anchors.centerIn: parent
                    spacing: 14
                    Rectangle {
                        anchors.horizontalCenter: parent.horizontalCenter
                        width: 88; height: 88; radius: 24
                        color: Qt.rgba(1, 1, 1, 0.05); border.color: Qt.rgba(1, 1, 1, 0.1)
                        Glyph { name: "audioLines"; size: 38; color: Theme.text3; anchors.centerIn: parent }
                    }
                    Text {
                        anchors.horizontalCenter: parent.horizontalCenter
                        text: UmediaDirect.active ? "Музыка играет через шлюз на ПК" : "Музыки пока нет"
                        color: Theme.text1; font.family: Theme.font; font.weight: 800; font.pixelSize: 24
                    }
                    Text {
                        anchors.horizontalCenter: parent.horizontalCenter
                        width: 520; horizontalAlignment: Text.AlignHCenter; wrapMode: Text.WordWrap
                        text: UmediaDirect.active
                              ? "Шлюз сейчас недоступен — полки YouTube Music вернутся вместе с ним."
                              : "В каталоге шлюза ещё нет музыкальных полок. Настройки → «Обновить каталог» соберёт его заново — это занимает несколько минут."
                        color: Theme.text3; font.family: Theme.font; font.weight: 500; font.pixelSize: 16; lineHeight: 1.35
                    }
                }
            }

            // "Моё" empty state — nothing watched and nothing saved (friendly hint instead of empty shelves).
            Item {
                visible: home.section === "my" && home.continueList.length === 0 && home.watchlistTitles.length === 0
                         && home.wantedTitles.length === 0
                width: parent.width
                height: 360
                Column {
                    anchors.centerIn: parent
                    spacing: 14
                    Rectangle {
                        anchors.horizontalCenter: parent.horizontalCenter
                        width: 88; height: 88; radius: 24
                        color: Qt.rgba(1, 1, 1, 0.05); border.color: Qt.rgba(1, 1, 1, 0.1)
                        Glyph { name: "play"; size: 38; color: Theme.text3; anchors.centerIn: parent }
                    }
                    Text {
                        anchors.horizontalCenter: parent.horizontalCenter
                        text: "Здесь будет то, что вы смотрите"
                        color: Theme.text1; font.family: Theme.font; font.weight: 800; font.pixelSize: 24
                    }
                    Text {
                        anchors.horizontalCenter: parent.horizontalCenter
                        width: 460; horizontalAlignment: Text.AlignHCenter; wrapMode: Text.WordWrap
                        text: "Начните смотреть фильм или сериал — он появится в этом разделе, чтобы продолжить с того же места."
                        color: Theme.text3; font.family: Theme.font; font.weight: 500; font.pixelSize: 16; lineHeight: 1.35
                    }
                }
            }
        }
    }
    Rectangle {
        visible: home.whyText !== ""; z: 450; color: Theme.bgOverlay; radius: 16
        width: whyLabel.implicitWidth + 48; height: 66
        anchors.horizontalCenter: parent.horizontalCenter; anchors.bottom: parent.bottom; anchors.bottomMargin: 48
        Text { id: whyLabel; anchors.centerIn: parent; text: home.whyText; color: Theme.text1; font.family: Theme.font; font.pixelSize: 22 }
    }

    Rectangle {
        anchors.centerIn: parent
        width: Math.min(parent.width - 80, 740); height: 112; radius: 16; color: "#18243b"; z: 12
        visible: (Catalog.origin === "unet-loading" || Catalog.origin === "unet-error")
        Text { anchors.centerIn: parent; width: parent.width - 48; wrapMode: Text.Wrap
            horizontalAlignment: Text.AlignHCenter; color: "#f4f6fc"; font.pixelSize: 22
            text: Catalog.origin === "unet-loading" ? "Загружаем фильмы и сериалы из Unet…"
                : "Каталог Unet не ответил. Проверьте сеть телевизора. Повторим через минуту."
        }
    }
    Connections {
        target: Updater
        function onUpdateNotice(message) {
            if (home.visible && !home.kids) {
                updateMessage.text = message
                updateMessageTimer.restart()
            }
        }
    }
    Timer { id: updateMessageTimer; interval: 6500 }
    Rectangle {
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom; anchors.bottomMargin: 48
        width: Math.min(parent.width - 96, 900); height: updateMessage.implicitHeight + 28
        color: Theme.bgBase; radius: 14; border.color: Theme.text3; z: 15
        visible: updateMessageTimer.running && home.visible && !home.kids
        Text {
            id: updateMessage; width: parent.width - 40; anchors.centerIn: parent
            color: Theme.text1; font.family: Theme.font; font.pixelSize: 20
            horizontalAlignment: Text.AlignHCenter; wrapMode: Text.Wrap
        }
    }
}
