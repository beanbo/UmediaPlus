pragma ComponentBehavior: Bound
import QtQuick
import App
import "SearchNav.js" as Nav

// Search overlay. Rewritten (2026-09) around two complaints from the TV:
//   «Клава не открывается сразу» — opening search now shows the in-app keyboard docked on the left
//   with the white ring on its first letter, so the very next OK types. On the TV the text field
//   NEVER takes active focus: focus on a TextInput is what raises Android's system IME, which fought
//   the in-app keyboard, ate a Back and hid the results.
//   «После каждого нажатия на букву лагает» — a key press only edits the text; everything else
//   happens in C++ (the `Search` singleton, SearchController) on idle timers, and the result grid
//   is a model that is diffed, never reset, so typing a longer prefix recreates no delegate.
//
// Pieces:
//   Search (C++)      query → results model, live gateway lookup, cache, credits, poster backfill
//   SearchNav.js      pure D-pad geometry (unit-tested by tools/test_search_nav.mjs)
//   KeyboardPane.qml  the on-screen keyboard, one page instantiated at a time
//   SearchCard.qml    the cheap result delegate
// Focus is ONE string, `focKey` ("input", "key:а", "chip:3", "res:<id>" …). Every highlight is a
// compare against a constant string, so a D-pad move re-evaluates a few dozen trivial bindings and
// nothing that depends on the result list. The navigation rows are rebuilt only when the STRUCTURE
// changes (keyboard page, chip rows shown, persons, result count, columns) — never per keystroke.
FocusScope {
    id: ov
    signal close()
    signal openTitle(string id)
    signal openEpisode(string id, int season, int episode)
    // A YouTube card from the «YouTube» row (docs/25-youtube.md): a video, a channel, a playlist.
    signal openYouTube(var item)

    // Writable only so an offscreen test can drive the TV behaviour on a desktop build.
    property bool tvMode: Qt.platform.os === "android"
    readonly property bool voiceOn: Voice.available
    // UMP_SEARCH_TRACE=1: `search-open` / `search-key` timing lines into tv_debug.log / stderr.
    readonly property bool tracing: (typeof initSearchTrace !== "undefined" && initSearchTrace === "1") || Search.trace

    // ---- layout on the 1920×1080 stage -----------------------------------------------------------
    readonly property int topY: 48
    readonly property int paneY: 156
    readonly property int kbX: 64
    readonly property int cellW: 192
    readonly property int cellH: 278
    readonly property int cardH: 258
    readonly property int gridMargin: 8     // keeps the focus ring (5 px outside the card) unclipped
    readonly property int ytCardW: 272      // the YouTube row's cards (16:9)

    // ---- state -------------------------------------------------------------------------------------
    property bool kbOpen: false
    property string kbPage: "ru"
    property bool desktopKbPref: false      // desktop: remembers the ⌨ toggle for the next open
    property string focKey: "input"
    property real wantX: 0                  // remembered column for ↑/↓ (see SearchNav.js)
    property bool _wantStale: true          // focKey was set without a move: recompute wantX lazily
    property int navGen: 0                  // bumped by every user action (key, click, hover)
    property int jumpGen: -1                // navGen at a submit that may move the ring to the results
    property string lastKey: ""             // last keyboard key the ring was on (TV Back returns here)
    property string openedKey: ""           // "res:<id>" of the result a title was opened from
    property int focResIdx: 0               // flat index of the focused result, for the fallback
    property var navRows: []
    property bool _navDirty: false
    property int _resRow0: 0
    property int _resCols: 1

    // ---- YouTube (docs/25-youtube.md) --------------------------------------------------------------
    // One row of YouTube results above the catalog's: asked once the typing has paused (ytTimer) for a
    // query of 3+ letters — the gateway keeps the answer 10 min. Metadata only; a video plays from its page.
    property var ytItems: []
    property string ytQ: ""                 // the query ytItems answer
    readonly property bool ytShown: ytItems.length > 0 && !Search.creditsMode && !ov.qEmpty
    Timer {
        id: ytTimer
        interval: ov.tvMode ? 1100 : 700
        onTriggered: ov.ytFetch()
    }
    function ytSchedule() {
        var q = input.text.trim()
        if (q === ov.ytQ) return
        // Kids mode: no YouTube row (the gateway refuses a kids profile anyway — an older one would not).
        if (q.length < 3 || !YouTube.available || KidsMode.active) {
            ytTimer.stop()
            if (ov.ytItems.length > 0) { ov.ytItems = []; ov.markNav() }
            ov.ytQ = ""
            return
        }
        ytTimer.restart()
    }
    function ytFetch() {
        var q = input.text.trim()
        if (q.length < 3 || q === ov.ytQ) return
        ov.ytQ = q
        YouTube.get("search", { q: q }, function (ok, data) {
            if (q !== input.text.trim()) return          // typed on since: the next answer is coming
            var out = []
            for (var i = 0; ok && data.sections && i < data.sections.length; i++) out = out.concat(data.sections[i].items || [])
            var cards = out.slice(0, 30)
            if (ok && (out.length > 30 || data.next))
                cards.push({kind:"search", id:q, title:"Все результаты YouTube", meta:q})
            ov.ytItems = cards
            ov.markNav()
        })
    }
    onYtShownChanged: ov.markNav()

    readonly property var hints: {
        var revision = Catalog.revision, viewer = Settings.profileName, candidates = Catalog.search("")
        var pool = candidates.filter(function (c) { return c.available !== false && !["ytmusic","music","subsonic","podcast","abs"].includes(c.source) })
        var day = Qt.formatDate(new Date(), "yyyyMMdd") + viewer, offset = 0
        for (var i = 0; i < day.length; i++) offset = (offset * 31 + day.charCodeAt(i)) >>> 0
        var titles = [], genres = []
        for (var n = 0; n < pool.length && (titles.length < 3 || genres.length < 2); n++) {
            var c = pool[(offset + n) % pool.length]
            if (titles.length < 3 && c.title && titles.indexOf(c.title) < 0) titles.push(c.title)
            for (var j = 0; j < (c.genres || []).length && genres.length < 2; j++)
                if (genres.indexOf(c.genres[j]) < 0) genres.push(c.genres[j])
        }
        return {titles:titles, genres:genres}
    }
    readonly property var titleChips: hints.titles
    readonly property var genreChips: hints.genres
    function timeBudget() {
        var budgets = [0,20,40,60,90,120], remaining = {}
        var history = ProgressStore.recentPerTitle(1000, Settings.profileName)
        for (var i = 0; i < history.length; i++) {
            var r = history[i]
            if (!ProgressStore.isWatched(r) && r.durationMs > r.positionMs) {
                remaining[r.id] = Math.ceil((r.durationMs - r.positionMs) / 60000)
            } else if (r.s > 0 && r.e > 0) {
                const next = Catalog.nextEpisode(r.id,r.s,r.e)
                if (next && next.e > 0) {
                    const seconds = Catalog.episodeSeconds(r.id,next.s,next.e)
                    remaining[r.id] = Math.ceil(seconds / 60)
                }
            }
        }
        Search.setTimeBudget(budgets[(budgets.indexOf(Search.minutes)+1) % budgets.length], remaining)
    }
    property string _genreText: ""

    property var recentAll: []
    Connections { target: SearchHistory; function onChanged() { ov.recentAll = SearchHistory.recent(8) } }

    // #9 persons (TMDB): searched on SUBMIT only — never per keystroke, which cleared and refilled the
    // row twice per letter and made the results jump. Keyed by the normalized submitted query; a
    // reply for any other key is stale and dropped.
    property var persons: []
    property string personKey: ""
    property string pickedPerson: ""
    property string pickedName: ""
    property string pendingCredits: ""      // "<personId>|<personKey>" of the credits request in flight
    property bool creditsError: false
    property bool _awaitCredit: false       // Search.resolveCredit asked; creditResolved opens it
    property string _creditKey: ""

    readonly property bool qEmpty: input.text.trim() === ""
    readonly property bool recentShown: qEmpty && !Search.creditsMode && recentShownList.length > 0
    readonly property bool popularShown: qEmpty && !Search.creditsMode
    readonly property bool personsShown: !qEmpty && !Search.creditsMode && persons.length > 0
    readonly property int resCols: Math.max(1, Math.floor(resGrid.width / ov.cellW))
    // «Недавнее» must fit the pane: chips are capped at 220 px (elided), so this many always fit
    // next to the label and «Очистить».
    readonly property int recentFit: Math.max(0, Math.floor((rcol.width - 8 - recentLbl.implicitWidth - 12
                                                             - clearRecentChip.width - 12) / 232))
    readonly property var recentShownList: recentAll.slice(0, recentFit)

    readonly property string headline: Search.creditsMode ? ("Роли · " + Search.creditsTitle)
                                     : Search.browsing ? "Можно начать отсюда"
                                     : ("Результаты · " + Search.count + " · " + Search.label)
    readonly property string busyText: Search.resolving ? "Открываем…"
                                     : ov.pendingCredits !== "" ? "Загружаем роли…"
                                     : (ov._busyShown && !Search.browsing && !Search.creditsMode) ? "Ищем…" : ""
    // «Ищем…» only once a search has been pending for a moment. The local pass answers 60–120 ms after
    // a letter; a label blinking on and off after every key press reads as flicker, not as progress.
    property bool _busyShown: false
    Timer { id: busyTimer; interval: 250; onTriggered: ov._busyShown = Search.pending }

    // Structural changes → rebuild the navigation rows once, later in this event-loop turn.
    onKbOpenChanged: markNav()
    onKbPageChanged: markNav()
    onRecentShownChanged: markNav()
    onRecentShownListChanged: markNav()
    onPopularShownChanged: markNav()
    onPersonsShownChanged: markNav()
    onPersonsChanged: markNav()
    onResColsChanged: markNav()
    onQEmptyChanged: if (qEmpty) { ov.persons = []; ov.personKey = "" }

    // ---- helpers -----------------------------------------------------------------------------------
    function normKey(q) { return String(q).trim().toLowerCase().replace(/ё/g, "е").replace(/\s+/g, " ") }
    function isOk(k) { return k === Qt.Key_Return || k === Qt.Key_Enter || k === Qt.Key_Select }
    function dirOf(k) {
        return k === Qt.Key_Left ? "left" : k === Qt.Key_Right ? "right"
             : k === Qt.Key_Up ? "up" : k === Qt.Key_Down ? "down" : ""
    }
    function isPrintable(e) {
        if (e.text.length === 0) return false
        var c = e.text.charCodeAt(0)
        return c >= 32 && c !== 127 && !(e.modifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier))
    }
    function defaultKey() { return ov.kbOpen ? Nav.firstKey(ov.kbPage) : "input" }
    function lastKeyOr() {
        return (ov.lastKey !== "" && Nav.hasKey(ov.kbPage, ov.lastKey.slice(4))) ? ov.lastKey : Nav.firstKey(ov.kbPage)
    }
    function idOf(row) {
        var m = Search.get(row)
        if (m === undefined || m === null) return ""
        if (m.id !== undefined && m.id !== "") return String(m.id)
        return m.itemId !== undefined ? String(m.itemId) : ""
    }
    function personIndex(id) {
        for (var i = 0; i < ov.persons.length; i++) if (String(ov.persons[i].id) === id) return i
        return -1
    }
    function paneOf(k) {
        if (k.indexOf("key:") === 0) return "left"
        if (k === "input" || k === "mic" || k === "kb" || k === "close") return "top"
        return "right"
    }

    // ---- text editing: always at the caret, never focus-dependent ----------------------------------
    function setText(t) { input.text = t; input.cursorPosition = input.length }
    function insertText(t) {
        if (input.selectedText !== "") input.remove(input.selectionStart, input.selectionEnd)
        var p = input.cursorPosition
        input.insert(p, t)
        input.cursorPosition = p + t.length
    }
    function deleteBack() {
        if (input.selectedText !== "") { input.remove(input.selectionStart, input.selectionEnd); return }
        var p = input.cursorPosition
        if (p <= 0) return
        input.remove(p - 1, p)
        input.cursorPosition = p - 1
    }
    function deleteFwd() {
        if (input.selectedText !== "") { input.remove(input.selectionStart, input.selectionEnd); return }
        var p = input.cursorPosition
        if (p >= input.length) return
        input.remove(p, p + 1)
        input.cursorPosition = p
    }
    // Public: Home's desktop type-to-search and hardware/phone keyboards on the TV.
    function typeText(t) {
        if (t === undefined || t === "") return
        ov.traceBegin()
        ov.navGen++
        ov.disarmIdlePointer()
        ov.insertText(String(t))
        ov.setFocusKey("input", false)
        ov.traceEnd()
    }

    // ---- on-screen keyboard ------------------------------------------------------------------------
    function kbPress(k) {
        ov.traceBegin()
        ov.navGen++
        if (k === "space") ov.insertText(" ")
        else if (k === "back") ov.deleteBack()
        else if (k === "clear") ov.setText("")
        else if (k === "go") ov.submit(true)
        else if (k.indexOf("pg:") === 0) ov.switchPage(k.slice(3))
        else ov.insertText(k)
        ov.traceEnd()
    }
    function switchPage(pg) {
        var old = ov.kbPage
        if (pg === old || Nav.PAGES[pg] === undefined) return
        var onKey = ov.focKey.indexOf("key:") === 0 ? ov.focKey.slice(4) : ""
        ov.kbPage = pg
        // The ring stays on the same spot: «ABC» becomes «АБВ», so a second OK switches back.
        if (onKey !== "") ov.setFocusKey("key:" + Nav.sameSpot(old, onKey, pg), false)
    }
    function toggleKeyboard() {
        ov.kbOpen = !ov.kbOpen
        ov.desktopKbPref = ov.kbOpen
        ov.setFocusKey(ov.kbOpen ? ov.lastKeyOr() : "input", false)
    }

    // ---- submit / open -----------------------------------------------------------------------------
    // Enter, «Искать», voice, a chip or a recent query. `jump`: once the answer is final the ring
    // moves to the first result — but only if the user has not done anything since (B10).
    function submit(jump) {
        var q = input.text
        if (q.trim() === "") return
        ov._genreText = ""
        ov.jumpGen = jump ? ov.navGen : -1
        Search.submit()
        SearchHistory.add(q)
        ov.searchPersons(q)
    }
    function pickQuery(text, genre) {
        if (text === undefined || text === "") return
        ov.navGen++
        ov.setText(text)
        if (genre) {
            ov._genreText = input.text
            ov.jumpGen = ov.navGen
            Search.submit()
        } else {
            ov.submit(true)
        }
    }
    function jumpToResults() {
        if (ov.jumpGen < 0 || ov.jumpGen !== ov.navGen) return
        ov.jumpGen = -1
        if (Search.count <= 0) return
        var id = ov.idOf(0)
        if (id !== "") ov.setFocusKey("res:" + id, true)
    }
    function recordHistory() {
        var q = input.text
        if (q.trim() === "" || q === ov._genreText) return
        SearchHistory.add(q)
    }
    function openResult(row) {
        if (row < 0 || row >= Search.count) return
        var id = ov.idOf(row)
        if (id === "") return
        ov.focResIdx = row
        var chosen = Search.get(row)
        if (chosen.episodeParent) {
            ov.recordHistory(); ov.openedKey = "res:" + id
            ov.openEpisode(chosen.episodeParent, chosen.s, chosen.e)
            return
        }
        if (Search.creditsMode) {
            // A filmography entry is a TMDB card: resolve it to a playable catalog title (or register
            // the card) asynchronously. A repeated OK while that runs is ignored — no double open.
            if (Search.resolving || ov._awaitCredit) return
            ov._awaitCredit = true
            ov._creditKey = "res:" + id
            Search.resolveCredit(row)
            return
        }
        // A filmography still loading is abandoned: the user gave up waiting and opened a result.
        // Its reply would otherwise land while the title page is up and swap the hidden grid for the
        // filmography — Back would then restore «Роли · …» instead of these results (B12).
        ov.dropCredits()
        ov.recordHistory()
        ov.openedKey = "res:" + id
        ov.openTitle(id)
    }

    // ---- persons (TMDB) ----------------------------------------------------------------------------
    function searchPersons(q) {
        if (!Tmdb.enabled) return
        var k = ov.normKey(q)
        if (k.length < 2) return
        if (k === ov.personKey && ov.persons.length > 0) return
        ov.personKey = k
        ov.persons = []
        Tmdb.searchPerson(k, q.trim())
    }
    function selectPerson(id) {
        var i = ov.personIndex(id)
        if (i < 0) return
        var p = ov.persons[i]
        ov.creditsError = false
        ov.pickedPerson = String(p.id)
        ov.pickedName = p.name !== undefined ? p.name : ""
        ov.pendingCredits = String(p.id) + "|" + ov.personKey
        Tmdb.fetchPersonCredits(ov.pendingCredits, p.id)
    }
    function focusCredits() {
        if (!Search.creditsMode) return
        var id = Search.count > 0 ? ov.idOf(0) : ""
        ov.setFocusKey(id !== "" ? "res:" + id : "back", true)
    }
    function leaveCredits() {
        ov._awaitCredit = false
        ov.pendingCredits = ""
        Search.clearCredits()
        ov.setFocusKey(ov.pickedPerson !== "" ? "person:" + ov.pickedPerson : ov.defaultKey(), true)
    }
    // Forget a credits request still in flight and its error line. (Search itself leaves a filmography
    // on the next query, in its local pass — nothing to do for that on the key path.)
    function dropCredits() {
        ov.pendingCredits = ""
        ov.creditsError = false
        ov._awaitCredit = false
    }

    // ---- focus / navigation ------------------------------------------------------------------------
    function setFocusKey(k, scroll) {
        ov.focKey = k
        ov._wantStale = true
        if (k.indexOf("key:") === 0) ov.lastKey = k
        else if (k.indexOf("res:") === 0) {
            var i = Search.indexOfId(k.slice(4))
            if (i >= 0) ov.focResIdx = i
        }
        if (scroll) ov.scrollToFocus()
    }
    function markNav() {
        if (ov._navDirty) return
        ov._navDirty = true
        Qt.callLater(ov.rebuildNav)
    }
    function ensureNav() { if (ov._navDirty) ov.rebuildNav() }
    function rebuildNav() {
        if (!ov._navDirty) return
        ov._navDirty = false
        var rows = [], cells, i, j
        cells = ["input"]
        if (ov.voiceOn) cells.push("mic")
        if (!ov.tvMode) cells.push("kb")
        cells.push("close")
        rows.push({ pane: "top", cells: cells })
        if (ov.kbOpen) {
            var kr = Nav.kbRows(ov.kbPage)
            for (i = 0; i < kr.length; i++) {
                cells = []
                for (j = 0; j < kr[i].length; j++) cells.push("key:" + kr[i][j].k)
                rows.push({ pane: "left", cells: cells })
            }
        }
        if (Search.creditsMode) rows.push({ pane: "right", cells: ["back"] })
        else rows.push({pane:"right", cells:Search.correction && !Search.pending ? ["playable","timeBudget","correct"] : ["playable","timeBudget"]})
        if (ov.recentShown) {
            cells = []
            for (i = 0; i < ov.recentShownList.length; i++) cells.push("recent:" + i)
            cells.push("clearRecent")
            rows.push({ pane: "right", cells: cells })
        }
        if (ov.popularShown) {
            cells = []
            for (i = 0; i < ov.titleChips.length + ov.genreChips.length; i++) cells.push("chip:" + i)
            rows.push({ pane: "right", cells: cells })
        }
        if (ov.personsShown) {
            cells = []
            for (i = 0; i < ov.persons.length; i++) cells.push("person:" + ov.persons[i].id)
            rows.push({ pane: "right", cells: cells })
        }
        if (ov.ytShown) {
            cells = []
            for (i = 0; i < ov.ytItems.length; i++) cells.push("yt:" + i)
            rows.push({ pane: "right", cells: cells })
        }
        // Results: cells are row indices (numbers); "res:<id>" is resolved through Search.indexOfId,
        // so the ring stays on the same TITLE when a late answer reorders the list.
        var cols = ov.resCols, n = Search.count
        ov._resRow0 = rows.length
        ov._resCols = cols
        for (i = 0; i < n; i += cols) {
            cells = []
            for (j = i; j < Math.min(n, i + cols); j++) cells.push(j)
            rows.push({ pane: "right", cells: cells })
        }
        ov.navRows = rows
        ov.reanchor()
    }
    function locate(k) {
        if (k.indexOf("res:") === 0) {
            var i = Search.indexOfId(k.slice(4))
            if (i < 0) return null
            var r = ov._resRow0 + Math.floor(i / ov._resCols)
            var row = ov.navRows[r]
            var c = i % ov._resCols
            if (row === undefined || row.cells[c] !== i) return null
            return { r: r, c: c, idx: i }
        }
        return Nav.find(ov.navRows, k)
    }
    function keyForCell(cell) {
        if (typeof cell === "number") {
            var id = ov.idOf(cell)
            return id !== "" ? "res:" + id : ""
        }
        return cell
    }
    // The ring's control disappeared (a chip row hid, the keyboard closed, the list changed): put it
    // somewhere sensible instead of nowhere (B4). Never touches active focus.
    function reanchor() {
        if (ov._navDirty) { ov.rebuildNav(); return }
        var k = ov.focKey
        var p = ov.locate(k)
        if (p !== null) { if (p.idx !== undefined) ov.focResIdx = p.idx; return }
        var nk = ""
        var first = Search.count > 0 ? ov.idOf(0) : ""
        if (k.indexOf("res:") === 0) {
            if (Search.count > 0) {
                var id = ov.idOf(Math.min(ov.focResIdx, Search.count - 1))
                nk = id !== "" ? "res:" + id : ""
            }
        } else if (k === "clearRecent" || k.indexOf("recent:") === 0 || k.indexOf("chip:") === 0) {
            // Never onto «Очистить» by itself: the next OK would wipe «Недавнее».
            if (ov.recentShown) nk = "recent:0"
            else if (ov.popularShown) nk = "chip:0"
            else if (first !== "") nk = "res:" + first
        } else if (k.indexOf("yt:") === 0) {
            nk = ov.ytShown ? "yt:" + Math.max(0, Math.min(parseInt(k.slice(3)), ov.ytItems.length - 1))
                            : (first !== "" ? "res:" + first : "")
        } else if (k.indexOf("person:") === 0) {
            nk = Search.creditsMode ? "back" : (first !== "" ? "res:" + first : "")
        } else if (k === "back") {
            nk = (ov.pickedPerson !== "" && ov.personsShown && ov.personIndex(ov.pickedPerson) >= 0)
                 ? "person:" + ov.pickedPerson : (first !== "" ? "res:" + first : "")
        }
        if (nk === "" || ov.locate(nk) === null) nk = ov.defaultKey()
        ov.setFocusKey(nk, true)
    }
    function resultsMoved() { if (ov.focKey.indexOf("res:") === 0) Qt.callLater(ov.reanchor) }

    // On-screen rectangle of a navigation cell, in overlay coordinates (see SearchNav.js).
    function cellRect(cell) {
        var p
        if (typeof cell === "number") {
            p = resGrid.mapToItem(ov, 0, 0)
            var cols = Math.max(1, ov._resCols)
            var x0 = p.x + (cell % cols) * ov.cellW - resGrid.contentX
            var y0 = p.y + Math.floor(cell / cols) * ov.cellH - resGrid.contentY
            return { x0: x0, x1: x0 + 172, y0: y0, y1: y0 + ov.cardH,
                     off: y0 + ov.cardH < p.y || y0 > p.y + resGrid.height }
        }
        if (cell.indexOf("key:") === 0) return Nav.keyRect(ov.kbPage, cell.slice(4), ov.kbX, ov.paneY)
        if (cell.indexOf("yt:") === 0) {
            var yi = parseInt(cell.slice(3))
            p = ytView.mapToItem(ov, 0, 0)
            var yx = p.x + ytView.leftMargin + yi * (ov.ytCardW + ytView.spacing) - ytView.contentX
            return { x0: yx, x1: yx + ov.ytCardW, y0: p.y, y1: p.y + ytView.height }
        }
        if (cell.indexOf("person:") === 0) {
            var pi = ov.personIndex(cell.slice(7))
            if (pi < 0) return null
            p = personsView.mapToItem(ov, 0, 0)
            var px = p.x + pi * 272 - personsView.contentX
            return { x0: px, x1: px + 260, y0: p.y, y1: p.y + 60 }
        }
        var it = ov.itemFor(cell)
        if (it === null || !it.visible) return null
        p = it.mapToItem(ov, 0, 0)
        var rc = { x0: p.x, x1: p.x + it.width, y0: p.y, y1: p.y + it.height }
        // The field is 1500 px wide; for ↓ its left part — the part above the keyboard — counts.
        if (cell === "input") rc.ax = ov.kbX + 248
        return rc
    }
    function itemFor(cell) {
        if (cell === "playable") return playableChip
        if (cell === "timeBudget") return budgetChip
        if (cell === "correct") return correctionChip
        if (cell === "input") return inputBox
        if (cell === "mic") return micBtn
        if (cell === "kb") return kbBtn
        if (cell === "close") return closeBtn
        if (cell === "back") return backChip
        if (cell === "clearRecent") return clearRecentChip
        if (cell.indexOf("recent:") === 0) return recentRep.itemAt(parseInt(cell.slice(7)))
        if (cell.indexOf("chip:") === 0) {
            var i = parseInt(cell.slice(5))
            return i < ov.titleChips.length ? titleChipRep.itemAt(i) : genreChipRep.itemAt(i - ov.titleChips.length)
        }
        return null
    }

    function navigate(dir) {
        ov.ensureNav()
        ov.navGen++
        var p = ov.locate(ov.focKey)
        if (p === null) { ov.reanchor(); p = ov.locate(ov.focKey); if (p === null) return }
        if (ov._wantStale) {
            var rc = ov.cellRect(ov.navRows[p.r].cells[p.c])
            if (rc) ov.wantX = Nav.anchorX(rc)
            ov._wantStale = false
        }
        // ← from the results side lands on the key the ring last left the keyboard from — where Back
        // goes too — not on the key row at the card's height (see Nav.move).
        var home = (ov.lastKey !== "" && Nav.hasKey(ov.kbPage, ov.lastKey.slice(4))) ? ov.lastKey : ""
        var m = Nav.move(ov.navRows, p.r, p.c, dir, ov.wantX, ov.cellRect, home)
        ov.wantX = m.wantX
        if (m.r === p.r && m.c === p.c) return
        var cell = ov.navRows[m.r].cells[m.c]
        var k = ov.keyForCell(cell)
        if (k === "") return
        ov.focKey = k
        if (typeof cell === "number") ov.focResIdx = cell
        if (k.indexOf("key:") === 0) ov.lastKey = k
        ov.scrollToFocus()
    }
    // Keep the focused card / person inside its view. Only for key navigation — hover never scrolls.
    function scrollToFocus() {
        var k = ov.focKey
        if (k.indexOf("res:") === 0) {
            var i = Search.indexOfId(k.slice(4))
            if (i >= 0) ov.scrollResIntoView(i)
        } else if (k.indexOf("yt:") === 0) {
            ytView.positionViewAtIndex(parseInt(k.slice(3)), ListView.Contain)
        } else if (k.indexOf("person:") === 0) {
            var j = ov.personIndex(k.slice(7))
            if (j >= 0) personsView.positionViewAtIndex(j, ListView.Contain)
        }
    }
    // Own arithmetic instead of positionViewAtIndex(Contain): that one parks the row flush with the
    // view edge, so the ring (drawn outside the card) was clipped on the first row.
    function scrollResIntoView(i) {
        var top = Math.floor(i / Math.max(1, ov.resCols)) * ov.cellH
        var bot = top + ov.cardH
        var h = resGrid.height
        var cy = resGrid.contentY
        var ny = cy
        if (top - 10 < cy) ny = top - 10
        else if (bot + 10 > cy + h) ny = bot + 10 - h
        var minY = -resGrid.topMargin
        var maxY = Math.max(minY, resGrid.contentHeight + resGrid.bottomMargin - h)
        ny = Math.max(minY, Math.min(maxY, ny))
        if (ny !== cy) resGrid.contentY = ny
    }
    // A new query starts at the top of the list (unless the ring is on a card).
    function resetScroll() {
        if (ov.focKey.indexOf("res:") === 0) return
        if (resGrid.contentY !== -resGrid.topMargin) resGrid.contentY = -resGrid.topMargin
    }

    function activate(k) {
        ov.navGen++
        if (k === "input") {
            // TV: the field is not typed into directly — OK goes (back) to the keyboard.
            if (ov.tvMode) ov.setFocusKey(ov.lastKeyOr(), false)
            else ov.submit(false)
        }
        else if (k === "mic") Voice.start()
        else if (k === "kb") ov.toggleKeyboard()
        else if (k === "close") ov.dismiss()
        else if (k.indexOf("key:") === 0) ov.kbPress(k.slice(4))
        else if (k === "playable") Search.playableOnly = !Search.playableOnly
        else if (k === "timeBudget") ov.timeBudget()
        else if (k === "correct") ov.pickQuery(Search.correction, false)
        else if (k === "clearRecent") SearchHistory.clear()
        else if (k.indexOf("recent:") === 0) ov.pickQuery(ov.recentShownList[parseInt(k.slice(7))], false)
        else if (k.indexOf("chip:") === 0) {
            var i = parseInt(k.slice(5))
            if (i < ov.titleChips.length) ov.pickQuery(ov.titleChips[i], false)
            else ov.pickQuery(ov.genreChips[i - ov.titleChips.length], true)
        }
        else if (k.indexOf("person:") === 0) ov.selectPerson(k.slice(7))
        else if (k.indexOf("yt:") === 0) {
            var yt = ov.ytItems[parseInt(k.slice(3))]
            if (yt) { ov.recordHistory(); ov.openedKey = k; ov.openYouTube(yt) }
        }
        else if (k === "back") ov.leaveCredits()
        else if (k.indexOf("res:") === 0) {
            var row = Search.indexOfId(k.slice(4))
            if (row >= 0) ov.openResult(row)
        }
    }

    // Back ladder. Every branch consumes the key: an unconsumed Key_Back on Android backgrounds the
    // app. Backspace is NOT Back — it deletes a character (the old handler closed search on it).
    //   filmography → back to the results;  TV, ring on the results side → back to the keyboard;
    //   desktop with the keyboard open → close it;  otherwise → close search.
    function goBack() {
        ov.navGen++
        if (Search.creditsMode) { ov.leaveCredits(); return }
        if (ov.pendingCredits !== "" || ov._awaitCredit) {
            ov.pendingCredits = ""; ov._awaitCredit = false
            return
        }
        ov.creditsError = false
        if (ov.tvMode) {
            if (ov.paneOf(ov.focKey) === "right") { ov.setFocusKey(ov.lastKeyOr(), false); return }
            ov.dismiss()
            return
        }
        if (ov.kbOpen) {
            ov.kbOpen = false
            ov.desktopKbPref = false
            ov.setFocusKey("input", false)
            return
        }
        ov.dismiss()
    }
    function dismiss() {
        ov._awaitCredit = false
        ov.pendingCredits = ""
        ov.close()
    }

    // ---- open --------------------------------------------------------------------------------------
    // "fresh": Home's pill, the remote's Search key, Ctrl+F, type-to-search. Clean slate; the previous
    //          query is the first «Недавнее» chip, one press away. TV: keyboard docked, ring on its
    //          first letter — the next OK types.
    // "restore": Back from a title opened from here — query, results and keyboard as they were, the
    //          ring on the card that was opened (or the nearest one if the list moved).
    function open(mode) {
        var t0 = Date.now()
        if (mode === "restore" && (ov.openedKey !== "" || !ov.qEmpty)) {
            ov.focKey = ov.openedKey !== "" ? ov.openedKey : ov.defaultKey()
            ov._wantStale = true
            ov.markNav()
            Qt.callLater(ov.scrollToFocus)
        } else {
            ov.dropCredits()
            ov.persons = []
            ov.personKey = ""
            ov.pickedPerson = ""
            ov.pickedName = ""
            ov._genreText = ""
            ov.jumpGen = -1
            ov.openedKey = ""
            ov.focResIdx = 0
            ov.setText("")
            Search.reset()
            ov.kbOpen = ov.tvMode || ov.desktopKbPref
            ov.focKey = ov.tvMode ? Nav.firstKey(ov.kbPage) : "input"
            ov.lastKey = ov.tvMode ? ov.focKey : ""
            ov._wantStale = true
            resGrid.contentY = -resGrid.topMargin
            ov.recentAll = SearchHistory.recent(8)
            ov.markNav()
        }
        ov.navGen++
        ov.settled = false
        ov.mouseMoved = false
        ov._hoverX = -1; ov._hoverY = -1
        settleTimer.restart()
        if (ov.tracing) { ov._openT0 = t0; ov._openMode = mode }
        if (!ov._hooksApplied) { ov._hooksApplied = true; ov.applyHooks() }
    }

    // ---- verification hooks ------------------------------------------------------------------------
    // UMP_SEARCH=1 opens search at start (Main sets searchOpen; this runs the real open path),
    // UMP_SEARCH_KB=1 docks the keyboard (desktop; the TV always has it), UMP_SEARCH_Q=<text> types a
    // query through the field, so it takes the same setQuery path as a keyboard.
    property bool _hooksApplied: false
    function applyHooks() {
        if (typeof initSearchKb !== "undefined" && initSearchKb === "1" && !ov.kbOpen) {
            ov.kbOpen = true
            ov.setFocusKey(Nav.firstKey(ov.kbPage), false)
        }
        if (typeof initSearchQuery !== "undefined" && initSearchQuery !== "") ov.setText(String(initSearchQuery))
    }
    Component.onCompleted: {
        // A permanent, usually hidden child of the stage: nothing here may touch focus unless shown.
        if (ov.visible) ov.open("fresh")
    }
    // UMP_SEARCH_TYPE=<text> (+ UMP_SEARCH_TYPE_MS, default 1200): type one character per interval
    // through kbPress with the ring moving to each key — the on-screen-keyboard cadence, for traces.
    readonly property string _typeHook: typeof initSearchType !== "undefined" ? String(initSearchType) : ""
    readonly property int _typeMs: {
        var v = typeof initSearchTypeMs !== "undefined" ? parseInt(initSearchTypeMs) : NaN
        return (isNaN(v) || v <= 0) ? 1200 : v
    }
    property int _typeIdx: 0
    Timer {
        interval: ov._typeMs
        repeat: true
        running: ov.visible && ov._typeIdx < ov._typeHook.length
        onTriggered: ov.typeHookNext()
    }
    function typeHookNext() {
        var ch = ov._typeHook.charAt(ov._typeIdx).toLowerCase()
        ov._typeIdx++
        if (!ov.kbOpen) ov.kbOpen = true
        var k = ch === " " ? "space" : ch
        if (k !== "space") {
            var pg = Nav.pageOf(k, ov.kbPage)
            if (pg === "") { ov.typeText(ch); return }
            if (pg !== ov.kbPage) { ov.setFocusKey("key:pg:" + pg, false); ov.kbPress("pg:" + pg) }
        }
        ov.setFocusKey("key:" + k, false)
        ov.kbPress(k)
    }

    // ---- trace (UMP_SEARCH_TRACE=1) ----------------------------------------------------------------
    property real _openT0: 0
    property string _openMode: ""
    property real _keyT0: 0
    property real _keyDt: 0
    property bool _keyFrame: false
    function traceBegin() { if (ov.tracing) ov._keyT0 = Date.now() }
    function traceEnd() {
        if (!ov.tracing || ov._keyT0 <= 0) return
        ov._keyDt = Date.now() - ov._keyT0
        ov._keyFrame = true
    }
    Connections {
        target: ov.tracing ? ov.Window.window : null
        function onFrameSwapped() {
            var now = Date.now()
            if (ov._openT0 > 0) {
                // Search.log, not DebugRelay.log: the relay only writes when it is on (debug builds,
                // UMP_DEBUG_RELAY=1); Search.log falls back to stderr/logcat, like the C++ trace lines.
                Search.log("search-open mode=" + ov._openMode + " kb=" + (ov.kbOpen ? 1 : 0)
                           + " ring=" + ov.focKey + " ms=" + (now - ov._openT0))
                ov._openT0 = 0
            }
            if (ov._keyFrame) {
                Search.log("search-key dt_handler=" + ov._keyDt + "ms dt_frame=" + (now - ov._keyT0)
                           + "ms len=" + input.length)
                ov._keyFrame = false
                ov._keyT0 = 0
            }
        }
    }

    // ---- desktop hover gate (ported from HomeScreen) -----------------------------------------------
    // A pointer merely resting over the window is not input: cards created under a still cursor get
    // onEntered like a real hover, and used to drag the ring (and, worse, keyboard focus) away from
    // the field mid-typing. Hover counts only after a settle time AND real pointer movement, and it
    // moves the highlight only — never active focus, never the scroll position.
    // The movement latch is re-armed by every key press (disarmIdlePointer): Qt re-sends a hover at
    // the unchanged pointer position on each frame the scene changed, so a card that slid under a
    // resting pointer while typing (a narrowing removes the rows before it) took the ring, and the
    // next Enter opened THAT title instead of searching. Only a pointer moved after the last key is
    // pointing at something.
    property bool settled: false
    property bool mouseMoved: false
    property real _hoverX: -1
    property real _hoverY: -1
    Timer { id: settleTimer; interval: 500; onTriggered: ov.settled = true }
    function hoverFocus(k) {
        if (ov.tvMode || !ov.settled || !ov.mouseMoved || ov.focKey === k) return
        ov.navGen++
        ov.focKey = k
        ov._wantStale = true
        if (k.indexOf("key:") === 0) ov.lastKey = k
        else if (k.indexOf("res:") === 0) {
            var i = Search.indexOfId(k.slice(4))
            if (i >= 0) ov.focResIdx = i
        }
    }
    function pointerActivate(k) {
        ov.setFocusKey(k, false)
        ov.activate(k)
    }
    function disarmIdlePointer() { ov.mouseMoved = false }

    // ---- keys --------------------------------------------------------------------------------------
    // The overlay itself holds active focus on the TV (and on desktop whenever the field does not).
    property string heldRecent: ""
    property bool recentRemoved: false
    Timer {
        id: recentHold; interval: 600
        onTriggered: {
            if (!ov.heldRecent) return
            ov.recentRemoved = true
            SearchHistory.remove(ov.heldRecent)
        }
    }
    function handleKey(e) {
        var k = e.key
        if (ov.heldRecent && ov.isOk(k)) { e.accepted = true; return }
        if (ov.focKey.indexOf("recent:") === 0 && !input.activeFocus) {
            var phrase = ov.recentShownList[Number(ov.focKey.slice(7))]
            if (phrase && k === Qt.Key_Delete) { SearchHistory.remove(phrase); e.accepted = true; return }
            if (phrase && ov.isOk(k) && !e.isAutoRepeat) {
                ov.heldRecent = phrase; ov.recentRemoved = false; recentHold.restart()
                e.accepted = true; return
            }
        }
        ov.disarmIdlePointer()
        if (k === Qt.Key_Back || k === Qt.Key_Escape) { ov.goBack(); e.accepted = true; return }
        var dir = ov.dirOf(k)
        // Desktop: a Shift+arrow the field declined (nothing left to select) must not navigate.
        if (dir !== "" && input.activeFocus && (e.modifiers & Qt.ShiftModifier)) { e.accepted = true; return }
        if (dir !== "") { ov.navigate(dir); e.accepted = true; return }
        if (ov.isOk(k)) {
            // TV + a USB/Bluetooth keyboard: letters typed on it put the ring in the field, and its
            // Enter must search there, like on the desktop — OK on the field otherwise means "back to
            // the on-screen keyboard", so Enter only moved the ring and a second Enter typed that
            // key's letter into the query. A keyboard's Enter is Key_Return with text ("\r"/"\n");
            // the remote's OK is DPAD_CENTER — Key_Select, no text (see Dpad.qml) — and keeps its
            // meaning.
            if (ov.tvMode && ov.focKey === "input" && k !== Qt.Key_Select && e.text !== "" && !ov.qEmpty) {
                ov.navGen++
                ov.submit(true)
                e.accepted = true
                return
            }
            ov.activate(ov.focKey); e.accepted = true; return
        }
        if (k === Qt.Key_Backspace || k === Qt.Key_Delete) {
            ov.traceBegin()
            ov.navGen++
            if (k === Qt.Key_Backspace) ov.deleteBack(); else ov.deleteFwd()
            ov.traceEnd()
            e.accepted = true
            return
        }
        if (k === Qt.Key_Search) {
            ov.navGen++
            ov.setFocusKey(ov.tvMode ? ov.lastKeyOr() : "input", true)
            e.accepted = true
            return
        }
        // A USB or phone-remote keyboard on the TV: type into the field without focusing it.
        if (ov.isPrintable(e)) { ov.typeText(e.text); e.accepted = true }
    }
    Keys.onPressed: (e) => ov.handleKey(e)
    Keys.onReleased: (e) => {
        if (!ov.isOk(e.key) || !ov.heldRecent) return
        e.accepted = true
        if (e.isAutoRepeat) return
        recentHold.stop()
        var at = ov.recentShownList.indexOf(ov.heldRecent)
        ov.heldRecent = ""
        if (!ov.recentRemoved && at >= 0) ov.pointerActivate("recent:" + at)
        ov.recentRemoved = false
    }

    // Desktop: the field keeps active focus for the whole session, so it sees keys first.
    function fieldKey(e) {
        var k = e.key
        ov.disarmIdlePointer()
        if (k === Qt.Key_Back || k === Qt.Key_Escape) { ov.goBack(); e.accepted = true; return }
        // Backspace/Delete edit the field — never Back.
        if (k === Qt.Key_Backspace || k === Qt.Key_Delete) { ov.navGen++; ov.traceBegin(); return }
        if (ov.isOk(k)) {
            // Enter in the field searches and leaves the ring (and the caret) in the field, so typing
            // simply continues; OK elsewhere activates what the ring is on.
            if (ov.focKey === "input") { ov.navGen++; ov.submit(false) }
            else ov.activate(ov.focKey)
            e.accepted = true
            return
        }
        var dir = ov.dirOf(k)
        if (dir !== "") {
            if (ov.focKey === "input") {
                if (e.modifiers & Qt.ShiftModifier) return          // selection belongs to the field
                // ←/→ move the caret until it hits an end, then leave the field.
                if (k === Qt.Key_Left && input.cursorPosition > 0) return
                if (k === Qt.Key_Right && input.cursorPosition < input.length) return
            }
            ov.navigate(dir)
            e.accepted = true
            return
        }
        if (k === Qt.Key_Search) { ov.navGen++; ov.setFocusKey("input", false); e.accepted = true; return }
        // A letter always goes into the field and brings the ring back to it.
        if (ov.isPrintable(e)) {
            ov.navGen++
            ov.traceBegin()
            if (ov.focKey !== "input") ov.setFocusKey("input", false)
        }
    }

    // ---- C++ wiring ----------------------------------------------------------------------------
    Connections {
        target: Search
        function onAnswered(gen) {
            if (ov.jumpGen >= 0 && ov.jumpGen === ov.navGen) Qt.callLater(ov.jumpToResults)
        }
        function onCreditResolved(id) {
            if (!ov._awaitCredit) return
            ov._awaitCredit = false
            if (!ov.visible || id === "") return
            ov.openedKey = ov._creditKey
            ov.recordHistory()
            ov.openTitle(id)
        }
        // Poster backfill for cover-less results, requested by the controller for the first rows
        // only, once per key — one Connections here instead of one per card.
        function onPosterWanted(key, title, year, imdbId, isTv) {
            if (Tmdb.enabled) Tmdb.fetchPoster(key, title, year, imdbId, isTv)
        }
        function onPendingChanged() {
            if (Search.pending) busyTimer.restart()
            else { busyTimer.stop(); ov._busyShown = false }
        }
        function onCountChanged() { ov.markNav() }
        function onCreditsModeChanged() { ov.markNav() }
        function onQueryChanged() { Qt.callLater(ov.resetScroll); ov.ytSchedule() }
        function onCorrectionChanged() { ov.markNav() }
        function onFiltersChanged() { ov.markNav() }
    }
    // Content changes do not rebuild the rows; they only re-find the focused title.
    Connections {
        target: Search.results
        function onRowsRemoved() { ov.resultsMoved() }
        function onRowsInserted() { ov.resultsMoved() }
        function onDataChanged() { ov.resultsMoved() }
        function onModelReset() { ov.resultsMoved() }
    }
    Connections {
        target: Tmdb
        function onPosterReady(key, url) { if (url !== "") Search.setPoster(key, url) }
        function onPersonsReady(key, list) { if (key === ov.personKey) ov.persons = list }
        // Only the reply for the person picked LAST, for the query submitted last, is applied; a late,
        // out-of-order or superseded one is dropped (B12). A failed fetch says so instead of turning
        // into an empty «ничего не найдено».
        function onPersonCreditsReady(key, credits, ok) {
            if (key !== ov.pendingCredits || ov.pendingCredits === "") return
            ov.pendingCredits = ""
            if (!ov.visible) return   // search was left meanwhile: nobody asked any more
            var failed = ok === false || (ok === undefined && (!credits || credits.length === 0))
            if (failed) { ov.creditsError = true; return }
            ov.creditsError = false
            Search.showCredits(ov.pickedName, credits)
            Qt.callLater(ov.focusCredits)
        }
    }
    Connections {
        target: Voice
        enabled: ov.visible
        // The recognized phrase goes through the field like typing, then searches at once.
        function onRecognized(text) { ov.navGen++; ov.setText(text); ov.submit(true) }
        // Nothing heard, or the user backed out of the system panel: the ring goes back to typing.
        function onCancelled() { ov.setFocusKey(ov.tvMode ? ov.lastKeyOr() : "input", false) }
    }

    // ================================================================================================
    // Input blocker — FIRST child, so it sits under every control: clicks, hover and the wheel that hit
    // no control here stop at the overlay instead of reaching Home underneath (the gear, the pill and
    // the posters used to react through it).
    MouseArea {
        anchors.fill: parent
        hoverEnabled: true
        acceptedButtons: Qt.AllButtons
        onWheel: (w) => { w.accepted = true }
    }
    // Fully opaque, so nothing of the screen below needs to show through.
    Rectangle { anchors.fill: parent; color: Theme.bgBase }

    HoverHandler {
        enabled: !ov.tvMode
        onPointChanged: {
            var p = point.scenePosition
            if (ov.settled && ov._hoverX >= 0
                && (Math.abs(p.x - ov._hoverX) > 2 || Math.abs(p.y - ov._hoverY) > 2))
                ov.mouseMoved = true
            ov._hoverX = p.x; ov._hoverY = p.y
        }
    }

    component Chip: Rectangle {
        id: chip
        property string label: ""
        property bool foc: false
        property bool outline: false
        property bool withIcon: false
        property bool removable: false
        signal removeRequested()
        signal activated()
        signal hovered()
        height: 46
        radius: 23
        width: Math.min(220, chipRow.implicitWidth + 36)
        color: foc ? "#2effffff" : (outline ? "transparent" : Qt.rgba(1, 1, 1, 0.06))
        border.color: foc ? "#ffffff" : Qt.rgba(1, 1, 1, outline ? 0.24 : 0.10)
        border.width: foc ? 3 : 1
        Row {
            id: chipRow
            anchors.centerIn: parent
            spacing: 8
            Glyph { visible: chip.withIcon; name: "search"; size: 15; color: Theme.text3; anchors.verticalCenter: parent.verticalCenter }
            Text {
                anchors.verticalCenter: parent.verticalCenter
                text: chip.label
                width: Math.min(implicitWidth, 220 - 36 - (chip.withIcon ? 23 : 0))
                elide: Text.ElideRight
                color: Theme.text1; font.family: Theme.font; font.weight: 600; font.pixelSize: 16
            }
        }
        MouseArea {
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onEntered: chip.hovered()
            onPressAndHold: (mouse) => { if (chip.removable) chip.removeRequested(); else mouse.accepted = false }
            onClicked: chip.activated()
        }
    }

    // ---- top row: field · mic · ⌨ (desktop) · «Закрыть» ---------------------------------------------
    Item {
        id: topRow
        x: 64; y: ov.topY
        width: 1792; height: 76

        Rectangle {
            id: inputBox
            readonly property bool foc: ov.focKey === "input"
            width: topRow.width - topButtons.width - 22
            height: 76; radius: 18
            color: Qt.rgba(1, 1, 1, 0.06)
            border.color: foc ? "#ffffff" : Qt.rgba(1, 1, 1, 0.2)
            border.width: foc ? 3 : 1
            Glyph {
                x: 28; anchors.verticalCenter: parent.verticalCenter
                name: "search"; size: 28
                color: inputBox.foc ? Theme.accent : Theme.text3
            }
            TextInput {
                id: input
                Accessible.name: "Поиск по медиатеке"
                Accessible.searchEdit: true
                objectName: "searchInput"
                x: 74
                width: parent.width - 74 - 28
                anchors.verticalCenter: parent.verticalCenter
                // TV: never focused (no focus → Qt never asks Android for the system IME); the overlay
                // holds focus and letters come from the on-screen keyboard or are forwarded here.
                // Desktop: focused for the whole session (the FocusScope hands it focus on open).
                focus: !ov.tvMode
                activeFocusOnPress: !ov.tvMode
                selectByMouse: !ov.tvMode
                color: Theme.text1
                selectionColor: Theme.alpha(Theme.accent, 0.5)
                font.family: Theme.font; font.pixelSize: 26; font.weight: 600
                clip: true
                // For any system-IME path that remains (a phone remote app, desktop IMEs): commit
                // letters at once instead of composing, no auto-capital, and a «search» action key.
                inputMethodHints: Qt.ImhNoPredictiveText | Qt.ImhNoAutoUppercase
                EnterKey.type: Qt.EnterKeySearch
                // The ONLY work on a key press: hand the text to C++, which restarts its idle timers.
                onTextChanged: {
                    if (ov.pendingCredits !== "" || ov.creditsError || ov._awaitCredit) ov.dropCredits()
                    // «Персоны» belong to the query submitted last: once the text says something else
                    // the strip goes, and a reply still on its way for that query is dropped with its
                    // key. One layout change when the text first diverges, not a refill per letter (L7).
                    if (ov.personKey !== "" && ov.normKey(text) !== ov.personKey) {
                        ov.persons = []
                        ov.personKey = ""
                    }
                    Search.setQuery(text)
                    ov.traceEnd()
                }
                Keys.onPressed: (e) => ov.fieldKey(e)
                TapHandler { enabled: !ov.tvMode; onTapped: { ov.navGen++; ov.setFocusKey("input", false) } }

                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    visible: input.text === ""
                    text: "Поиск тайтлов, актёров, жанров…"
                    color: Theme.text3; font.family: Theme.font; font.pixelSize: 26; font.weight: 600
                }
                // TV caret: the field is never focused there, so Qt draws none. Static (no blink →
                // no per-frame redraw); it marks where the next letter goes.
                Rectangle {
                    visible: ov.tvMode
                    x: input.cursorRectangle.x
                    y: input.cursorRectangle.y
                    width: 2
                    height: Math.max(24, input.cursorRectangle.height)
                    color: Theme.accent
                }
            }
        }

        Row {
            id: topButtons
            anchors.right: parent.right
            spacing: 22
            // Voice search: only where the device has a recognizer — no dead stop for the remote.
            Rectangle {
                id: micBtn
                visible: ov.voiceOn
                readonly property bool foc: ov.focKey === "mic"
                width: 76; height: 76; radius: 18
                color: Voice.listening ? Theme.alpha(Theme.accent, 0.22) : Qt.rgba(1, 1, 1, 0.08)
                border.color: foc ? "#ffffff" : (Voice.listening ? Theme.accent : Qt.rgba(1, 1, 1, 0.12))
                border.width: foc ? 3 : 1
                Glyph { name: "mic"; size: 30; color: Voice.listening ? Theme.accent : Theme.text1; anchors.centerIn: parent }
                MouseArea { anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                            onEntered: ov.hoverFocus("mic"); onClicked: ov.pointerActivate("mic") }
            }
            // Desktop only: show/hide the on-screen keyboard. On the TV it is always docked.
            Rectangle {
                id: kbBtn
                visible: !ov.tvMode
                readonly property bool foc: ov.focKey === "kb"
                width: 76; height: 76; radius: 18
                // White ring = the remote is here; accent = the keyboard is open (state).
                color: ov.kbOpen ? Theme.alpha(Theme.accent, 0.22) : Qt.rgba(1, 1, 1, 0.08)
                border.color: foc ? "#ffffff" : (ov.kbOpen ? Theme.accent : Qt.rgba(1, 1, 1, 0.12))
                border.width: foc ? 3 : 1
                // A vector glyph: U+2328 is missing from the app font.
                Glyph { name: "keyboard"; size: 30; color: Theme.text1; anchors.centerIn: parent }
                MouseArea { anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                            onEntered: ov.hoverFocus("kb"); onClicked: ov.pointerActivate("kb") }
            }
            Rectangle {
                id: closeBtn
                readonly property bool foc: ov.focKey === "close"
                width: closeT.implicitWidth + 60; height: 76; radius: 18
                color: Qt.rgba(1, 1, 1, 0.08)
                border.color: foc ? "#ffffff" : Qt.rgba(1, 1, 1, 0.12)
                border.width: foc ? 3 : 1
                Text { id: closeT; anchors.centerIn: parent; text: "Закрыть"; color: Theme.text1
                       font.family: Theme.font; font.weight: 700; font.pixelSize: 18 }
                MouseArea { anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                            onEntered: ov.hoverFocus("close"); onClicked: ov.pointerActivate("close") }
            }
        }
    }

    // ---- left pane: the keyboard (docked on the TV; ⌨ on desktop) ----------------------------------
    Loader {
        id: kbLoader
        x: ov.kbX; y: ov.paneY
        active: ov.kbOpen
        sourceComponent: KeyboardPane {
            rows: Nav.kbRows(ov.kbPage)
            focKey: ov.focKey
            onKeyPressed: (k) => ov.pointerActivate("key:" + k)
            onKeyHovered: (fk) => ov.hoverFocus(fk)
        }
    }

    // ---- right pane: header, chips, persons, results ----------------------------------------------
    Item {
        id: rightPane
        x: ov.kbOpen ? ov.kbX + Nav.paneWidth() + 48 : 64
        y: ov.paneY
        width: 1856 - x
        height: ov.height - y

        Column {
            id: rcol
            width: parent.width
            spacing: 12

            Item {
                id: header
                width: parent.width
                height: 46
                Row {
                    x: 8
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 16
                    // Filmography: the way back to the results, first in the row.
                    Rectangle {
                        id: backChip
                        visible: Search.creditsMode
                        readonly property bool foc: ov.focKey === "back"
                        anchors.verticalCenter: parent.verticalCenter
                        height: 46; width: backRowT.implicitWidth + 32; radius: 12
                        color: foc ? "#2effffff" : Qt.rgba(1, 1, 1, 0.06)
                        border.color: foc ? "#ffffff" : Qt.rgba(1, 1, 1, 0.12)
                        border.width: foc ? 3 : 1
                        Row {
                            id: backRowT
                            anchors.centerIn: parent
                            spacing: 8
                            Glyph { name: "arrowLeft"; size: 18; color: Theme.text1; anchors.verticalCenter: parent.verticalCenter }
                            Text { text: "Назад к поиску"; color: Theme.text1; font.family: Theme.font
                                   font.weight: 700; font.pixelSize: 15; anchors.verticalCenter: parent.verticalCenter }
                        }
                        MouseArea { anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                                    onEntered: ov.hoverFocus("back"); onClicked: ov.pointerActivate("back") }
                    }
                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        text: ov.headline
                        color: "#f2f4f9"; font.family: Theme.font; font.weight: 800; font.pixelSize: 24
                        elide: Text.ElideRight
                        width: Math.min(implicitWidth, header.width - 380)
                    }
                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        visible: ov.busyText !== ""
                        text: ov.busyText
                        color: Theme.accent; font.family: Theme.font; font.weight: 700; font.pixelSize: 20
                    }
                }
            }

            Row {
                visible: !Search.creditsMode
                spacing: 10; leftPadding: 8
                Chip {
                    id: playableChip
                    label: Search.playableOnly ? "✓ Можно смотреть" : "Можно смотреть"
                    foc: ov.focKey === "playable"; onHovered: ov.hoverFocus("playable")
                    onActivated: ov.pointerActivate("playable")
                }
                Chip {
                    id: budgetChip
                    label: Search.minutes ? "До " + Search.minutes + " минут" : "Сколько есть времени?"
                    foc: ov.focKey === "timeBudget"; onHovered: ov.hoverFocus("timeBudget")
                    onActivated: ov.pointerActivate("timeBudget")
                }
                Chip {
                    id: correctionChip
                    visible: !!Search.correction && !Search.pending
                    label: "Искать «" + Search.correction + "»"
                    foc: ov.focKey === "correct"; onHovered: ov.hoverFocus("correct")
                    onActivated: ov.pointerActivate("correct")
                }
            }

            // «Недавнее» — chips elided and only as many as fit next to «Очистить» (recentFit), so it
            // is always on screen and reachable. «Очистить» comes LAST: → from the keyboard enters a
            // row on its first cell, and that must not be the one control that wipes the history.
            Row {
                id: recentRow
                visible: ov.recentShown
                leftPadding: 8
                spacing: 12
                height: 46
                Text {
                    id: recentLbl
                    anchors.verticalCenter: parent.verticalCenter
                    text: "Недавнее:"
                    color: Theme.text3; font.family: Theme.font; font.weight: 600; font.pixelSize: 16
                }
                Repeater {
                    id: recentRep
                    model: ov.recentShownList
                    delegate: Chip {
                        required property string modelData
                        required property int index
                        readonly property string fk: "recent:" + index
                        label: modelData
                        removable: true
                        Accessible.description: "Удерживайте ОК, чтобы убрать запрос"
                        onRemoveRequested: SearchHistory.remove(modelData)
                        withIcon: true
                        foc: ov.focKey === fk
                        onHovered: ov.hoverFocus(fk)
                        onActivated: ov.pointerActivate(fk)
                    }
                }
                Rectangle {
                    id: clearRecentChip
                    readonly property bool foc: ov.focKey === "clearRecent"
                    height: 46; width: clrRow.implicitWidth + 34; radius: 23
                    color: foc ? "#2effffff" : "transparent"
                    border.color: foc ? "#ffffff" : Qt.rgba(1, 1, 1, 0.12)
                    border.width: foc ? 3 : 1
                    Row {
                        id: clrRow
                        anchors.centerIn: parent
                        spacing: 7
                        Glyph { name: "close"; size: 14; color: Theme.text3; anchors.verticalCenter: parent.verticalCenter }
                        Text { text: "Очистить"; color: Theme.text3; font.family: Theme.font; font.weight: 600
                               font.pixelSize: 15; anchors.verticalCenter: parent.verticalCenter }
                    }
                    MouseArea { anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                                onEntered: ov.hoverFocus("clearRecent"); onClicked: ov.pointerActivate("clearRecent") }
                }
            }

            // «Популярное» titles, then genres (outlined: a filter, not a title).
            Row {
                id: popularRow
                visible: ov.popularShown
                leftPadding: 8
                spacing: 12
                height: 46
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: "Популярное:"
                    color: Theme.text3; font.family: Theme.font; font.weight: 600; font.pixelSize: 16
                }
                Repeater {
                    id: titleChipRep
                    model: ov.titleChips
                    delegate: Chip {
                        required property string modelData
                        required property int index
                        readonly property string fk: "chip:" + index
                        label: modelData
                        foc: ov.focKey === fk
                        onHovered: ov.hoverFocus(fk)
                        onActivated: ov.pointerActivate(fk)
                    }
                }
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    leftPadding: 12
                    text: "Жанры:"
                    color: Theme.text3; font.family: Theme.font; font.weight: 600; font.pixelSize: 16
                }
                Repeater {
                    id: genreChipRep
                    model: ov.genreChips
                    delegate: Chip {
                        required property string modelData
                        required property int index
                        readonly property string fk: "chip:" + (index + ov.titleChips.length)
                        label: modelData
                        outline: true
                        foc: ov.focKey === fk
                        onHovered: ov.hoverFocus(fk)
                        onActivated: ov.pointerActivate(fk)
                    }
                }
            }

            // Persons (after a submit): ONE line that scrolls to the ring, never wraps — a D-pad row
            // is exactly one visual row.
            Row {
                id: personsRow
                visible: ov.personsShown
                leftPadding: 8
                spacing: 14
                height: 60
                Text {
                    id: personsLbl
                    anchors.verticalCenter: parent.verticalCenter
                    text: "Персоны:"
                    color: Theme.text3; font.family: Theme.font; font.weight: 600; font.pixelSize: 16
                }
                ListView {
                    id: personsView
                    width: rcol.width - 8 - personsLbl.implicitWidth - 14 - 8
                    height: 60
                    orientation: ListView.Horizontal
                    spacing: 12
                    clip: true
                    boundsBehavior: Flickable.StopAtBounds
                    keyNavigationEnabled: false
                    model: ov.persons
                    delegate: Rectangle {
                        id: pchip
                        required property var modelData
                        readonly property string fk: "person:" + modelData.id
                        readonly property bool foc: ov.focKey === fk
                        width: 260; height: 60; radius: 14
                        color: foc ? "#2effffff" : Qt.rgba(1, 1, 1, 0.06)
                        border.color: foc ? "#ffffff" : Qt.rgba(1, 1, 1, 0.12)
                        border.width: foc ? 3 : 1
                        Rectangle {
                            x: 10; anchors.verticalCenter: parent.verticalCenter
                            width: 40; height: 40
                            color: Qt.rgba(1, 1, 1, 0.1)
                            Image {
                                anchors.fill: parent
                                source: pchip.modelData.profile !== undefined ? pchip.modelData.profile : ""
                                sourceSize: Qt.size(80, 80)
                                fillMode: Image.PreserveAspectCrop
                                asynchronous: true
                                visible: status === Image.Ready
                            }
                        }
                        Column {
                            x: 62
                            width: parent.width - 62 - 12
                            anchors.verticalCenter: parent.verticalCenter
                            Text {
                                width: parent.width
                                text: pchip.modelData.name !== undefined ? pchip.modelData.name : ""
                                elide: Text.ElideRight
                                color: Theme.text1; font.family: Theme.font; font.weight: 700; font.pixelSize: 15
                            }
                            Text {
                                width: parent.width
                                text: pchip.modelData.role !== undefined ? pchip.modelData.role : ""
                                elide: Text.ElideRight
                                color: Theme.text3; font.family: Theme.font; font.pixelSize: 12
                            }
                        }
                        MouseArea { anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                                    onEntered: ov.hoverFocus(pchip.fk); onClicked: ov.pointerActivate(pchip.fk) }
                    }
                }
            }

            // YouTube: one row, scrolled to the ring, never wrapped (a D-pad row is one visual row).
            Row {
                id: ytRow
                visible: ov.ytShown
                leftPadding: 8
                spacing: 14
                height: ytView.height
                Column {
                    id: ytLbl
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 4
                    Glyph { name: "video"; size: 22; color: Theme.text3 }
                    Text { text: "YouTube"; color: Theme.text3; font.family: Theme.font; font.weight: 600; font.pixelSize: 16 }
                }
                ListView {
                    id: ytView
                    width: rcol.width - 8 - ytLbl.width - 14 - 8
                    height: Math.round(ov.ytCardW * 9 / 16) + 96 + 30
                    orientation: ListView.Horizontal
                    spacing: 20
                    leftMargin: 16; rightMargin: 16; topMargin: 16
                    clip: true
                    interactive: false
                    boundsBehavior: Flickable.StopAtBounds
                    keyNavigationEnabled: false
                    model: ov.ytShown ? ov.ytItems : []
                    delegate: YtCard {
                        required property var modelData
                        required property int index
                        readonly property string fk: "yt:" + index
                        it: modelData
                        w: ov.ytCardW
                        focused: ov.focKey === fk
                        onHoverEntered: ov.hoverFocus(fk)
                        onClicked: ov.pointerActivate(fk)
                    }
                }
            }

            Text {
                visible: ov.creditsError && !Search.creditsMode
                leftPadding: 8
                text: "Не удалось загрузить роли — попробуйте ещё раз"
                color: Theme.text3; font.family: Theme.font; font.weight: 600; font.pixelSize: 17
            }

            // Results: a model view over Search.results. The model is diffed in C++ (narrowing only
            // removes rows, a replacement only rebinds), so typing never recreates the cards; the view
            // is as tall as the stage allows — at least two full rows with the keyboard docked.
            GridView {
                id: resGrid
                objectName: "searchResults"
                width: parent.width
                height: Math.max(ov.cellH, rightPane.height - 32 - y)
                clip: true
                leftMargin: ov.gridMargin; rightMargin: ov.gridMargin
                topMargin: ov.gridMargin; bottomMargin: ov.gridMargin
                cellWidth: ov.cellW
                cellHeight: ov.cellH
                cacheBuffer: ov.tvMode ? 0 : ov.cellH
                reuseItems: true
                // The overlay owns the keys; the view never takes focus or draws a highlight.
                keyNavigationEnabled: false
                highlightFollowsCurrentItem: false
                boundsBehavior: Flickable.StopAtBounds
                model: Search.results
                delegate: SearchCard {
                    focused: ov.focKey === fk
                    onClicked: ov.pointerActivate(fk)
                    onHovered: ov.hoverFocus(fk)
                    // Retry, then TMDB (what Poster.qml does on Home), decided once in C++ for every
                    // card showing that cover.
                    onCoverFailed: (key, url) => Search.coverFailed(key, url)
                }
            }
        }

        Text {
            x: 16
            y: rcol.y + resGrid.y + 16
            visible: !Search.pending && Search.count === 0 && (Search.creditsMode || !ov.qEmpty)
            text: Search.creditsMode ? "У этого человека не нашлось ролей."
                                     : ov.ytShown ? ("В каталоге по запросу «" + input.text.trim() + "» ничего нет — только YouTube.")
                                     : ("По запросу «" + input.text.trim() + "» ничего не найдено.")
            color: Theme.text3; font.family: Theme.font; font.pixelSize: 20
        }
    }
}
