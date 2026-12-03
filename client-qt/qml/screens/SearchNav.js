.pragma library

// D-pad navigation for the search overlay — pure geometry, no Qt API, so node can unit-test it
// (client-qt/tools/test_search_nav.mjs loads this file through `vm`). Keep it that way: no `Qt.`,
// no QML ids, nothing but plain JS objects in and out.
//
// Why geometry and not column indices. The old overlay moved ↑/↓ by column INDEX between rows of
// different lengths and alignments: ↑ from the keyboard's top row landed on «Закрыть» in the far
// corner (the text field was cell 0 of a 4-cell row, «Закрыть» the last), and ↓ between the centred
// keyboard rows drifted sideways — «3»↓ was «Очистить», which wiped the query on the next OK. Here
// every cell has an on-screen rectangle, ↑/↓ pick the cell under a remembered x (`wantX`), and a
// short row in between does not make the column drift.
//
// The model the overlay hands in:
//   rows  = [{ pane: "top" | "left" | "right", cells: [cell, …] }, …]
//           one entry per VISUAL row (the user's rule: a D-pad row is exactly what the eye sees as a
//           row). Cells are opaque ids — strings for controls ("input", "key:а", "chip:2"…), numbers
//           for result indices. Rows are listed top to bottom within each pane.
//   rect  = function (cell) → { x0, x1, y0, y1, ax?, off? } in overlay coordinates, or null when the
//           cell is not on screen at all. `ax` is an optional anchor x used instead of the centre
//           (the text field is 1500 px wide; its left part is what sits above the keyboard). `off`
//           marks a row scrolled out of its viewport — still reachable by ↑/↓, but a pane crossing
//           (←/→ between keyboard and results) prefers a row the user can see.
// rect() is called lazily, only for the handful of cells one move looks at.

// ---- keyboard layout -----------------------------------------------------------------------------
// Fixed 7-column grid, left-aligned, keys 64 px with 8 px gaps (496 px wide on the 1920 stage).
// Special keys span whole columns, so a special key's x-range lines up with the letters above it.
// «Очистить» (wipe the query) is on the LAST row: ↓ from any letter meets Пробел/Стереть/Искать
// first, so it can never be reached by one accidental ↓ from the letters.
var KEY = 64
var GAP = 8
var PITCH = KEY + GAP
var COLS = 7
// ↓ from the top row goes to the keyboard while wantX is left of its right edge plus this slack.
var PANE_SLACK = 24

var PAGE_NAMES = ["ru", "en", "num"]

// Letter/digit keys fill rows of COLS in this order. «ё» sits right after «е», where people look.
var _CHARS = {
    ru: ["а", "б", "в", "г", "д", "е", "ё",
         "ж", "з", "и", "й", "к", "л", "м",
         "н", "о", "п", "р", "с", "т", "у",
         "ф", "х", "ц", "ч", "ш", "щ", "ъ",
         "ы", "ь", "э", "ю", "я", "-"],
    en: ["a", "b", "c", "d", "e", "f", "g",
         "h", "i", "j", "k", "l", "m", "n",
         "o", "p", "q", "r", "s", "t", "u",
         "v", "w", "x", "y", "z", "-"],
    // «1+1», «9-1-1», «Звёздные войны: …», «Mr. Robot» — the few symbols real titles use.
    num: ["1", "2", "3", "4", "5", "6", "7",
          "8", "9", "0", "-", ".", ":", "+"]
}
// Page switches name the OTHER pages. The current page needs no marker: its letters say it.
var _SWITCH = {
    ru:  [{ k: "pg:en", label: "ABC" }, { k: "pg:num", label: "123" }],
    en:  [{ k: "pg:ru", label: "АБВ" }, { k: "pg:num", label: "123" }],
    num: [{ k: "pg:ru", label: "АБВ" }, { k: "pg:en", label: "ABC" }]
}

// Key labels are words, not ⌫/✕ glyphs: those code points are missing from the app font and
// rendered as tofu on the TV.
function _buildPage(page) {
    var chars = _CHARS[page]
    var rows = [], row = []
    for (var i = 0; i < chars.length; i++) {
        row.push({ k: chars[i], label: chars[i], c0: i % COLS, span: 1 })
        if (row.length === COLS) { rows.push(row); row = [] }
    }
    if (row.length) rows.push(row)
    rows.push([{ k: "space", label: "Пробел",  c0: 0, span: 3 },
               { k: "back",  label: "Стереть", c0: 3, span: 2 },
               { k: "go",    label: "Искать",  c0: 5, span: 2 }])
    var sw = _SWITCH[page]
    rows.push([{ k: sw[0].k, label: sw[0].label, c0: 0, span: 2 },
               { k: sw[1].k, label: sw[1].label, c0: 2, span: 2 },
               { k: "clear", label: "Очистить", c0: 4, span: 3 }])
    return rows
}

