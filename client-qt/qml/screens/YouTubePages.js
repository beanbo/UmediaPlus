.pragma library

function itemsOf(data) {
    var out = []
    for (const section of (data.sections || [])) out = out.concat(section.items || [])
    return out
}

function appendItems(previous, incoming, playlist) {
    function key(item) {
        return playlist ? item.playlistEntry || "" : item.kind + ":" + item.id
    }
    const seen = new Set(previous.map(key))
    const out = previous.slice()
    for (const item of incoming) {
        const k = key(item)
        // An older gateway may omit the occurrence ID. A playlist may contain
        // the same video twice, so preserve occurrences with unknown identity.
        if (k && seen.has(k)) continue
        if (k) seen.add(k)
        out.push(item)
    }
    return out
}

function nextCursor(next, completed) {
    return next && completed.indexOf(next) < 0 ? next : ""
}
