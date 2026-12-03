import QtQuick
import App

// «Настройки детского режима» (docs/27-kids-mode.md, the plan's mockup 7): what the grown-ups decide about kids mode,
// on one screen. Opened in the grown-ups' mode from «Кто смотрит»; it asks the kids PIN at once — the child left with
// the grown-ups' TV must not change the PIN or the limits — and keeps it while it is open. Every change goes to the
// gateway's kids profile (KidsMode.saveSettings → POST /api/profiles with the PIN): the age, the PIN, the day's
// minutes, bedtime, the row of episodes and its break. The rest leads on: «Что можно детям» (the list, its own screen,
// the PIN not asked again), the YouTube channels and the song playlists (take one away here; they are added on the
// channel's or playlist's page), the voices that may leave the mode, the remote's «Домой» (the TV's settings).
// «Сам включается»: the days and hours kids mode turns itself on on the TV (KidsMode, the profile's limits).
// «Что смотрели»: the report over the screen (KidsReport) — the week by days, and what was watched how long.
// «Просьбы»: what the child asked Трой for (the gateway's server/KidsAsk.h) — ←→ picks «Разрешить» / «Не сегодня» /
// «Нельзя», OK sends it; the child sees the answer on the kids Home.
// ↑↓ pick a row, ←→ change a value, OK opens; a change is sent a moment after the last press.
FocusScope {
    id: page
    signal back()
    signal openList(string pin)          // «Что можно детям», the PIN already given

    property string pin: ""
    property var s: ({})                  // the gateway's: maxAge, weekdayMin, weekendMin, bedFrom, bedTo, inRow, breakMin, auto, …
    property bool loading: false
    property string error: ""
    property var dirty: ({})              // what changed here and is not sent yet
    property string status: ""
    property bool statusBad: false
    property var listCounts: ({ ok: -1, pending: 0 })

    function open() {
        pin = ""; s = ({}); error = ""; dirty = ({}); status = ""; statusBad = false
        listCounts = { ok: -1, pending: 0 }
        ri = 0; overlay = ""
        report.close()
        pinPad.open("check", { title: "Настройки детского режима",
                               text: "Введите PIN детского режима: без него настройки не меняются." })
    }
    function reload() {
        loading = true; error = ""
        KidsMode.loadSettings()
        KidsMode.loadList()
        KidsMode.loadMedia(false)
        KidsMode.refreshGuard()
        report.preload()
    }
    // Back from «Что можно детям»: its decisions changed the counts.
    onVisibleChanged: if (visible && pin !== "") KidsMode.loadList()

    Connections {
        target: KidsMode
        function onSettingsLoaded(st, err) {
            if (!page.visible || page.pin === "") return
            page.loading = false
            page.error = err
            if (err !== "") return
            // What was changed here and not sent yet stays as it is on the screen.
            var m = {}
            for (var k in st) m[k] = st[k]
            for (var d in page.dirty) m[d] = page.s[d]
            page.s = m
        }
        function onListLoaded(items, cap, err) {
            if (!page.visible || page.pin === "" || err !== "") return
            var ok = 0, pending = 0
            for (var i = 0; i < items.length; i++) {
                var it = items[i]
                if (it.available !== true && it.verdict !== "allow" && it.verdict !== "deny") continue
                if (it.verdict === "allow" || it.verdict === "auto") ok++
                else if (it.verdict === "pending") pending++
            }
            page.listCounts = { ok: ok, pending: pending }
        }
        function onSettingsSaved(ok, change, reason, waitSec) {
            if (!page.visible || change.pin !== undefined) return   // a new PIN: the panel's
            if (!ok) {
                page.say(reason + (waitSec > 0 ? " · подождите " + waitSec + " с" : ""), true)
                page.dirty = ({})
                page.reload()                                       // back to what the gateway keeps
                return
            }
            if (Object.keys(page.dirty).length > 0) page.flush()     // changed again meanwhile
            else page.say("Сохранено", false)
        }
        function onExtendDone(ok, reason, waitSec) {
            if (!page.visible || page.pin === "") return
            page.say(ok ? "Ещё 15 минут на сегодня" : reason + (waitSec > 0 ? " · подождите " + waitSec + " с" : ""), !ok)
            if (ok) KidsMode.loadSettings()
        }
        function onMediaDone(ok, reason, waitSec) {
            if (!page.visible || page.overlay === "") return
            page.confirmIdx = -1
            page.say(ok ? "Убрано" : reason + (waitSec > 0 ? " · подождите " + waitSec + " с" : ""), !ok)
        }
        function onVoicesDone(ok, reason, waitSec) {
            if (!page.visible) return
            page.say(ok ? "Сохранено" : reason + (waitSec > 0 ? " · подождите " + waitSec + " с" : ""), !ok)
        }
        function onAnswerDone(ok, ask, reason, waitSec) {
            if (!page.visible || page.pin === "") return
            page.say(ok ? (ask.state === "once" ? "Разрешено на один просмотр" : ask.state === "yes" ? "Разрешено — ребёнок увидит на детском экране"
                           : ask.state === "later" ? "Не сегодня — так и скажем ребёнку" : "Нельзя — так и скажем ребёнку")
                        : reason + (waitSec > 0 ? " · подождите " + waitSec + " с" : ""), !ok)
            KidsMode.loadSettings()   // the asks as they are now
            if (ok && ask.state !== "later") KidsMode.loadList()
        }
    }
    function say(text, bad) { status = text; statusBad = bad; statusTimer.restart() }
    Timer { id: statusTimer; interval: 6000; onTriggered: page.status = "" }

    // ---- values ----------------------------------------------------------------------------------
    function nextSchedule(kind) {
        const base=new Date()
        if (kind==="auto" && (cur("auto","off")==="off" || cur("autoFrom","15:00")>=cur("autoTo","19:00"))) return ""
        if (kind!=="auto" && cur("bedFrom","20:00")===cur("bedTo","07:30")) return ""
        const time=String(kind==="auto"?cur("autoFrom","15:00"):cur(kind,kind==="bedFrom"?"20:00":"07:30")).split(":")
        for (var span=0; span<=7; ++span) {
            var when=new Date(base.getFullYear(),base.getMonth(),base.getDate()+span,Number(time[0]),Number(time[1]))
            if (when<=base) continue
            const wd=when.getDay(), weekend=wd===0 || wd===6
            if (kind==="auto" && ((cur("auto","off")==="weekdays" && weekend) || (cur("auto","off")==="weekends" && !weekend))) continue
            return Qt.formatDateTime(when,"ddd, dd.MM HH:mm")
        }
        return ""
    }
    function cur(k, dflt) { return page.s[k] !== undefined ? page.s[k] : dflt }
    function set(k, v) {
        var m = {}
        for (var x in page.s) m[x] = page.s[x]
        m[k] = v
        page.s = m
        var d = {}
        for (var y in page.dirty) d[y] = true
        d[k] = true
        page.dirty = d
        page.status = ""
        saveTimer.restart()
    }
    Timer { id: saveTimer; interval: 800; onTriggered: page.flush() }
    function flush() {
        saveTimer.stop()
        if (page.pin === "" || Object.keys(page.dirty).length === 0) return
        if (KidsMode.busy) { saveTimer.restart(); return }
        var change = {}, lim = {}, anyLim = false
        for (var k in page.dirty) {
            if (k === "maxAge") change.maxAge = page.s.maxAge
            else { lim[k] = page.s[k]; anyLim = true }
        }
        if (anyLim) change.limits = lim
        page.dirty = ({})
        page.status = "Сохраняю…"; page.statusBad = false
        KidsMode.saveSettings(page.pin, change)
    }

    readonly property var ages: [0, 6, 12]
    readonly property var rowSteps: [1, 2, 3, 4, 5, 6, 0]        // 0 = no limit, the far end
    readonly property var breakSteps: [5, 10, 15, 20, 30, 45, 60]
    readonly property var autoSteps: ["off", "weekdays", "daily", "weekends"]
    readonly property var autoNames: ({ off: "выключено", weekdays: "по будням", daily: "каждый день", weekends: "по выходным" })
    function hm(min) { return ("0" + Math.floor(min / 60)).slice(-2) + ":" + ("0" + (min % 60)).slice(-2) }
    function minOf(t) { var p = String(t).split(":"); return parseInt(p[0]) * 60 + parseInt(p[1]) }
    function plural(n, one, few, many) {
        var m10 = n % 10, m100 = n % 100
        return (m10 === 1 && m100 !== 11) ? one : (m10 >= 2 && m10 <= 4 && (m100 < 12 || m100 > 14)) ? few : many
    }
    function dur(min) {
        if (min <= 0) return "не смотрим"
        var h = Math.floor(min / 60), m = min % 60
        return (h > 0 ? h + " ч" : "") + (h > 0 && m > 0 ? " " : "") + (m > 0 ? m + " мин" : "")
    }
    function step(list, v, d, wrap) {
        var i = list.indexOf(v)
        if (i < 0) i = 0
        i += d
        if (wrap) i = (i + list.length) % list.length
        return list[Math.max(0, Math.min(list.length - 1, i))]
    }
    function adjust(k, d, wrap) {
        if (page.pin === "" || page.error !== "" || page.s.weekdayMin === undefined) return
        if (k === "age") set("maxAge", step(ages, cur("maxAge", 0), d, wrap))
        else if (k === "weekdayMin" || k === "weekendMin") set(k, Math.max(0, Math.min(240, cur(k, 60) + 15 * d)))
        else if (k === "bedFrom" || k === "bedTo") set(k, hm((minOf(cur(k, "20:00")) + 30 * d + 1440) % 1440))
        else if (k === "inRow") set(k, step(rowSteps, cur(k, 3), d, wrap))
        else if (k === "breakMin") { if (cur("inRow", 3) > 0) set(k, step(breakSteps, cur(k, 10), d, wrap)) }
        else if (k === "auto") set(k, step(autoSteps, cur(k, "off"), d, wrap))
        // The window: half-hour steps, «с» always before «до».
        else if (k === "autoFrom" && cur("auto", "off") !== "off")
            set(k, hm(Math.max(0, Math.min(minOf(cur("autoTo", "19:00")) - 30, minOf(cur(k, "15:00")) + 30 * d))))
        else if (k === "autoTo" && cur("auto", "off") !== "off")
            set(k, hm(Math.max(minOf(cur("autoFrom", "15:00")) + 30, Math.min(23 * 60 + 30, minOf(cur(k, "19:00")) + 30 * d))))
    }
    function value(k) {
        if (k === "today") {
            var w = Math.round(cur("watchedSec", 0) / 60), l = Math.round(cur("limitSec", 0) / 60)
            return w + " из " + l + " мин"
        }
        if (k === "report") return report.days.length > 0 ? "за неделю " + report.dur(report.weekSec) : ""
        if (k === "asks") {
            var o = page.openAsks()
            return o > 0 ? o + " " + plural(o, "ждёт", "ждут", "ждут") + " ответа" : page.askRows.length > 0 ? "все с ответом" : "нет"
        }
        if (k === "weekdayMin" || k === "weekendMin") return dur(cur(k, 0))
        if (k === "bedFrom" || k === "bedTo")
            return cur("bedFrom", "") === cur("bedTo", "") ? "не действует" : cur(k, "")
        if (k === "inRow") {
            var n = cur(k, 3)
            return n === 0 ? "без ограничения" : n + " " + plural(n, "серия", "серии", "серий")
        }
        if (k === "breakMin") return cur("inRow", 3) === 0 ? "—" : cur(k, 10) + " " + plural(cur(k, 10), "минута", "минуты", "минут")
        if (k === "auto") return autoNames[cur(k, "off")] || "выключено"
        if (k === "autoFrom" || k === "autoTo") return cur("auto", "off") === "off" ? "—" : cur(k, k === "autoFrom" ? "15:00" : "19:00")
        if (k === "youtube") {
            var c = KidsMode.channels.length
            return c === 0 ? "нет каналов" : c + " " + plural(c, "канал", "канала", "каналов")
        }
        if (k === "songs") {
            var p = KidsMode.songs.length
            return p === 0 ? "нет песенок" : p + " " + plural(p, "плейлист", "плейлиста", "плейлистов")
        }
        if (k === "voices") {
            var v = KidsMode.voiceAdults, names = []
            for (var i = 0; i < v.length; i++) names.push(v[i].name)
            return names.length > 0 ? names.join(", ") : "никто — только PIN"
        }
        if (k === "guard") return KidsMode.guardState === "on" ? "закрыта" : "не закрыта"
        return ""
    }
    // Under the label: what the value means.
    function sub(k) {
        if (k === "today") return "OK — ещё 15 минут на сегодня"
        if (k === "report") return "по дням: что смотрели и сколько минут"
        if (k === "asks") return "что ребёнок просил у Троя · OK — ответить"
        if (k === "age") {
            var a = cur("maxAge", 0)
            return a + "+ дети видят сразу, " + (a < 6 ? 6 : a < 12 ? 12 : 16) + "+ ждёт вашего решения"
        }
        if (k === "pin") return "его спрашивают, когда выходят из детского режима · OK — сменить"
        if (k === "bedFrom") return nextSchedule(k) ? "Ближайший отбой · " + nextSchedule(k) : "Отбой выключен"
        if (k === "inRow") return cur("inRow", 3) === 0 ? "перерывов нет — только время в день"
                                                          : "после них перерыв, следующая серия сама не включится"
        if (k === "breakMin") return cur("inRow", 3) === 0 ? "" : "перерыв держится, даже если выйти из плеера"
        if (k === "auto") return cur(k, "off") === "off" ? "ТВ сам переходит в детский режим в эти часы"
                                                         : "включили ТВ в эти часы — сразу детский режим"
        if (k === "autoFrom") return nextSchedule("auto") ? "Окно автоматического входа · " + nextSchedule("auto") : ""
        if (k === "autoTo") return cur("auto", "off") === "off" ? "" : "вышли по PIN — снова, когда ТВ выключат и включат"
        if (k === "youtube") return KidsMode.channels.length > 0 ? "OK — список, убрать канал"
                                                                 : "добавляются на странице канала кнопкой «Детям»"
        if (k === "songs") return KidsMode.songs.length > 0 ? "OK — список, убрать плейлист"
                                                            : "добавляются на странице плейлиста или альбома кнопкой «Детям»"
        if (k === "voices") return "кто может сказать «Трой, выключи детский режим» · OK — выбрать"
        if (k === "guard") return KidsMode.guardState === "on" ? "в детском режиме «Домой» возвращает в Umedia+"
                                                               : "OK → Спец. возможности → Umedia+: кнопки пульта"
        if (k === "list") return "разрешить или скрыть мультики и фильмы"
        return ""
    }

    // ---- rows ------------------------------------------------------------------------------------
    // kind: "seg" (←→ between pills), "step" (←→ changes the value), "open" (OK leads on), "act" (OK does it).
    readonly property var rows: {
        var r = [
            { k: "list", sec: "Что видят дети", n: "Что можно детям", kind: "open" },
            { k: "asks", n: "Просьбы", kind: "open" },
            { k: "age", n: "Возраст", kind: "seg" },
            { k: "youtube", n: "YouTube", kind: "open" },
            { k: "songs", n: "Песенки", kind: "open" },
            { k: "today", sec: "Время", n: "Сегодня смотрели", kind: "act" },
            { k: "report", n: "Что смотрели", kind: "open" },
            { k: "weekdayMin", n: "В будни", kind: "step" },
            { k: "weekendMin", n: "В выходные", kind: "step" },
            { k: "bedFrom", n: "Пора спать с", kind: "step" },
            { k: "bedTo", n: "Мультики снова с", kind: "step" },
            { k: "inRow", n: "Серий подряд", kind: "step" },
            { k: "breakMin", n: "Перерыв", kind: "step" },
            { k: "auto", sec: "Сам включается на ТВ", n: "Когда", kind: "step" },
            { k: "autoFrom", n: "Включается с", kind: "step" },
            { k: "autoTo", n: "Включается до", kind: "step" },
            { k: "pin", sec: "Выход из детского режима", n: "PIN для выхода", kind: "act" },
            { k: "voices", n: "Голоса взрослых", kind: "open" }
        ]
        if (KidsMode.guardState !== "") r.push({ k: "guard", n: "Кнопка «Домой»", kind: "open" })
        return r
    }
    property int ri: 0
    onRiChanged: page.ensureVisible()
    function ensureVisible() {
        var it = rowRep.itemAt(ri)
        if (!it) return
        var top = it.y - (ri === 0 ? 60 : 12), bottom = it.y + it.height + 12
        if (top < flick.contentY) flick.contentY = Math.max(0, top)
        else if (bottom > flick.contentY + flick.height) flick.contentY = bottom - flick.height
    }
    function activate(k) {
        if (page.pin === "" || page.error !== "") return
        if (k === "list") { page.flush(); page.openList(page.pin) }
        else if (k === "age" || k === "inRow" || k === "breakMin" || k === "auto") page.adjust(k, 1, true)
        else if (k === "today") { if (!KidsMode.busy) { page.say("Добавляю 15 минут…", false); KidsMode.extend(page.pin, 15) } }
        else if (k === "pin") pinPad.open("newpin", { pin: page.pin })
        else if (k === "youtube" || k === "songs") { page.overlay = k; page.oi = 0; page.confirmIdx = -1 }
        else if (k === "voices") { page.known = Haiku.knownVoices(); page.overlay = k; page.oi = 0 }
        else if (k === "guard") KidsMode.openGuardSettings()
        else if (k === "report") report.open()
        else if (k === "asks") { page.overlay = k; page.oi = 0; page.askPick = 0 }
    }

    // ---- «Просьбы»: what the child asked Трой for (the status's asks: open ones and the day's answered) ------------
    readonly property var askRows: {
        var a = page.s.asks || [], out = []
        for (var i = 0; i < a.length; i++) {
            var t = Catalog.title(String(a[i].title))
            out.push({ id: a[i].id, title: String(a[i].name || ""), state: a[i].state, age: a[i].age, at: a[i].at,
                       answeredAt: a[i].answeredAt || 0, by: a[i].by || "",
                       poster: String(a[i].poster || "") !== "" ? String(a[i].poster) : t && t.poster ? String(t.poster) : "" })
        }
        return out
    }
    function openAsks() {
        var n = 0
        for (var i = 0; i < askRows.length; i++) if (askRows[i].state === "open") n++
        return n
    }
    readonly property var askChoices: [{ d: "yes", n: "Разрешить" }, { d: "once", n: "Один просмотр" }, { d: "later", n: "Не сегодня" }, { d: "no", n: "Нельзя" }]
    property int askPick: 0
    function clock(ms) { var d = new Date(ms); return ("0" + d.getHours()).slice(-2) + ":" + ("0" + d.getMinutes()).slice(-2) }
    function askLine(r) {
        var age = r.age >= 0 ? r.age + "+ · " : ""
        if (r.state === "open") return age + "просил в " + clock(r.at)
        var what = r.state === "once" ? "разрешено один раз" : r.state === "yes" ? "разрешено" : r.state === "later" ? "не сегодня" : "нельзя"
        return age + what + " · " + clock(r.answeredAt) + (r.by === "phone" ? " с телефона" : " на ТВ")
    }

    // ---- the lists over the screen: channels, playlists, voices ------------------------------------
    property string overlay: ""
    property int oi: 0
    property int confirmIdx: -1
    property var known: []                 // Haiku.knownVoices(), asked when the voices list opens
    readonly property var voiceRows: {
        var out = [], seen = {}
        var adults = KidsMode.voiceAdults
        for (var i = 0; i < adults.length; i++) { out.push({ id: adults[i].id, name: adults[i].name, on: true }); seen[adults[i].id] = true }
        for (var j = 0; j < page.known.length; j++)
            if (!seen[page.known[j].id]) out.push({ id: page.known[j].id, name: page.known[j].name, on: false })
        return out
    }
    readonly property var olItems: overlay === "youtube" ? KidsMode.channels : overlay === "songs" ? KidsMode.songs
                                 : overlay === "voices" ? voiceRows : overlay === "asks" ? askRows : []
    onOlItemsChanged: if (oi >= olItems.length) oi = Math.max(0, olItems.length - 1)
    function overlayOk() {
        if (KidsMode.busy || page.olItems.length === 0) return
        var it = page.olItems[page.oi]
        if (page.overlay === "asks") {
            if (it.state === "open") { page.say("Отправляю ответ…", false); KidsMode.answerAsk(it.id, page.askChoices[page.askPick].d, page.pin) }
            return
        }
        if (page.overlay === "voices") {
            var list = []
            for (var i = 0; i < page.voiceRows.length; i++) {
                var v = page.voiceRows[i]
                if ((i === page.oi) !== v.on) list.push({ id: v.id, name: v.name })
            }
            KidsMode.setVoiceAdults(page.pin, list)
            return
        }
        if (page.confirmIdx !== page.oi) { page.confirmIdx = page.oi; return }
        KidsMode.setMedia(page.overlay === "youtube" ? "channel" : "song", false, it, page.pin)
    }

    // ---- keys ------------------------------------------------------------------------------------
    Keys.onPressed: (e) => { if (page.handleKey(e.key)) e.accepted = true }
    function remoteKey(dir) {
        var m = { up: Qt.Key_Up, down: Qt.Key_Down, left: Qt.Key_Left, right: Qt.Key_Right, ok: Qt.Key_Return, back: Qt.Key_Escape }
        if (m[dir] !== undefined) page.handleKey(m[dir])
    }
    function handleKey(k) {
        if (pinPad.handleKey({ key: k, isAutoRepeat: false })) return true
        if (report.handleKey(k)) return true
        var ok = k === Qt.Key_Return || k === Qt.Key_Enter || k === Qt.Key_Select
        var backKey = k === Qt.Key_Escape || k === Qt.Key_Back || k === Qt.Key_Backspace
        if (overlay !== "") {
            if (backKey) overlay = ""
            else if (k === Qt.Key_Up) { oi = Math.max(0, oi - 1); confirmIdx = -1; askPick = 0 }
            else if (k === Qt.Key_Down) { oi = Math.min(olItems.length - 1, oi + 1); confirmIdx = -1; askPick = 0 }
            else if (overlay === "asks" && k === Qt.Key_Left) askPick = Math.max(0, askPick - 1)
            else if (overlay === "asks" && k === Qt.Key_Right) askPick = Math.min(askChoices.length - 1, askPick + 1)
            else if (ok) overlayOk()
            return true
        }
        if (backKey) { page.flush(); page.back(); return true }
        if (k === Qt.Key_Up) ri = Math.max(0, ri - 1)
        else if (k === Qt.Key_Down) ri = Math.min(rows.length - 1, ri + 1)
        else if (k === Qt.Key_Left) adjust(rows[ri].k, -1, false)
        else if (k === Qt.Key_Right) adjust(rows[ri].k, 1, false)
        else if (ok) activate(rows[ri].k)
        return true
    }

    // ---- look ----------------------------------------------------------------------------------
    Rectangle {
        anchors.fill: parent
        gradient: Gradient {
            GradientStop { position: 0.0; color: Theme.bgDefault }
            GradientStop { position: 1.0; color: Theme.bgBase }
        }
    }
    Row {
        x: 72; y: 44; spacing: 22
        Rectangle {
            width: 54; height: 54; radius: 27
            color: Qt.rgba(1, 1, 1, 0.08); border.color: Qt.rgba(1, 1, 1, 0.12)
            Glyph { name: "arrowLeft"; size: 24; color: Theme.text1; anchors.centerIn: parent }
            MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: { page.flush(); page.back() } }
        }
        Text { text: "Детский режим"; color: Theme.text1; font.family: Theme.font; font.weight: 800; font.pixelSize: 40
               font.letterSpacing: -0.8; anchors.verticalCenter: parent.verticalCenter }
    }

    // The kids profile: who, and today.
    Rectangle {
        id: card
        x: 72; y: 140
        width: 470; height: cardCol.implicitHeight + 64
        radius: 22
        color: Qt.rgba(1, 1, 1, 0.03); border.color: Qt.rgba(1, 1, 1, 0.07)
        Column {
            id: cardCol
            x: 32; y: 32
            width: parent.width - 64
            spacing: 14
            KidsFox { size: 110 }
            Text { text: page.cur("name", KidsMode.kidsName); color: Theme.text1
                   font.family: Theme.font; font.pixelSize: 38; font.weight: 800 }
            Text { width: parent.width; wrapMode: Text.WordWrap
                   text: "Профиль детского режима. Войти — без PIN: «Кто смотрит» → «" + KidsMode.kidsName
                         + "» или «Трой, включи мультики». Выйти — только взрослому."
                   color: Theme.text3; font.family: Theme.font; font.pixelSize: 18; font.weight: 500 }
            Item { width: 1; height: 10 }
            Text { text: "Сегодня смотрели"; color: Theme.text3; font.family: Theme.font; font.pixelSize: 17; font.weight: 600 }
            Text { text: page.s.weekdayMin === undefined ? "…" : page.value("today")
                   color: Theme.text1; font.family: Theme.font; font.pixelSize: 30; font.weight: 800 }
            Rectangle {
                width: parent.width; height: 8; radius: 4
                color: Qt.rgba(1, 1, 1, 0.14)
                Rectangle {
                    height: parent.height; radius: 4; color: "#ffd23f"
                    width: parent.width * Math.min(1, page.cur("limitSec", 0) > 0 ? page.cur("watchedSec", 0) / page.cur("limitSec", 1) : 0)
                }
            }
        }
    }

    Flickable {
        id: flick
        x: 590
        width: parent.width - x - 72
        anchors.top: parent.top; anchors.topMargin: 128
        anchors.bottom: parent.bottom; anchors.bottomMargin: 96
        contentHeight: rowCol.implicitHeight + 20
        clip: true
        // The icons are Shapes with the curve renderer, which the clip does not cut: scrolled out of the list,
        // the chevrons stayed on the screen above and below it. Drawn into a layer of the list's size, they cannot.
        layer.enabled: true
        interactive: false
        Behavior on contentY { NumberAnimation { duration: Theme.motionMs(160); easing.type: Easing.OutCubic } }
        Column {
            id: rowCol
            width: flick.width
            Repeater {
                id: rowRep
                model: page.rows
                delegate: Column {
                    id: rowItem
                    required property int index
                    required property var modelData
                    readonly property bool foc: page.ri === index && page.overlay === "" && !pinPad.opened && !report.opened
                    readonly property bool off: (modelData.k === "breakMin" && page.cur("inRow", 3) === 0)
                                                || ((modelData.k === "autoFrom" || modelData.k === "autoTo")
                                                    && page.cur("auto", "off") === "off")
                    width: rowCol.width
                    Text {
                        visible: rowItem.modelData.sec !== undefined
                        height: visible ? (rowItem.index === 0 ? 46 : 70) : 0
                        verticalAlignment: Text.AlignBottom
                        bottomPadding: 10
                        text: String(rowItem.modelData.sec || "").toUpperCase()
                        color: Theme.text3; font.family: Theme.font; font.pixelSize: 15; font.weight: 800; font.letterSpacing: 1.6
                    }
                    Rectangle {
                        width: parent.width; height: 84; radius: 16
                        color: rowItem.foc ? Qt.rgba(1, 1, 1, 0.07) : "transparent"
                        border.color: rowItem.foc ? "#ffffff" : "transparent"; border.width: 3
                        Rectangle {   // the hairline between rows
                            visible: !rowItem.foc
                            anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
                            anchors.leftMargin: 22; anchors.rightMargin: 22
                            height: 1; color: Qt.rgba(1, 1, 1, 0.07)
                        }
                        Column {
                            anchors.left: parent.left; anchors.leftMargin: 26
                            anchors.verticalCenter: parent.verticalCenter
                            width: parent.width * 0.5
                            spacing: 3
                            Text { text: rowItem.modelData.n; color: rowItem.off ? Theme.text3 : Theme.text1
                                   font.family: Theme.font; font.pixelSize: 23; font.weight: 700 }
                            Text { visible: text !== "" && (rowItem.foc || rowItem.modelData.k === "age")
                                   width: parent.width; elide: Text.ElideRight
                                   text: page.sub(rowItem.modelData.k)
                                   color: Theme.text3; font.family: Theme.font; font.pixelSize: 16; font.weight: 500 }
                        }
                        // The value side.
                        Row {
                            anchors.right: parent.right; anchors.rightMargin: 26
                            anchors.verticalCenter: parent.verticalCenter
                            spacing: 14
                            // «Возраст»: three pills.
                            Rectangle {
                                visible: rowItem.modelData.k === "age"
                                anchors.verticalCenter: parent.verticalCenter
                                height: 46; width: segRow.implicitWidth + 8; radius: 23
                                color: Qt.rgba(1, 1, 1, 0.06)
                                Row {
                                    id: segRow
                                    anchors.centerIn: parent
                                    Repeater {
                                        model: page.ages
                                        delegate: Rectangle {
                                            required property int modelData
                                            readonly property bool on: page.cur("maxAge", 0) === modelData
                                            height: 38; width: segTxt.implicitWidth + 34; radius: 19
                                            color: on ? "#ffd23f" : "transparent"
                                            Text { id: segTxt; anchors.centerIn: parent; text: parent.modelData + "+"
                                                   color: parent.on ? "#2a1d00" : Theme.text2
                                                   font.family: Theme.font; font.pixelSize: 19; font.weight: 800 }
                                        }
                                    }
                                }
                            }
                            // «Что можно детям»: the counts as the mockup draws them.
                            Rectangle {
                                visible: rowItem.modelData.k === "list" && page.listCounts.ok >= 0
                                anchors.verticalCenter: parent.verticalCenter
                                height: 36; width: okPill.implicitWidth + 28; radius: 18
                                color: Qt.rgba(0.37, 0.88, 0.71, 0.16)
                                Text { id: okPill; anchors.centerIn: parent; text: page.listCounts.ok + " можно"
                                       color: "#5ee0b5"; font.family: Theme.font; font.pixelSize: 17; font.weight: 700 }
                            }
                            Rectangle {
                                visible: rowItem.modelData.k === "list" && page.listCounts.pending > 0
                                anchors.verticalCenter: parent.verticalCenter
                                height: 36; width: waitPill.implicitWidth + 28; radius: 18
                                color: Qt.rgba(1, 0.82, 0.25, 0.16)
                                Text { id: waitPill; anchors.centerIn: parent
                                       text: page.listCounts.pending + " " + page.plural(page.listCounts.pending, "ждёт", "ждут", "ждут") + " решения"
                                       color: "#ffd23f"; font.family: Theme.font; font.pixelSize: 17; font.weight: 700 }
                            }
                            Glyph {
                                visible: rowItem.modelData.kind === "step" && rowItem.foc && !rowItem.off
                                name: "chevronLeft"; size: 24; color: Theme.text2; anchors.verticalCenter: parent.verticalCenter
                            }
                            Text {
                                visible: rowItem.modelData.k !== "age" && rowItem.modelData.k !== "list"
                                anchors.verticalCenter: parent.verticalCenter
                                text: page.s.weekdayMin === undefined && rowItem.modelData.kind !== "open" ? "…" : page.value(rowItem.modelData.k)
                                color: rowItem.off ? Theme.text3
                                     : rowItem.modelData.k === "asks" && page.openAsks() > 0 ? "#ffd23f"
                                     : rowItem.modelData.k === "guard" && KidsMode.guardState !== "on" ? "#ffd23f"
                                     : rowItem.foc ? Theme.text1 : Theme.text2
                                font.family: Theme.font; font.pixelSize: 21; font.weight: rowItem.foc ? 700 : 600
                            }
                            Glyph {
                                visible: rowItem.modelData.kind === "step" && rowItem.foc && !rowItem.off
                                name: "chevronRight"; size: 24; color: Theme.text2; anchors.verticalCenter: parent.verticalCenter
                            }
                            Rectangle {   // «+15»
                                visible: rowItem.modelData.k === "today"
                                anchors.verticalCenter: parent.verticalCenter
                                height: 40; width: plusTxt.implicitWidth + 30; radius: 20
                                color: rowItem.foc ? Theme.accent : Theme.accentDim
                                Text { id: plusTxt; anchors.centerIn: parent; text: "+15 минут"
                                       color: rowItem.foc ? Theme.accentInk : Theme.accent
                                       font.family: Theme.font; font.pixelSize: 17; font.weight: 800 }
                            }
                            Row {   // the PIN's four dots (the font draws «●» as squares)
                                visible: rowItem.modelData.k === "pin"
                                anchors.verticalCenter: parent.verticalCenter
                                spacing: 8
                                Repeater { model: 4; delegate: Rectangle { width: 12; height: 12; radius: 6; color: Theme.text2 } }
                            }
                            Text {
                                visible: rowItem.modelData.k === "pin"
                                anchors.verticalCenter: parent.verticalCenter
                                text: "Сменить"; color: Theme.accent
                                font.family: Theme.font; font.pixelSize: 19; font.weight: 700
                            }
                            Glyph {
                                visible: rowItem.modelData.kind === "open"
                                name: "chevronRight"; size: 24; color: Theme.text3; anchors.verticalCenter: parent.verticalCenter
                            }
                        }
                        MouseArea {
                            anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                            onEntered: if (page.overlay === "" && !pinPad.opened) page.ri = rowItem.index
                            onClicked: page.activate(rowItem.modelData.k)
                        }
                    }
                }
            }
        }
    }

    // Loading, no PC, the profile gone.
    Text {
        visible: !pinPad.opened && page.pin !== "" && (page.error !== "" || (page.loading && page.s.weekdayMin === undefined))
        x: flick.x + 26; y: 150
        z: 5
        text: page.error !== "" ? page.error : "Загружаю…"
        color: page.error !== "" ? Theme.error : Theme.text2
        font.family: Theme.font; font.pixelSize: 24; font.weight: 700
    }

    // The bottom line: what happened to the last change, else the keys.
    Rectangle {
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom; anchors.bottomMargin: 26
        height: 44; width: hintTxt.implicitWidth + 40; radius: 22
        color: Qt.rgba(1, 1, 1, 0.05); border.color: Theme.border
        Text {
            id: hintTxt
            anchors.centerIn: parent
            text: page.status !== "" ? page.status : KidsMode.busy ? "Сохраняю…"
                  : "↑↓ — выбор · ←→ — изменить · OK — открыть · «Назад» — готово"
            color: page.status !== "" && page.statusBad ? Theme.error : page.status !== "" ? "#5ee0b5" : Theme.text3
            font.family: Theme.font; font.pixelSize: 17; font.weight: 600
        }
    }

    // ---- the list over the screen ------------------------------------------------------------------
    Rectangle {
        visible: page.overlay !== ""
        anchors.fill: parent
        color: Qt.rgba(0.03, 0.035, 0.08, 0.78)
        z: 50
        MouseArea { anchors.fill: parent; onClicked: page.overlay = "" }
        Rectangle {
            anchors.horizontalCenter: parent.horizontalCenter
            y: 110
            width: 980; height: Math.min(860, olCol.implicitHeight + 76)
            radius: 28
            color: Theme.bgRaised; border.color: Qt.rgba(1, 1, 1, 0.10)
            clip: true
            MouseArea { anchors.fill: parent }
            Column {
                id: olCol
                x: 38; y: 38
                width: parent.width - 76
                spacing: 8
                Text {
                    text: page.overlay === "youtube" ? "Каналы для детей" : page.overlay === "songs" ? "Песенки для детей"
                          : page.overlay === "asks" ? "Просьбы" : "Голоса взрослых"
                    color: Theme.text1; font.family: Theme.font; font.pixelSize: 34; font.weight: 800
                }
                Text {
                    width: parent.width; wrapMode: Text.WordWrap
                    text: page.overlay === "voices"
                          ? "Отмеченные могут сказать «Трой, выключи детский режим». Голос узнаёт Трой Ear; детям галочку не ставьте."
                          : page.overlay === "asks"
                          ? "Что ребёнок просил у Троя за сутки. ←→ — ответ, OK — отправить. «Разрешить» и «Нельзя» меняют «Что можно детям»; ответ ребёнок увидит на детском экране."
                          : page.overlay === "youtube"
                            ? "Новые видео этих каналов — на детском экране. Добавить канал: страница канала во взрослом YouTube → «Детям»."
                            : "Эти плейлисты — в детских «Песенках». Добавить: страница плейлиста или альбома → «Детям»."
                    color: Theme.text3; font.family: Theme.font; font.pixelSize: 18; font.weight: 500
                }
                Item { width: 1; height: 10 }
                Text {
                    visible: page.olItems.length === 0
                    width: parent.width; wrapMode: Text.WordWrap
                    text: page.overlay === "voices" ? "Трой пока не знает ничьих голосов: скажите «Трой, давай познакомимся». Без голоса — только PIN."
                          : page.overlay === "asks" ? "Ребёнок ничего не просил. Если он скажет «Трой, включи …» про мультик не из списка, просьба появится здесь и в телефоне."
                          : "Здесь пока пусто."
                    color: Theme.text2; font.family: Theme.font; font.pixelSize: 21; font.weight: 600
                }
                Repeater {
                    model: page.olItems
                    delegate: Rectangle {
                        id: ol
                        required property int index
                        required property var modelData
                        readonly property bool foc: page.oi === index
                        readonly property bool asking: page.confirmIdx === index
                        width: olCol.width; height: 92; radius: 16
                        color: foc ? Qt.rgba(1, 1, 1, 0.07) : "transparent"
                        border.color: foc ? "#ffffff" : "transparent"; border.width: 3
                        Row {
                            anchors.left: parent.left; anchors.leftMargin: 18
                            anchors.verticalCenter: parent.verticalCenter
                            spacing: 20
                            Rectangle {   // the voice's tick
                                visible: page.overlay === "voices"
                                width: 40; height: 40; radius: 10
                                anchors.verticalCenter: parent.verticalCenter
                                color: ol.modelData.on === true ? "#5ee0b5" : "transparent"
                                border.color: ol.modelData.on === true ? "#5ee0b5" : Qt.rgba(1, 1, 1, 0.4); border.width: 3
                                Glyph { visible: ol.modelData.on === true; anchors.centerIn: parent; name: "check"; size: 24; stroke: 3; color: "#0d3a2c" }
                            }
                            Rectangle {
                                visible: page.overlay !== "voices"
                                width: page.overlay === "asks" ? 50 : 64; height: page.overlay === "asks" ? 75 : 64
                                radius: page.overlay === "youtube" ? 32 : 10
                                anchors.verticalCenter: parent.verticalCenter
                                color: Theme.surface2
                                clip: true
                                Image {
                                    anchors.fill: parent
                                    source: String(ol.modelData.thumb || ol.modelData.poster || "")
                                    fillMode: Image.PreserveAspectCrop; asynchronous: true
                                }
                            }
                            Column {
                                anchors.verticalCenter: parent.verticalCenter
                                width: olCol.width - (page.overlay === "asks" ? 520 : 380)
                                spacing: 4
                                Text {
                                    width: parent.width
                                    elide: Text.ElideRight
                                    text: String(ol.modelData.title || ol.modelData.name || "")
                                    color: Theme.text1; font.family: Theme.font; font.pixelSize: 22; font.weight: 700
                                }
                                Text {
                                    visible: page.overlay === "asks"
                                    width: parent.width
                                    elide: Text.ElideRight
                                    text: page.overlay === "asks" ? page.askLine(ol.modelData) : ""
                                    color: ol.modelData.state === "open" ? "#ffd23f" : Theme.text3
                                    font.family: Theme.font; font.pixelSize: 17; font.weight: 600
                                }
                            }
                        }
                        // «Просьбы»: the three answers to an open ask, ←→ between them.
                        Row {
                            visible: page.overlay === "asks" && ol.modelData.state === "open"
                            anchors.right: parent.right; anchors.rightMargin: 18
                            anchors.verticalCenter: parent.verticalCenter
                            spacing: 8
                            Repeater {
                                model: page.askChoices
                                delegate: Rectangle {
                                    required property int index
                                    required property var modelData
                                    readonly property bool on: ol.foc && page.askPick === index
                                    height: 44; width: chTxt.implicitWidth + 30; radius: 22
                                    color: on ? (index === 0 ? "#5ee0b5" : index === 2 ? Theme.error : "#ffd23f") : Qt.rgba(1, 1, 1, 0.06)
                                    border.color: on ? "#ffffff" : "transparent"; border.width: 2
                                    Text { id: chTxt; anchors.centerIn: parent; text: parent.modelData.n
                                           color: parent.on ? "#10131f" : Theme.text2
                                           font.family: Theme.font; font.pixelSize: 17; font.weight: 800 }
                                }
                            }
                        }
                        Text {
                            anchors.right: parent.right; anchors.rightMargin: 24
                            anchors.verticalCenter: parent.verticalCenter
                            visible: ol.foc && page.overlay !== "asks"
                            text: page.overlay === "voices" ? (ol.modelData.on === true ? "OK — убрать галочку" : "OK — разрешить")
                                  : ol.asking ? "Убрать у детей? OK — да" : "OK — убрать"
                            color: ol.asking ? Theme.error : Theme.text2
                            font.family: Theme.font; font.pixelSize: 18; font.weight: 700
                        }
                        MouseArea {
                            anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                            onEntered: if (page.oi !== ol.index) { page.oi = ol.index; page.confirmIdx = -1 }
                            onClicked: page.overlayOk()
                        }
                    }
                }
            }
        }
    }

    // «Что смотрели»: the week, and the chosen day's titles.
    KidsReport {
        id: report
        anchors.fill: parent
        z: 60
    }

    // The kids PIN on the way in (Back there leaves the screen) and the new one.
    PinPad {
        id: pinPad
        anchors.fill: parent
        z: 500
        onAccepted: (p) => {
            var first = page.pin === ""
            page.pin = p
            if (first) page.reload()
            else page.say("PIN изменён", false)
        }
        onClosed: if (page.pin === "") page.back()
    }
}
