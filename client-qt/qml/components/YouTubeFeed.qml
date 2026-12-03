import QtQuick
import App
import "../screens/YouTubePages.js" as Pages

// The «YouTube» tab's shelves (docs/25-youtube.md): the gateway's /api/youtube/shelves — «Новое в
// подписках», «Рекомендации», the channels, «Вы смотрели», «Смотреть позже», «Понравившиеся», the
// playlists and the home feed's topics («Музыка», «Видеоигры», «Новое для вас»…) in one answer, loaded when
// the tab is first shown and again when it is shown after `staleMs`. rows = [{key, label, list, next}] —
// list holds YtCard items; more(i) appends the next page of row i (/api/youtube/more, YtStrip.nearEnd).
// Metadata only: nothing here resolves a stream.
QtObject {
    id: feed
    property var rows: []
    property string phase: "idle"           // idle | loading | ready | signedOut | error
    property string error: ""
    property double loadedAt: 0
    property double attemptedAt: 0
    property bool loadingShelves: false
    property int staleMs: 15 * 60 * 1000
    property int _gen: 0
    property var _busy: ({})                // row key -> a next page on its way

    function ensure() {
        if (loadingShelves || Date.now() - attemptedAt < 2000) return
        if (phase === "ready" && Date.now() - loadedAt < staleMs) { refreshContinue(); return }
        load()
    }
    // «Продолжить просмотр» (the row "continue", first) goes stale in a minute, not in a quarter of an hour: a video
    // left on the phone, or closed here a moment ago, must be in it (the owner, 10.11.2026). One light request each
    // time the tab is shown; the other rows stay as they are.
    property double continueAt: 0
    property double continueAttempt: 0
    property bool loadingContinue: false
    function refreshContinue() {
        if (phase !== "ready" || loadingContinue || Date.now() - continueAttempt < 2000
                || Date.now() - continueAt < 60 * 1000) return
        continueAttempt = Date.now()
        loadingContinue = true
        var gen = _gen
        YouTube.get("continue", {}, function (ok, data) {
            if (gen !== feed._gen) return
            feed.loadingContinue = false
            if (!ok || !data || !data.items) return
            feed.continueAt = Date.now()
            var copy = feed.rows.filter(function (r) { return r.key !== "continue" })
            if (data.items.length > 0) copy.unshift({ key: "continue", label: "Продолжить просмотр", list: data.items, next: "" })
            feed.rows = copy
        })
    }
    function load() {
        if (loadingShelves) return
        var gen = ++_gen
        attemptedAt = Date.now()
        loadingShelves = true
        loadingContinue = false
        if (rows.length === 0) phase = "loading"   // a refresh keeps the shelves on screen meanwhile
        error = ""
        _busy = ({})
        YouTube.get("shelves", {}, function (ok, data, err) {
            if (gen !== feed._gen) return
            feed.loadingShelves = false
            if (!ok) {
                if (feed.rows.length === 0) { feed.phase = "error"; feed.error = err }
                else feed.phase = "ready"            // keep the old shelves; try again next time
                return
            }
            if (data.signedIn === false) { feed.rows = []; feed.phase = "signedOut"; return }
            var out = []
            for (var i = 0; data.rows && i < data.rows.length; i++) {
                var r = data.rows[i]
                if (r.items && r.items.length > 0)
                    out.push({ key: r.key, label: r.label, list: r.items, next: r.next || "" })
            }
            feed.rows = out
            if (out.length > 0) {
                feed.loadedAt = Date.now()
                feed.continueAt = feed.loadedAt
                feed.phase = "ready"
            }
            else { feed.phase = "error"; feed.error = "YouTube ничего не прислал" }
        })
    }
    // The row with this key (HomeScreen puts the music likes among these rows, so its indices are not ours).
    function moreOf(key, retry) {
        for (var i = 0; i < rows.length; i++) if (rows[i].key === key) { more(i, retry); return }
    }
    function more(i, retry) {
        var r = rows[i]
        if (!r || !r.next || _busy[r.key] === true || (r.failed && !retry)) return
        var b = _busy; b[r.key] = true; _busy = b
        var gen = _gen, key = r.key
        YouTube.get("more", { next: r.next }, function (ok, data) {
            if (gen !== feed._gen) return
            var bb = feed._busy; delete bb[key]; feed._busy = bb
            var idx = -1
            for (var k = 0; k < feed.rows.length; k++) if (feed.rows[k].key === key) idx = k
            if (idx < 0) return
            var cur = feed.rows[idx]
            if (!ok) { feed._setRow(idx, Object.assign({}, cur, { failed: true })); return }
            var completed = (cur.completed || []).concat([r.next])
            var incoming = Pages.itemsOf(data)
            if (cur.list.length && cur.list[0].kind === "video")
                incoming = incoming.filter(function (item) { return item.kind === "video" })
            feed._setRow(idx, Object.assign({}, cur, { list: Pages.appendItems(cur.list, incoming, false),
                next: Pages.nextCursor(data.next, completed), completed: completed, failed: false }))
        })
    }
    function _setRow(idx, row) {
        var copy = rows.slice()
        copy[idx] = row
        rows = copy
    }
}
