.pragma library
// What a music collection is, who made it, and how its numbers read: shared by the album page
// (MusicAlbumScreen) and the player (MusicPlayerScreen), so both name a collection alike.

function str(v) { return (v === undefined || v === null) ? "" : String(v) }

// The audio source of an id the catalogue does not hold (a voice-search hit, a «Продолжить» card the
// daily shelf refresh has dropped): its prefix names it, as the gateway's ownerOf does.
function sourceFromId(id) {
    id = str(id)
    if (id.indexOf("ytm_") === 0) return "ytmusic"
    if (id.indexOf("subsonic_") === 0) return "subsonic"
    if (id.indexOf("music_") === 0) return "music"
    if (id.indexOf("podcast_") === 0) return "podcast"
    if (id.indexOf("abs_") === 0) return "audiobookshelf"
    return ""
}
// Spoken word (a podcast, an audiobook) behaves like video: it resumes, and it gets ±15 s buttons.
function isSpoken(source) { return source === "podcast" || source === "audiobookshelf" }
function sourceName(source) {
    return ({ ytmusic: "YouTube Music", subsonic: "Subsonic", music: "Музыка с ПК",
              podcast: "Подкасты", audiobookshelf: "Аудиокниги" })[source] || "Музыка"
}

// What the collection is and who made it. YouTube Music puts both into the card's `desc`
// ("Album • GUT1K", "Single • Ani Lorak", "EP • ENZRO"); a playlist's desc lists the artists it
// features; Subsonic and the PC's music folder put the artist there — or, for a folder without tags,
// a sentence («Альбом из вашей музыки.»), which is no artist. A voice-search hit is remembered as
// "Artist — Title" (RemoteRelay.searchMusic).
function about(id, desc, collTitle, type, source) {
    id = str(id)
    var d = str(desc), kind = "", artist = "", featured = "", spoken = isSpoken(source)
    if (id.indexOf("ytm_pl_RDAMVM") === 0) kind = "radio"     // a track's radio (the player's endless tail)
    else if (id.indexOf("ytm_pl_") === 0) kind = "playlist"
    else if (id.indexOf("ytm_song_") === 0) kind = "song"
    else if (id.indexOf("ytm_album_") === 0) kind = "album"
    else if (spoken) kind = source === "podcast" ? "podcast" : "audiobook"
    var kinds = { "album": "album", "альбом": "album", "single": "single", "сингл": "single",
                  "ep": "ep", "song": "song", "песня": "song", "трек": "song", "video": "song",
                  "видео": "song", "playlist": "playlist", "плейлист": "playlist" }
    var cut = d.indexOf(" • ")
    var head = cut > 0 ? d.substring(0, cut).toLowerCase() : ""
    if (cut > 0 && kinds[head] !== undefined) {
        if (kind === "" || kind === "album") kind = kinds[head]
        artist = d.substring(cut + 3)
    } else if (kind === "playlist" || kind === "radio") featured = d
    else if (!spoken && d.length > 0 && d.length <= 80
             && !(d.charAt(d.length - 1) === "." && d.split(" ").length > 3)) artist = d
    var title = str(collTitle)
    if (artist === "" && kind !== "playlist" && kind !== "radio") {
        var dash = title.indexOf(" — ")
        if (dash > 0) { artist = title.substring(0, dash); title = title.substring(dash + 3) }
    }
    if (kind === "") kind = str(type) === "movie" ? "song" : "album"
    return { kind: kind, artist: artist, featured: featured, title: title }
}
function kindLabel(kind) {
    return ({ album: "Альбом", single: "Сингл", ep: "EP", song: "Трек", playlist: "Плейлист",
              radio: "Радио", podcast: "Подкаст", audiobook: "Аудиокнига" })[kind] || "Альбом"
}

function plural(n, one, few, many) {
    var m10 = n % 10, m100 = n % 100
    if (m10 === 1 && m100 !== 11) return one
    if (m10 >= 2 && m10 <= 4 && (m100 < 12 || m100 > 14)) return few
    return many
}
function tracksWord(n) { return plural(n, "трек", "трека", "треков") }
function episodesWord(n) { return plural(n, "эпизод", "эпизода", "эпизодов") }

// "3:52", "1:02:03" — a track's length, as Metrolist prints it after the artist.
function clock(sec) {
    sec = Math.floor(Number(sec) || 0)
    if (sec <= 0) return ""
    var h = Math.floor(sec / 3600), m = Math.floor(sec / 60) % 60, s = sec % 60
    var ss = (s < 10 ? "0" : "") + s
    return h > 0 ? (h + ":" + (m < 10 ? "0" : "") + m + ":" + ss) : (m + ":" + ss)
}
// The rounded cover (a Shape whose ShapePath.fillItem is the artwork Image): where the picture lands.
// Qt lays the fill texture out from the shape's corner at its own PIXEL size divided by the device pixel
// ratio — not at the fill item's size. On the TV (dpr 2) a 544-720 px cover covered 272-360 units of a
// 620-unit square: the top-left corner held the picture and the rest was its edge smeared outwards
// (HA backlog 69cb9410); at dpr 1 the same texture overflowed the square and the cover came out zoomed.
// This is the fillTransform that fits it like Image.PreserveAspectCrop — the whole square covered, the
// proportions kept, centred: {s, tx, ty} for PlanarTransform.fromAffineMatrix(s, 0, 0, s, tx, ty).
// texW/texH: the Image's implicitWidth/Height, the loaded texture in pixels (sourceSize-capped).
function coverFit(w, h, texW, texH, dpr) {
    var d = dpr > 0 ? dpr : 1
    var ew = texW / d, eh = texH / d
    if (!(ew > 0 && eh > 0 && w > 0 && h > 0)) return { s: 1, tx: 0, ty: 0 }
    var s = Math.max(w / ew, h / eh)
    return { s: s, tx: (w - ew * s) / 2, ty: (h - eh * s) / 2 }
}

// "47 мин", "1 ч 14 мин" — a whole album.
function totalLabel(sec) {
    var m = Math.round((Number(sec) || 0) / 60)
    if (m <= 0) return ""
    var h = Math.floor(m / 60)
    return h > 0 ? (h + " ч" + (m % 60 > 0 ? " " + (m % 60) + " мин" : "")) : (m + " мин")
}