var PAGES = { ru: _buildPage("ru"), en: _buildPage("en"), num: _buildPage("num") }

// key name → { r, c, c0, span } per page, for O(1) geometry lookups.
function _indexPage(rows) {
    var ix = {}
    for (var r = 0; r < rows.length; r++)
        for (var c = 0; c < rows[r].length; c++) {
            var key = rows[r][c]
            ix[key.k] = { r: r, c: c, c0: key.c0, span: key.span }
        }
    return ix
}
var _INDEX = { ru: _indexPage(PAGES.ru), en: _indexPage(PAGES.en), num: _indexPage(PAGES.num) }

function kbRows(page) { return PAGES[page] !== undefined ? PAGES[page] : PAGES.ru }
function firstKey(page) { return "key:" + kbRows(page)[0][0].k }
function hasKey(page, k) { return _INDEX[page] !== undefined && _INDEX[page][k] !== undefined }
function isSpecial(k) { return k.length > 1 }
function paneWidth() { return COLS * PITCH - GAP }
function paneHeight(page) { return kbRows(page).length * PITCH - GAP }

// The page a typed character lives on, preferring the current one («-» is on every page).
function pageOf(k, current) {
    if (current !== undefined && hasKey(current, k)) return current
    for (var i = 0; i < PAGE_NAMES.length; i++)
        if (hasKey(PAGE_NAMES[i], k)) return PAGE_NAMES[i]
    return ""
}

// On-screen rectangle of key `k` on `page`, with the keyboard's top-left corner at (ox, oy).
function keyRect(page, k, ox, oy) {
    var g = _INDEX[page] !== undefined ? _INDEX[page][k] : undefined
    if (g === undefined) return null
    var x0 = ox + g.c0 * PITCH
    var y0 = oy + g.r * PITCH
    return { x0: x0, x1: x0 + g.span * PITCH - GAP, y0: y0, y1: y0 + KEY }
}

// After a page switch the ring stays where it was: same row counted from the BOTTOM (the special
// rows are the last two on every page, the letter block above them differs in height) and the key
// covering the same column. So pressing «ABC» twice toggles back and forth without moving.
function sameSpot(page, k, newPage) {
    var g = _INDEX[page] !== undefined ? _INDEX[page][k] : undefined
    var rows = kbRows(newPage)
    if (g === undefined) return rows[0][0].k
    var fromBottom = kbRows(page).length - 1 - g.r
    var r = Math.max(0, rows.length - 1 - fromBottom)
    var row = rows[r], best = row[0], bestD = 1e9
    for (var i = 0; i < row.length; i++) {
        if (g.c0 >= row[i].c0 && g.c0 < row[i].c0 + row[i].span) return row[i].k
        var d = Math.abs(row[i].c0 - g.c0)
        if (d < bestD) { bestD = d; best = row[i] }
    }
    return best.k
}

// ---- navigation ----------------------------------------------------------------------------------

function anchorX(rc) { return rc.ax !== undefined ? rc.ax : (rc.x0 + rc.x1) / 2 }

function find(rows, cell) {
    for (var r = 0; r < rows.length; r++) {
        var cells = rows[r].cells
        for (var c = 0; c < cells.length; c++)
            if (cells[c] === cell) return { r: r, c: c }
    }
    return null
}

function _firstInPane(rows, pane) {
    for (var i = 0; i < rows.length; i++)
        if (rows[i].pane === pane && rows[i].cells.length > 0) return i
    return -1
}

// Next non-empty row of the same pane in direction dir (+1 / -1); -1 when there is none.
function _stepInPane(rows, r, pane, dir) {
    for (var i = r + dir; i >= 0 && i < rows.length; i += dir)
        if (rows[i].pane === pane && rows[i].cells.length > 0) return i
    return -1
}

// The cell of `row` under wantX: the one whose x-range contains it, else the nearest centre.
function nearestCell(row, wantX, rect) {
    var best = -1, bestD = Infinity
    for (var i = 0; i < row.cells.length; i++) {
        var rc = rect(row.cells[i])
        if (!rc) continue
        if (wantX >= rc.x0 && wantX <= rc.x1) return i
        var d = Math.abs((rc.x0 + rc.x1) / 2 - wantX)
        if (d < bestD) { bestD = d; best = i }
    }
    return best < 0 ? 0 : best
}

