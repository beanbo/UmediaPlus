import QtQuick

// Spatial (D-pad) navigation over a 2D grid of rows of varying length.
// Ported 1:1 from the prototype's useDpad (enhance.jsx): ←→ move within a row,
// ↑↓ move between rows preserving column, Enter activates, Esc/Back goes back.
QtObject {
    id: d
    property var rowsFn: (function () { return [] })  // -> array of row lengths
    property int r: 0
    property int c: 0
    property int preferredColumn: 0
    property bool active: true
    signal activated(int r, int c)
    signal back()

    function rows() { return rowsFn() }

    // Step from row `from` in direction `dir` (+1/-1), skipping rows with no focusable columns
    // (length 0 — e.g. an empty "Продолжить" shelf). Returns `from` if there's no non-empty row that
    // way, so navigation never lands on a column-less row (which would clamp the column to -1).
    function nextRow(rs, from, dir) {
        var n = from + dir
        while (n >= 0 && n < rs.length) {
            if (rs[n] > 0) return n
            n += dir
        }
        return from
    }

    function set(nr, nc) {
        d.preferredColumn = Math.max(0, nc)
        var rs = rows()
        d.r = Math.max(0, rs.length ? Math.min(nr, rs.length - 1) : nr)
        d.c = Math.max(0, (rs.length && rs[d.r] !== undefined) ? Math.min(nc, rs[d.r] - 1) : nc)
    }

    // Returns true if the key was consumed.
    function handle(key) {
        if (!active) return false
        var rs = rows()
        if (!rs.length) return false
        d.r = Math.max(0, Math.min(d.r, rs.length - 1))
        d.c = Math.max(0, Math.min(d.c, rs[d.r] - 1))
        var nr = d.r, nc = d.c
        if (key === Qt.Key_Right)       nc = Math.max(0, Math.min(rs[nr] - 1, nc + 1))
        else if (key === Qt.Key_Left)   nc = Math.max(0, nc - 1)
        else if (key === Qt.Key_Down) { nr = d.nextRow(rs, nr, 1);  nc = Math.max(0, Math.min(d.preferredColumn, rs[nr] - 1)) }
        else if (key === Qt.Key_Up)   { nr = d.nextRow(rs, nr, -1); nc = Math.max(0, Math.min(d.preferredColumn, rs[nr] - 1)) }
        // Key_Select = Android DPAD_CENTER (the TV remote's OK button) — Qt maps it to Select, not Return.
        else if (key === Qt.Key_Return || key === Qt.Key_Enter || key === Qt.Key_Select) { d.activated(d.r, d.c); return true }
        else if (key === Qt.Key_Escape || key === Qt.Key_Back || key === Qt.Key_Backspace) { d.back(); return true }
        else return false
        if (key === Qt.Key_Left || key === Qt.Key_Right) d.preferredColumn = nc
        d.r = nr; d.c = nc
        return true
    }
}
