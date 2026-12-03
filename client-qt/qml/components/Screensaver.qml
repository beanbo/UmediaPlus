import QtQuick
import App

// The launcher's screensaver (Launcher.idle → Main.qml): a new 4K photograph every 45 s with a slow
// Ken Burns drift and a crossfade, the time and date, and the photo's credit. The photographs are
// Wikimedia Commons «Pictures of the day» (free licences; the credit line names the author), picked
// from random days of the last ten years and fetched at 3840 px — decoded at the UI's own resolution
// (plus headroom for the drift), since the interface surface is 1920x1080.
Item {
    id: saver
    anchors.fill: parent
    property bool active: false
    property int slideMs: 45000
    opacity: active ? 1 : 0
    visible: opacity > 0.01
    Behavior on opacity { NumberAnimation { duration: Theme.motionMs(900); easing.type: Easing.InOutQuad } }

    // Calm video instead of the photographs (APK 63, the owner, 19.10.2026: «спокойные живые видеоряды, например
    // едущий поезд»). Main.qml plays one of these in the ordinary video player in its `ambient` mode (no chrome,
    // no sound — the gateway hands the picture apart from the sound and the sound is left out), from a random
    // minute; the photographs stay the fallback (a player already on screen, a failed stream).
    //
    // Themes, not a flat list (the owner, 20.10.2026: «заебали меня поезда, я хочу больше разнообразия»; the
    // train rides are gone — 10 of the 13 daytime films were trains). A theme is drawn first, then a film inside
    // it, so a theme with more films is not shown more often. `months` limits a theme to its season (snow also
    // comes while it snows outside); the weather outside (HA through Haiku.saverInfo) weighs the matching theme
    // up, and the season's own theme counts double. YouTube ids, all with an H.264 ≤1080p picture and public
    // (checked 21.10 with yt-dlp). `when`: "night" ones are dark enough for 21:00–7:00, "day" ones too bright
    // for it, "any" both. `fps`: the frame rate of that 1080p picture — 30 or 60 only (50 tolerated). The living
    // room panel has one mode, 1080p 60 Hz, and cannot switch: 24/25 fps films judder there (3:2 pulldown,
    // «не хватает FPS», 21.10 — the first theme list had 21 such films, all replaced).
    readonly property var themes: ({
        fire:      { name: "Камин" },
        reef:      { name: "Риф и аквариум" },
        sea:       { name: "Море" },
        forest:    { name: "Лес и водопады" },
        mountains: { name: "Горы" },
        aerial:    { name: "С высоты" },
        city:      { name: "Ночной город" },
        sky:       { name: "Небо, звёзды и сияние" },
        rain:      { name: "Дождь" },
        snow:      { name: "Снегопад", months: [11, 12, 1, 2, 3] },
        space:     { name: "Земля из космоса" },
        water:     { name: "Озёра и пруды" },
        autumn:    { name: "Осень", months: [9, 10, 11] },
        spring:    { name: "Весна", months: [3, 4, 5] },
        summer:    { name: "Лето", months: [6, 7, 8] }
    })
    // Kids mode (docs/27-kids-mode.md): calm nature only — the reef, the sea, forests, the sky, the seasons.
    // No fire, no night city, no rain.
    readonly property var kidsThemes: ["reef", "sea", "forest", "water", "sky", "space", "mountains", "aerial",
                                       "snow", "spring", "summer", "autumn"]
    readonly property var videos: [
        { t: "fire", id: "6VB4bgiB0yA", title: "Камин", by: "Fireplace 4K", min: 600, fps: 50, when: "any" },
        { t: "fire", id: "mSX3OyW9Rao", title: "Вечер у камина", by: "Fireplace 4K", min: 715, fps: 60, when: "any" },
        { t: "fire", id: "GEbQVdX-YZM", title: "Камин крупным планом", by: "Fireplace 4K", min: 600, fps: 30, when: "any" },
        { t: "fire", id: "h_mU2xjuGfo", title: "Берёзовые дрова в камине", by: "Fireplace For Your Home", min: 539, fps: 30, when: "any" },
        { t: "fire", id: "RAX_I4AgjiU", title: "Костёр у озера на закате", by: "Beautiful Relaxation", min: 480, fps: 30, when: "any" },
        { t: "reef", id: "eHxbMa2RVTQ", title: "Коралловый риф в аквариуме", by: "Aura Video Art", min: 120, fps: 60, when: "any" },
        { t: "reef", id: "_kvEuReNgsw", title: "Аквариум с рыбами кораллового рифа", by: "Peaceful Relaxation", min: 715, fps: 30, when: "any" },
        { t: "reef", id: "HHi8qOtHnhE", title: "Аквариумы мечты", by: "comadyret", min: 120, fps: 60, when: "any" },
        { t: "reef", id: "sEH3pOhj0xs", title: "Неоновые медузы", by: "Cat Trumpet", min: 360, fps: 60, when: "any" },
        { t: "reef", id: "G52dUQLxPzg", title: "Под водой", by: "Nature Relaxation Films", min: 671, fps: 30, when: "any" },
        { t: "sea", id: "jEnd8JIMii4", title: "Закат и волны", by: "egawauemon", min: 60, fps: 30, when: "night" },
        { t: "sea", id: "k3ftlbnbwuc", title: "Море под полной луной", by: "Naturaleza Viva", min: 693, fps: 30, when: "night" },
        { t: "sea", id: "4NqLJ7BKLMQ", title: "Закат на тропическом пляже", by: "Nature Soundscapes", min: 605, fps: 30, when: "night" },
        { t: "sea", id: "BNTs6-pNFRk", title: "Тропический пляж и пальмы", by: "Nature Zilla", min: 604, fps: 30, when: "day" },
        { t: "sea", id: "8HDjaAV_12s", title: "Океан у Сейшельских островов", by: "Luxury Island", min: 715, fps: 60, when: "day" },
        { t: "sea", id: "onOEns_MnC4", title: "Полёт к тропическому острову", by: "LoungeV Films", min: 62, fps: 30, when: "day" },
        { t: "forest", id: "sa2JCQ1Dils", title: "Водопад в лесу", by: "Nature Zilla", min: 602, fps: 30, when: "day" },
        { t: "forest", id: "29XymHesxa0", title: "Лесная речка", by: "Naturescapes", min: 180, fps: 60, when: "day" },
        { t: "forest", id: "X_O-0fYQT8g", title: "Европейский лес", by: "Relaxation Film", min: 191, fps: 30, when: "day" },
        { t: "forest", id: "F4waBOxXCcg", title: "Горный водопад и река", by: "Nature Zilla", min: 606, fps: 30, when: "day" },
        { t: "mountains", id: "WWn4lfNQy2s", title: "Доломитовые Альпы", by: "Relaxation Film", min: 197, fps: 30, when: "day" },
        { t: "mountains", id: "BTMjD7_evjE", title: "Альпы", by: "Scenic Relaxation", min: 61, fps: 30, when: "day" },
        { t: "mountains", id: "Rsj1trYwKHE", title: "Швейцарские Альпы", by: "Beautiful World 4k", min: 715, fps: 30, when: "day" },
        { t: "mountains", id: "qS8eHV7b6zw", title: "Альпы зимой", by: "Beautiful World 4k", min: 715, fps: 30, when: "day", months: [12, 1, 2, 3] },
        { t: "aerial", id: "lM02vNMRRB0", title: "Земля с высоты", by: "Nature Relaxation Films", min: 420, fps: 30, when: "day" },
        { t: "aerial", id: "ftlvreFtA2A", title: "Над Норвегией", by: "Nature Relaxation Films", min: 57, fps: 30, when: "day" },
        { t: "aerial", id: "b7Cl7S0pLRw", title: "Острова с высоты", by: "Nature Relaxation Films", min: 481, fps: 30, when: "day" },
        { t: "aerial", id: "a-8XiE7W7u4", title: "Красивейшие места мира", by: "Beautiful World 4K", min: 236, fps: 60, when: "day" },
        { t: "aerial", id: "KwANgrt1hoA", title: "Исландия", by: "Relaxation Landscapes", min: 240, fps: 30, when: "day" },
        { t: "aerial", id: "Ik4T_FMKDio", title: "Зимняя Норвегия с высоты", by: "4K Relaxation Channel", min: 538, fps: 60, when: "day", months: [12, 1, 2, 3] },
        { t: "city", id: "0nTO4zSEpOs", title: "Ночная прогулка по Сибуе, Токио", by: "Virtual Japan", min: 108, fps: 30, when: "night" },
        { t: "city", id: "6y5CqAHxGX0", title: "Ночной Манхэттен, 8-я авеню", by: "Walks and the City", min: 715, fps: 30, when: "night" },
        { t: "city", id: "NHPBjb7Sj2g", title: "Ночной Стамбул и Босфор с высоты", by: "Anatolian Airwaves", min: 715, fps: 30, when: "night" },
        { t: "city", id: "ZqJxv5PiPJo", title: "Ночной Нью-Йорк с высоты", by: "the Dronalist", min: 77, fps: 30, when: "night" },
        { t: "sky", id: "B5unCXpegAw", title: "Звёздное небо", by: "Nature Relaxation Films", min: 480, fps: 30, when: "night" },
        { t: "sky", id: "T75IKSXVXlc", title: "Северное сияние, Аляска", by: "Nature Relaxation Films", min: 149, fps: 30, when: "night" },
        { t: "sky", id: "miqbNFmbN2Q", title: "Северное сияние", by: "Relaxing Music Source", min: 180, fps: 30, when: "night" },
        { t: "sky", id: "5tr9l8hE74M", title: "Звёзды над облаками", by: "Night Sky Time Lapse", min: 604, fps: 30, when: "night" },
        { t: "sky", id: "1VMI7nffU-Q", title: "Голубое небо", by: "Aerial Earth", min: 619, fps: 30, when: "day" },
        { t: "sky", id: "Y8ACyHYsb6Q", title: "Над облаками", by: "Cloud 9", min: 59, fps: 60, when: "day" },
        { t: "sky", id: "MLm07I49RiE", title: "Полёт сквозь облака", by: "Aerial Earth", min: 124, fps: 30, when: "day" },
        { t: "rain", id: "2y2Z06hVmWE", title: "Дождливая ночь в Сибуе", by: "Abao Vision", min: 129, fps: 60, when: "night" },
        { t: "rain", id: "ufskJSgaLfI", title: "Ливень ночью в Токио", by: "4K Japan", min: 249, fps: 60, when: "night" },
        { t: "rain", id: "f8biXsnWJS0", title: "Дождь над Токио", by: "Calmbience", min: 600, fps: 30, when: "any" },
        { t: "rain", id: "SMAW3uW3VgU", title: "Дождь за окном, Нью-Йорк", by: "Window Scenes", min: 715, fps: 30, when: "any" },
        { t: "rain", id: "SnUBb-FAlCY", title: "Дождь на лесной тропе", by: "Relaxed ASMR", min: 170, fps: 30, when: "day" },
        { t: "rain", id: "VvRYTtOb3JA", title: "Прогулка по лесу под дождём", by: "New England Exploration", min: 51, fps: 60, when: "day" },
        { t: "rain", id: "hMxlDbv-rec", title: "Прогулка под дождём по лесной дороге", by: "The Indian Ambience", min: 240, fps: 60, when: "day" },
        { t: "rain", id: "x7SQaDTSrVg", title: "Дождь за окном лесного дома ночью", by: "The Relaxing Town", min: 615, fps: 30, when: "night" },
        { t: "snow", id: "QbJ0siXX66M", title: "Снегопад в лесу", by: "Relaxing Sounds Of Nature", min: 120, fps: 50, when: "day" },
        { t: "snow", id: "CUIdMusnugs", title: "Зимняя сказка", by: "Nature Relaxation Films", min: 671, fps: 30, when: "day" },
        { t: "snow", id: "F8MN0o6RS9o", title: "Снегопад на Таймс-сквер", by: "Nomadic Ambience", min: 75, fps: 60, when: "any" },
        { t: "snow", id: "Pms5ZBzZBAM", title: "Снегопад ночью, Финляндия", by: "Scenes By Sevy", min: 175, fps: 60, when: "night" },
        { t: "snow", id: "TArU4_cwE6M", title: "Снежная ночь в Сеуле", by: "Seoul Walker", min: 118, fps: 60, when: "night" },
        { t: "snow", id: "2QOjh8-ggKY", title: "Снегопад ночью, Швеция", by: "Walking Viking", min: 95, fps: 60, when: "night" },
        { t: "snow", id: "fAq1Pyh4udY", title: "Снегопад ночью в Токио", by: "Virtual Japan", min: 53, fps: 60, when: "night" },
        { t: "space", id: "7KXGZAEWzn0", title: "Орбита: Земля с МКС", by: "Seán Doran", min: 93, fps: 60, when: "any" },
        { t: "space", id: "alJMoaKpV_E", title: "Земля с МКС в реальном времени", by: "Seán Doran", min: 446, fps: 60, when: "any" },
        { t: "water", id: "ze1Vapsw4Tc", title: "Акваскейп", by: "AQUALIO", min: 180, fps: 60, when: "any" },
        { t: "water", id: "Se5NjX-cM5I", title: "Озеро Морейн, Канада", by: "Naturescapes", min: 180, fps: 30, when: "day" },
        { t: "water", id: "GovZkJbxe7g", title: "Рассвет на реке Мерсед, Йосемити", by: "Naturescapes", min: 360, fps: 30, when: "day" },
        { t: "water", id: "aC8GBmutlzM", title: "Горная река, Монтана", by: "Nature's Eye", min: 180, fps: 30, when: "day" },
        { t: "autumn", id: "FcMqTYI9Dc4", title: "Осенний Орегон", by: "Beautiful World 4k", min: 715, fps: 30, when: "day" },
        { t: "autumn", id: "AuiYCeAnNKw", title: "Осень в Новой Англии с высоты", by: "4K Relaxation Channel", min: 235, fps: 30, when: "day" },
        { t: "autumn", id: "kRkpD1zWB_4", title: "Осень в Сибири с высоты", by: "4K Relaxation Channel", min: 168, fps: 30, when: "day" },
        { t: "autumn", id: "GLei6Y4McIs", title: "Осень в красивейших местах мира", by: "Beautiful World 4K", min: 240, fps: 30, when: "day" },
        { t: "autumn", id: "szRyk93Lx4E", title: "Осенняя Новая Англия", by: "Beautiful World 4k", min: 715, fps: 30, when: "day" },
        { t: "spring", id: "mdoZdXBpYzU", title: "Краски весны", by: "Beautiful World 4k", min: 715, fps: 30, when: "day" },
        { t: "spring", id: "bUHCKdBPyuI", title: "Ранняя сакура под Токио", by: "Virtual Japan", min: 174, fps: 60, when: "day" },
        { t: "spring", id: "Gks5nUdrlGg", title: "Весенний Киото", by: "Peaceful World 4K", min: 182, fps: 30, when: "day" },
        { t: "spring", id: "YNgo_hd31g0", title: "Цветущая сакура", by: "Beautiful World 4k", min: 715, fps: 30, when: "day" },
        { t: "spring", id: "AEE5vALCqKc", title: "Япония в сезон сакуры", by: "Beautiful World 4k", min: 715, fps: 60, when: "day" },
        { t: "summer", id: "ipf7ifVSeDU", title: "Луг с полевыми цветами", by: "Calmed By Nature", min: 483, fps: 30, when: "day" },
        { t: "summer", id: "-ESiRvjgFgc", title: "Швейцарские деревни летом", by: "The Traveler", min: 153, fps: 60, when: "day" },
        { t: "summer", id: "WzJtUklE0Cc", title: "Озеро Комо", by: "Beautiful World 4k", min: 715, fps: 30, when: "day" },
        { t: "summer", id: "ZLL-NxGW-28", title: "Над озером Тахо", by: "Beautiful World 4k", min: 715, fps: 30, when: "day" }
    ]
    property var recentThemes: []   // the last three, left out of the draw
    property var recentVideos: []   // the last twelve, left out inside a theme while it has others
    // «Мне огонь больше нравится» (Яна, 09.11.2026): the theme asked for by voice (`screensaver {theme}`), kept for
    // every ride until the saver closes (Main.stopAmbient). Its films come at any hour and in any month — asked
    // for is asked for; in kids mode only a kids theme.
    property string wantTheme: ""
    function themeAllowed(k) {
        return saver.themes[k] !== undefined && (!KidsMode.active || saver.kidsThemes.indexOf(k) >= 0)
    }

    // The library on the HDD (the owner, 25.10.2026: «кешировать видео заставки на нашем жёстком диске, а не
    // стримить их каждый раз»): tools/saver_cache keeps a piece of each film of the season (at most 1080p
    // since 03.11.2026 — the panel's own size; older 4K pieces are re-fetched a few a night — 6–40 min of it) in
    // <HDD>\.saver, re-cut monthly, and lists them in its
    // manifest.json; the gateway serves that hidden folder under /local, as it serves the HDD's films. A film
    // with a piece there plays from the LAN — no yt-dlp, no YouTube, at once — and such films are drawn first.
    // Without the gateway, before the first fetch or while the HDD fails: the streams, as before.
    property var library: ({})      // YouTube id -> {url, durS}
    property var failedPieces: ({})
    property var libraryRequest: null
    Timer { id:manifestDeadline; interval:6000; onTriggered:{
        const old=saver.libraryRequest; saver.libraryRequest=null; if(old) old.abort()
    } }
    property int libraryCount: 0
    property double libraryAt: 0
    function refreshLibrary() {
        var base = Streams.gateway()
        if (base === "" || libraryRequest) return
        saver.libraryAt = Date.now()
        var x = new XMLHttpRequest()
        libraryRequest=x; manifestDeadline.restart()
        x.onreadystatechange = function () {
            if (x.readyState !== XMLHttpRequest.DONE || saver.libraryRequest!==x) return
            saver.libraryRequest=null; manifestDeadline.stop()
            if (x.status !== 200) return    // no library yet / an older gateway / the HDD asleep: keep what we had
            try {
                var manifest = JSON.parse(x.responseText)
                if (manifest.standby && manifest.standby.sha256) StandbyClip.refresh(String(manifest.standby.sha256))
                var items = manifest.items || [], lib = {}, n = 0
                for (var i = 0; i < items.length; i++) {
                    var it = items[i]
                    if (!it || !it.id || !it.file || !(it.durS > 0)) continue
                    lib[it.id] = { url: base + "/local/.saver/" + encodeURIComponent(it.file), durS: Number(it.durS) }
                    n++
                }
                saver.library = lib
                if (n !== saver.libraryCount) DebugRelay.mark("saver library: " + n + " pieces on the HDD")
                saver.libraryCount = n
            } catch (e) { }
        }
        x.open("GET", base + "/local/.saver/manifest.json")
        x.send()
    }
    function libraryFailed(id, url) {
        const failed = Object.assign({}, failedPieces)
        failed[id] = {url:url, until:Date.now()+30*60000}
        failedPieces = failed
        DebugRelay.mark("saver library: skipped failed piece " + id)
        Wanted.checkDisk()
        refreshLibrary()
    }
    Timer { interval: 3 * 3600 * 1000; repeat: true; running: true; onTriggered: saver.refreshLibrary() }
    // HA's condition now → the theme it asks for, and how much more often.
    function weatherBoost(cond) {
        if (cond === "rainy" || cond === "pouring" || cond === "lightning-rainy") return { t: "rain", w: 4 }
        if (cond === "snowy" || cond === "snowy-rainy") return { t: "snow", w: 4 }
        if (cond === "clear-night") return { t: "sky", w: 3 }
        if (cond === "fog" || cond === "cloudy") return { t: "fire", w: 2 }
        return null
    }
    function seasonTheme(m) { return m >= 3 && m <= 5 ? "spring" : m >= 6 && m <= 8 ? "summer" : m >= 9 && m <= 11 ? "autumn" : "snow" }
    // One for now: a theme by weight (each 1, the season's 2, the weather's ×), then a film of it the hour
    // allows, never one of the last few; a random minute away from both ends (the opening and closing titles).
    // With the HDD library: only themes with a piece on the disk (the weather's theme still comes when it has
    // none — it streams), and inside a theme the films with a piece; a random point of that piece, at least
    // four minutes before its end.
    function pickVideo(retryLocal) {
        var d = new Date(), h = d.getHours(), m = d.getMonth() + 1, night = h >= 21 || h < 7
        var boost = weatherBoost(String((Haiku.saverInfo || {}).outCond || ""))
        Haiku.refreshSaverInfo()   // fresh for the next pick (no-op without an HA token)
        if (Date.now() - saver.libraryAt > 3600 * 1000) saver.refreshLibrary()   // for the next pick
        var lib = saver.library
        function fits(v) {
            return (v.when === "any" || (v.when === "night") === night) && (!v.months || v.months.indexOf(m) >= 0)
        }
        function onDisk(v) {
            var piece=lib[v.id], blocked=saver.failedPieces[v.id]
            return piece !== undefined && (!blocked || blocked.url!==piece.url || blocked.until<=Date.now())
        }
        var fromDisk = saver.videos.some(function (v) { return fits(v) && onDisk(v) })
        function draw(skipRecent, kidsOnly) {
            var pool = []
            for (var k in saver.themes) {
                if (kidsOnly && saver.kidsThemes.indexOf(k) < 0) continue
                var th = saver.themes[k]
                var forced = boost && boost.t === k
                if (th.months && th.months.indexOf(m) < 0 && !forced) continue
                if (skipRecent && saver.recentThemes.indexOf(k) >= 0) continue
                if (!saver.videos.some(function (v) { return v.t === k && fits(v) && (!fromDisk || (forced && !retryLocal) || onDisk(v)) })) continue
                var w = (k === seasonTheme(m) ? 2 : 1) * (forced ? boost.w : 1)
                pool.push({ k: k, w: w })
            }
            return pool
        }
        var kids = KidsMode.active
        var pool = draw(true, kids)
        if (pool.length === 0) pool = draw(false, kids)
        if (pool.length === 0) pool = draw(false, false)   // no calm theme fits this hour: any, rather than none
        var total = pool.reduce(function (s, p) { return s + p.w }, 0), r = Math.random() * total, theme = pool[0].k
        for (var i = 0; i < pool.length; i++) { r -= pool[i].w; if (r < 0) { theme = pool[i].k; break } }
        var films = saver.videos.filter(function (v) { return v.t === theme && fits(v) })
        if (saver.wantTheme !== "" && saver.themeAllowed(saver.wantTheme) && (!retryLocal || !fromDisk || saver.videos.some(function(v){return v.t===saver.wantTheme && fits(v) && onDisk(v)}))) {
            theme = saver.wantTheme
            var asked = saver.videos.filter(function (v) { return v.t === theme })
            films = asked.filter(fits)
            if (films.length === 0) films = asked
        }
        var stored = films.filter(onDisk)
        if (stored.length > 0) films = stored
        var fresh = films.filter(function (v) { return saver.recentVideos.indexOf(v.id) < 0 })
        if (fresh.length > 0) films = fresh
        var v = films[Math.floor(Math.random() * films.length)]
        saver.recentThemes = [theme].concat(saver.recentThemes).slice(0, 3)
        saver.recentVideos = [v.id].concat(saver.recentVideos).slice(0, 12)
        var piece = onDisk(v) ? lib[v.id] : null
        if (piece) {
            var last = Math.max(0, piece.durS - 240)
            return { id: v.id, title: v.title, by: v.by, theme: theme, url: piece.url, lengthMs:piece.durS*1000,
                     posMs: Math.round(Math.random() * last * 1000) }
        }
        var from = Math.min(5, v.min / 4), to = Math.max(from + 1, v.min - 25)
        return { id: v.id, title: v.title, by: v.by, theme: theme,
                 posMs: Math.round((from + Math.random() * (to - from)) * 60000) }
    }

    property var queue: []        // [{url, title, author}]
    property int fetching: 0
    property int failures: 0
    property int shown: 0

    Rectangle { anchors.fill: parent; color: "#05060a" }

    function stripHtml(s) { return String(s || "").replace(/<[^>]+>/g, "").replace(/\s+/g, " ").trim() }
    function randomDay() {
        var from = new Date(2016, 0, 1).getTime(), to = Date.now() - 2 * 86400000
        var d = new Date(from + Math.random() * (to - from))
        function two(n) { return (n < 10 ? "0" : "") + n }
        return d.getFullYear() + "-" + two(d.getMonth() + 1) + "-" + two(d.getDate())
    }
    function fetchOne() {
        if (saver.fetching >= 2 || saver.queue.length >= 4) return
        saver.fetching++
        var url = "https://commons.wikimedia.org/w/api.php?action=query&format=json&origin=*&generator=images"
                + "&titles=Template:Potd/" + randomDay()
                + "&prop=imageinfo&iiprop=url|size|mime|extmetadata&iiurlwidth=3840"
                + "&iiextmetadatafilter=Artist|ObjectName&iiextmetadatalanguage=ru"
        var x = new XMLHttpRequest()
        x.onreadystatechange = function () {
            if (x.readyState !== XMLHttpRequest.DONE) return
            saver.fetching--
            var added = false
            try {
                var pages = (JSON.parse(x.responseText).query || {}).pages || {}
                for (var k in pages) {
                    var ii = (pages[k].imageinfo || [])[0]
                    if (!ii || ii.mime !== "image/jpeg" || ii.width < ii.height * 1.3 || ii.width < 2400) continue
                    var md = ii.extmetadata || {}
                    saver.queue.push({ url: ii.thumburl || ii.url,
                                       title: stripHtml((md.ObjectName || {}).value) || stripHtml(pages[k].title).replace(/^File:/, "").replace(/\.jpe?g$/i, ""),
                                       author: stripHtml((md.Artist || {}).value) })
                    added = true
                }
            } catch (e) { }
            if (!added) saver.failures++
            else saver.failures = 0
            saver.queueChanged()
            if (saver.queue.length < 3 && saver.failures < 12) Qt.callLater(fetchOne)
            if (saver.active && cur.source == "" && saver.queue.length > 0) next()
        }
        x.open("GET", url)
        x.send()
    }

    // Two layers: the one on top fades in over the other, then they swap roles.
    property Item cur: a
    property Item nxt: b
    function next() {
        if (saver.queue.length === 0) { fetchOne(); return }
        var it = saver.queue.shift()
        saver.queueChanged()
        nxt.credit = it
        nxt.source = it.url
        fetchOne()
    }
    function swap() {
        var t = cur; cur = nxt; nxt = t
        cur.z = 2; nxt.z = 1
        cur.kenBurns()
        // From 0 on the GUI side too: the animator below runs on the render thread and writes the property
        // back only at its end, so without this the new photo could show at its old opacity for a frame.
        cur.opacity = 0
        fade.restart()
        credit.text = (cur.credit.title || "") + (cur.credit.author ? "  ·  " + cur.credit.author : "")
                      + "  ·  Wikimedia Commons, картина дня"
        saver.shown++
    }
    // Animators (perf-audit-2026-11-03 P10), here and in the Ken Burns drift: they run on the render
    // thread, with no property writes and no binding updates on the GUI thread on every frame.
    OpacityAnimator { id: fade; target: saver.cur; from: 0; to: 1; duration: 2400; easing.type: Easing.InOutQuad }
    // The drift (48 s) and the fade used to keep running after the screensaver closed — a minute of
    // frames for a picture nobody saw, right while the user was back in the app. Stopped once the
    // saver is gone (`visible`: after its own fade-out); onActiveChanged starts the drift again. A fade
    // cut short is finished by hand, or the photo would come back half-transparent next time.
    onVisibleChanged: if (!visible) {
        if (fade.running) { fade.stop(); saver.cur.opacity = 1 }
        a.halt(); b.halt()
    }

    // Decoded at 2200 px wide: a downscale, never an upscale — fetchOne() queues only landscape photos at
    // least 2400 px wide and asks Wikimedia for 3840-px thumbnails — and about one decoded pixel per
    // panel pixel: a slide is drawn 1.12 × 1920 = 2150 px wide (one stage px is one panel px on the
    // TV), zoomed up to 1.09 more by the drift. Two slides, ~13 MB each; anything smaller would show
    // the zoom. (No sourceSize.height: with Crop the larger ratio wins, which would upscale a panorama.)
    component Slide: Image {
        id: slide
        property var credit: ({})
        width: saver.width * 1.12; height: saver.height * 1.12
        // Centred by position, not anchors: the XAnimator/YAnimator below move x and y, which anchors
        // would hold in place. kenBurns() re-centres before each drift.
        x: (saver.width - width) / 2
        y: (saver.height - height) / 2
        fillMode: Image.PreserveAspectCrop
        asynchronous: true
        cache: false
        sourceSize.width: 2200
        opacity: 0
        function kenBurns() {
            drift.stop()
            var cx = (saver.width - width) / 2, cy = (saver.height - height) / 2
            scale = 1.0; x = cx; y = cy
            if (Settings.reduceMotion) return
            dx.from = cx; dx.to = cx + (Math.random() - 0.5) * saver.width * 0.07
            dy.from = cy; dy.to = cy + (Math.random() - 0.5) * saver.height * 0.07
            drift.start()
        }
        function halt() { drift.stop() }
        Connections {
            target: Settings
            function onChanged() { if (Settings.reduceMotion && drift.running) slide.kenBurns() }
        }
        ParallelAnimation {
            id: drift
            ScaleAnimator { target: slide; from: 1.0; to: 1.09; duration: saver.slideMs + 3000; easing.type: Easing.Linear }
            XAnimator { id: dx; target: slide; duration: saver.slideMs + 3000 }
            YAnimator { id: dy; target: slide; duration: saver.slideMs + 3000 }
        }
        onStatusChanged: {
            if (status === Image.Ready && slide === saver.nxt) saver.swap()
            if (status === Image.Error && slide === saver.nxt) saver.next()
        }
    }
    Slide { id: a }
    Slide { id: b }

    Timer {
        interval: saver.slideMs; repeat: true; running: saver.active
        onTriggered: saver.next()
    }
    onActiveChanged: {
        if (active) {
            if (queue.length === 0) fetchOne()
            if (cur.status !== Image.Ready) next()
            else cur.kenBurns()
        }
    }
    // The first photo and the HDD's list, before the saver is needed — 20 s after start, not during it (03.11.2026,
    // startup): this was the app's first XMLHttpRequest and first https request, 100–180 ms of the GUI thread on the
    // emulator inside the very creation of the window, for a saver that comes after 5 minutes at the earliest
    // (onActiveChanged above fetches at once if it comes sooner). The HDD's list, a plain http request to the
    // gateway on the LAN, comes 3 s after start: a saver forced in the first 20 s («Трой, заставка» right after
    // the app came up) otherwise found no list, streamed from YouTube, and a 503 there turned the video
    // screensaver off for 30 minutes (03.11.2026, emulator).
    Timer { running: true; interval: 3000; onTriggered: saver.refreshLibrary() }
    Timer { running: true; interval: 20000; onTriggered: { if (saver.queue.length === 0) saver.fetchOne() } }

    // Legibility for the text: darken the top-left and the bottom.
    Rectangle {
        z: 3; anchors.fill: parent
        gradient: Gradient {
            GradientStop { position: 0.0; color: Qt.rgba(0, 0, 0, 0.45) }
            GradientStop { position: 0.40; color: "transparent" }
            GradientStop { position: 0.66; color: "transparent" }
            GradientStop { position: 1.0; color: Qt.rgba(0, 0, 0, 0.55) }
        }
    }
    Column {
        z: 4
        x: 96; y: 72
        Text {
            id: clock
            color: "#ffffff"; font.family: Theme.font; font.pixelSize: 132; font.weight: 300
            style: Text.Raised; styleColor: Qt.rgba(0, 0, 0, 0.25)
        }
        Text {
            id: date
            color: Qt.rgba(1, 1, 1, 0.82); font.family: Theme.font; font.pixelSize: 34; font.weight: 500
        }
        SaverWeather { active: saver.active }   // the weather and the living room (APK 65)
    }
    // «Продолжить смотреть» (Main.qml binds Home's first continue card; OK opens it), above the credit.
    // Not `next`: that name is the photographs' next() (a property of the same name shadows the method).
    property var continueEntry: null
    SaverNext {
        z: 4
        x: 96; anchors.bottom: credit.top; anchors.bottomMargin: 28
        entry: saver.continueEntry
    }
    Timer {
        interval: 1000; repeat: true; triggeredOnStart: true; running: saver.visible
        onTriggered: {
            var d = new Date()
            clock.text = Qt.formatTime(d, "HH:mm")
            date.text = d.toLocaleDateString(Qt.locale("ru_RU"), "dddd, d MMMM")
        }
    }
    Text {
        id: credit
        z: 4
        x: 96; anchors.bottom: parent.bottom; anchors.bottomMargin: 56
        width: parent.width - 192
        color: Qt.rgba(1, 1, 1, 0.62); font.family: Theme.font; font.pixelSize: 20; font.weight: 500
        elide: Text.ElideRight
    }
    // The music player playing under the photographs (Main.forceSaver, «Трой, открой заставку» over music):
    // what plays, in the top-right corner, across from the clock. Its host contract: cover, trackTitle,
    // trackArtist, nowPlaying, nowPositionMs, nowDurationMs (MusicPlayerScreen).
    property var music: null
    Rectangle {
        id: musicCard
        z: 4
        visible: saver.music !== null && String(saver.music.trackTitle || "") !== ""
        anchors.right: parent.right; anchors.rightMargin: 96
        y: 88
        width: 600; height: 152
        radius: 24
        color: Qt.rgba(0, 0, 0, 0.42)
        Rectangle {
            id: musicArt
            x: 16; y: 16
            width: 120; height: 120
            radius: 14
            color: Qt.rgba(1, 1, 1, 0.08)
            clip: true
            Image {
                anchors.fill: parent
                source: saver.music ? String(saver.music.cover || "") : ""
                fillMode: Image.PreserveAspectCrop
                asynchronous: true
                sourceSize.width: 240; sourceSize.height: 240
            }
        }
        Column {
            anchors.left: musicArt.right; anchors.leftMargin: 22
            anchors.right: parent.right; anchors.rightMargin: 24
            anchors.verticalCenter: parent.verticalCenter
            spacing: 6
            Text {
                width: parent.width
                text: saver.music ? String(saver.music.trackTitle || "") : ""
                color: "#ffffff"; font.family: Theme.font; font.pixelSize: 30; font.weight: 600
                elide: Text.ElideRight
            }
            Text {
                width: parent.width
                visible: text !== ""
                text: saver.music ? String(saver.music.trackArtist || "") : ""
                color: Qt.rgba(1, 1, 1, 0.72); font.family: Theme.font; font.pixelSize: 24; font.weight: 500
                elide: Text.ElideRight
            }
            Item {
                width: parent.width; height: 14
                Rectangle {
                    anchors.verticalCenter: parent.verticalCenter
                    width: parent.width; height: 4; radius: 2
                    color: Qt.rgba(1, 1, 1, 0.22)
                    Rectangle {
                        height: parent.height; radius: 2
                        color: "#ffffff"
                        width: (saver.music && saver.music.nowDurationMs > 0)
                               ? parent.width * Math.min(1, saver.music.nowPositionMs / saver.music.nowDurationMs) : 0
                    }
                }
            }
            Text {
                visible: saver.music !== null && saver.music.nowPlaying !== true
                text: "На паузе"
                color: Qt.rgba(1, 1, 1, 0.6); font.family: Theme.font; font.pixelSize: 20
            }
        }
    }
    Text {
        z: 4
        anchors.right: parent.right; anchors.rightMargin: 96
        anchors.bottom: parent.bottom; anchors.bottomMargin: 56
        text: "Любая кнопка — вернуться"
        color: Qt.rgba(1, 1, 1, 0.38); font.family: Theme.font; font.pixelSize: 18
    }
}