// ↓ from the top row: the keyboard when wantX is over it, else the results side.
function _paneUnder(rows, wantX, rect) {
    var L = _firstInPane(rows, "left"), R = _firstInPane(rows, "right")
    if (L < 0) return "right"
    if (R < 0) return "left"
    var cells = rows[L].cells
    var edge = -Infinity
    for (var i = 0; i < cells.length; i++) {
        var rc = rect(cells[i])
        if (rc && rc.x1 > edge) edge = rc.x1
    }
    return wantX < edge + PANE_SLACK ? "left" : "right"
}

// Pane crossing (←/→ between keyboard and results): the row of `pane` whose y-band contains the
// source cell's centre, else the nearest one. A row the user can see beats one scrolled away.
function _crossTo(rows, srcRect, pane, rect) {
    var yc = (srcRect.y0 + srcRect.y1) / 2
    var best = -1, bestD = Infinity, bestOff = true
    for (var i = 0; i < rows.length; i++) {
        var row = rows[i]
        if (row.pane !== pane || row.cells.length === 0) continue
        var rc = rect(row.cells[0])
        if (!rc) continue
        var off = rc.off === true
        var d = (yc >= rc.y0 && yc <= rc.y1) ? 0 : Math.min(Math.abs(yc - rc.y0), Math.abs(yc - rc.y1))
        if (best < 0 || (bestOff && !off) || (off === bestOff && d < bestD)) {
            best = i; bestD = d; bestOff = off
        }
    }
    return best
}

// One D-pad step. dir is "left" | "right" | "up" | "down". Returns the new { r, c, wantX }; an
// impossible move returns the input unchanged.
//   ←/→  move within the row and set wantX to the new cell. At a pane edge they cross over:
//        → off the end of a keyboard row goes to the results-side row at the same height (cell 0),
//        ← off the start of a results-side row goes back to `leftHome` — the key the ring last left
//        the keyboard from (the overlay passes it; Back goes to the same key) — and only without
//        one to the keyboard row at that height (last key). The y rule alone is not a round trip:
//        result rows are 278 px tall and key rows 72, so → from «ё» then ← came back on «у», and ←
//        from any lower result row met the keyboard's LAST row, whose last key is «Очистить» — the
//        next OK wiped the query the user came back to refine.
//        The top row never crosses: its ends are ends.
//   ↑/↓  go to the next non-empty row of the same pane; above a pane's first row is the top row,
//        and ↓ from the top row enters the pane under wantX. wantX is NOT changed, so passing
//        through a short row does not drag the column sideways.
function move(rows, r, c, dir, wantX, rect, leftHome) {
    var out = { r: r, c: c, wantX: wantX }
    var row = rows[r]
    if (row === undefined || c < 0 || c >= row.cells.length) return out

    if (dir === "left" || dir === "right") {
        var nc = c + (dir === "right" ? 1 : -1)
        if (nc >= 0 && nc < row.cells.length) {
            var nrc = rect(row.cells[nc])
            out.c = nc
            if (nrc) out.wantX = anchorX(nrc)
            return out
        }
        var target = ""
        if (dir === "right" && row.pane === "left") target = "right"
        else if (dir === "left" && row.pane === "right") target = "left"
        if (target === "") return out
        var tr = -1, tc = -1
        if (target === "left" && leftHome !== undefined && leftHome !== "") {
            var home = find(rows, leftHome)
            if (home !== null && rows[home.r].pane === "left") { tr = home.r; tc = home.c }
        }
        if (tr < 0) {
            var src = rect(row.cells[c])
            if (!src) return out
            tr = _crossTo(rows, src, target, rect)
            if (tr < 0) return out
            tc = target === "right" ? 0 : rows[tr].cells.length - 1
        }
        var trc = rect(rows[tr].cells[tc])
        out.r = tr; out.c = tc
        if (trc) out.wantX = anchorX(trc)
        return out
    }

    var t = -1
    if (dir === "up") {
        if (row.pane === "top") return out
        t = _stepInPane(rows, r, row.pane, -1)
        if (t < 0) t = _firstInPane(rows, "top")
    } else if (dir === "down") {
        if (row.pane === "top") {
            var pane = _paneUnder(rows, wantX, rect)
            t = _firstInPane(rows, pane)
            if (t < 0) t = _firstInPane(rows, pane === "left" ? "right" : "left")
        } else {
            t = _stepInPane(rows, r, row.pane, 1)
        }
    }
    if (t < 0 || t === r) return out
    out.r = t
    out.c = nearestCell(rows[t], wantX, rect)
    return out
}
