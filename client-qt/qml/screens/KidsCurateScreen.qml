import QtQuick
import App

// «Что можно детям» (docs/27-kids-mode.md, the plan's mockup 8): the grown-ups' list of what the child sees.
// The gateway's verdict for every title (GET /api/kids?all=1): «Можно» — a children's genre rated at or below the
// kids profile's age (auto) or allowed by a grown-up; «Решить» — a children's genre without a rating or one step
// above it (pending); «Скрыто» — the rest. OK on a poster: «Разрешить детям», «Скрыть», or — once decided — «Как
// по правилу» (POST /api/kids/decide). The chips narrow the grid; «Остальные» are the titles of other genres, the
// ones a grown-up may still allow by hand (a documentary without «Family»).
//
// The kids PIN is asked once, on the way in (KidsMode.verifyPin), and kept only while this screen is open: the
// list is what keeps a child out of the rest, so changing it takes the PIN even in the grown-ups' mode.
// Opened from the kids settings (KidsSettingsScreen, with the PIN it was given — not asked again) or by the hook
// UMP_SCREEN=kidslist; Back closes it.
FocusScope {
    id: page
    signal back()

    property string pin: ""
    property var items: []               // the gateway's items that show: available, or decided by a grown-up
    property int cap: 0
    property bool loading: false
    property string error: ""
    property string msg: ""              // a decision's failure, shown for a while under the header
    property bool fromSettings: false    // opened from the kids settings: Back goes there

    // pinGiven: the settings screen's PIN — the gateway took it a moment ago.
    function open(pinGiven) {
        pin = ""; items = []; error = ""; msg = ""
        filter = "cand"; zone = "grid"; gi = 0; ci = 0; panelOpen = false
        fromSettings = pinGiven !== undefined && pinGiven !== ""
        if (fromSettings) { pin = pinGiven; load() }
        else pinPad.open("check")
    }
    function load() {
        loading = true; error = ""
        KidsMode.loadList()
    }
    Connections {
        target: KidsMode
        function onListLoaded(list, cap, err) {
            if (!page.visible) return
            page.loading = false
            page.error = err
            page.cap = cap
            var keep = []
            for (var i = 0; i < list.length; i++) {
                var it = list[i]
                if (it.available === true || it.verdict === "allow" || it.verdict === "deny") keep.push(it)
            }
            page.items = keep
            // Something waits for a decision: start there.
            if (page.counts.pending > 0) { page.filter = "pending"; page.ci = page.chipKeys.indexOf("pending") }
            page.gi = 0
        }
        function onDecided(id, ok, verdict, reason, waitSec) {
            if (!page.visible) return
            page.busyId = ""
            if (!ok) { page.say(reason + (waitSec > 0 ? " · подождите " + waitSec + " с" : "")); return }
            var copy = page.items.slice()
            for (var i = 0; i < copy.length; i++)
                if (copy[i].id === id) {
                    var n = {}
                    for (var k in copy[i]) n[k] = copy[i][k]
                    n.verdict = verdict
                    copy[i] = n
                }
            page.items = copy
            if (reason !== "") page.say(reason)
        }
    }
    function say(text) { msg = text; msgTimer.restart() }
    Timer { id: msgTimer; interval: 5000; onTriggered: page.msg = "" }

    // ---- what is shown ---------------------------------------------------------------------------
    function decided(it) { return it.verdict === "allow" || it.verdict === "deny" }
    function isOk(it) { return it.verdict === "allow" || it.verdict === "auto" }
    // A candidate: a children's genre, or anything a grown-up already decided about.
    function isCand(it) { return !!it.requestedMs || it.genre === true || decided(it) }
    function inFilter(it, f) {
        if (f === "cand") return isCand(it)
        if (f === "pending") return !!it.requestedMs || it.verdict === "pending"
        if (f === "ok") return isOk(it)
        if (f === "no") return isCand(it) && (it.verdict === "deny" || it.verdict === "hidden")
        return !isCand(it)      // "other"
    }
    readonly property var counts: {
        var c = { cand: 0, pending: 0, ok: 0, no: 0, other: 0 }
        for (var i = 0; i < items.length; i++)
            for (var k in c) if (inFilter(items[i], k)) c[k]++
        return c
    }
    readonly property var chipKeys: ["cand", "pending", "ok", "no", "other"]
    readonly property var chipNames: ({ cand: "Все кандидаты", pending: "Ждут решения", ok: "Можно", no: "Скрыто", other: "Остальные" })
    property string filter: "cand"
    // Waiting ones first, then what the child sees, then the hidden; by title within each.
    readonly property var shown: {
        var rank = { pending: 0, allow: 1, auto: 1, deny: 2, hidden: 2 }
        var out = items.filter(function (it) { return page.inFilter(it, page.filter) })
        out.sort(function (a, b) {
            return Number(!!b.requestedMs) - Number(!!a.requestedMs)
                || (b.requestedMs || 0) - (a.requestedMs || 0)
                || (rank[a.verdict] - rank[b.verdict]) || String(a.title).localeCompare(String(b.title))
        })
        return out
    }
    onShownChanged: if (gi >= shown.length) gi = Math.max(0, shown.length - 1)
    // A poster as the catalog draws it (its colours, its TMDB cover), the gateway's item where the catalog has none.
    function card(it) {
        var t = Catalog.revision >= 0 ? Catalog.title(it.id) : null
        if (!t || t.id === undefined) return it
        var m = {}
        for (var k in t) m[k] = t[k]
        if ((m.poster === undefined || m.poster === "") && it.poster) m.poster = it.poster
        return m
    }
    function ageText(it) { return it.age >= 0 ? it.age + "+" : "нет оценки" }
    function stateText(it) {
        return it.verdict === "allow" ? "Можно · вы" : it.verdict === "auto" ? "Можно"
             : it.verdict === "pending" ? "Решить" : it.verdict === "deny" ? "Скрыто · вы" : "Скрыто"
    }
    // Why the rule says what it says (the panel).
    function why(it) {
        if (it.verdict === "allow") return "Вы разрешили — дети его видят."
        if (it.verdict === "deny") return "Вы скрыли — дети его не видят."
        if (it.verdict === "auto") return "Детский жанр и оценка " + it.age + "+ — дети видят его по правилу."
        if (it.verdict === "pending")
            return it.age < 0 ? "Детский жанр, но возрастной оценки нет — решите сами."
                              : "Оценка " + it.age + "+ — на ступень выше " + page.cap + "+: решите сами."
        if (it.genre !== true) return "Не детский жанр — скрыт, пока вы не разрешите."
        return "Оценка " + (it.age >= 0 ? it.age + "+" : "?") + " — выше, чем можно детям."
    }

    // ---- focus: the chips (row 0) and the grid; the panel over a poster ---------------------------
    property string zone: "grid"         // "chips" | "grid"
    property int ci: 0
    property int gi: 0
    readonly property int cols: 8
    property bool panelOpen: false
    property int ai: 0
    property string busyId: ""
    readonly property var cur: gi < shown.length ? shown[gi] : null
    readonly property var actions: {
        if (!cur) return []
        var a = []
        if (cur.verdict !== "allow" && cur.verdict !== "auto") a.push({ k: "allow", n: "Разрешить детям" })
        if (cur.verdict !== "deny" && cur.verdict !== "hidden") a.push({ k: "deny", n: "Скрыть" })
        if (decided(cur)) a.push({ k: "clear", n: "Как по правилу" })
        if (cur.type === "series") a.push({ k:"episodes", n:"Исключить выпуски" })
        a.push({ k: "close", n: "Отмена" })
        return a
    }
    function act(k) {
        if (k === "close" || !cur) { panelOpen = false; return }
        if (k==="episodes") {
            panelOpen=false;episodeEditor.active=true
            episodeEditor.item.open(Object.assign({},cur,Catalog.title(cur.id)),pin); return
        }
        busyId = cur.id
        KidsMode.decide(cur.id, k, pin)
        panelOpen = false
    }
    onGiChanged: grid.positionViewAtIndex(gi, GridView.Contain)

    Keys.onPressed: (e) => { if (page.handleKey(e.key)) e.accepted = true }
    function remoteKey(dir) {
        if (episodeEditor.item && episodeEditor.item.opened) {episodeEditor.item.remoteKey(dir);return}
        var m = { up: Qt.Key_Up, down: Qt.Key_Down, left: Qt.Key_Left, right: Qt.Key_Right, ok: Qt.Key_Return, back: Qt.Key_Escape }
        if (m[dir] !== undefined) page.handleKey(m[dir])
    }
    function handleKey(k) {
        if (pinPad.handleKey({ key: k, isAutoRepeat: false })) return true
        var ok = k === Qt.Key_Return || k === Qt.Key_Enter || k === Qt.Key_Select
        var backKey = k === Qt.Key_Escape || k === Qt.Key_Back || k === Qt.Key_Backspace
        if (panelOpen) {
            if (k === Qt.Key_Left) ai = Math.max(0, ai - 1)
            else if (k === Qt.Key_Right) ai = Math.min(actions.length - 1, ai + 1)
            else if (ok) act(actions[ai].k)
            else if (backKey) panelOpen = false
            return true
        }
        if (backKey) { page.back(); return true }
        if (zone === "chips") {
            if (k === Qt.Key_Left) ci = Math.max(0, ci - 1)
            else if (k === Qt.Key_Right) ci = Math.min(chipKeys.length - 1, ci + 1)
            else if (ok) { filter = chipKeys[ci]; gi = 0 }
            else if (k === Qt.Key_Down && shown.length > 0) zone = "grid"
            return true
        }
        var n = shown.length
        if (k === Qt.Key_Left) { if (gi % cols > 0) gi-- }
        else if (k === Qt.Key_Right) { if (gi % cols < cols - 1 && gi + 1 < n) gi++ }
        else if (k === Qt.Key_Up) { if (gi >= cols) gi -= cols; else { zone = "chips"; ci = chipKeys.indexOf(filter) } }
        else if (k === Qt.Key_Down) { if (gi + cols < n) gi += cols; else if (Math.floor(gi / cols) < Math.floor((n - 1) / cols)) gi = n - 1 }
        else if (ok && cur && busyId === "") { ai = 0; panelOpen = true }
        return true
    }

    // ---- look ----------------------------------------------------------------------------------
    Rectangle { anchors.fill: parent; color: Theme.bgDefault }

    Item {
        id: header
        x: 64; y: 0
        width: parent.width - 128; height: 140
        Row {
            anchors.verticalCenter: parent.verticalCenter
            spacing: 34
            Text {
                anchors.verticalCenter: parent.verticalCenter
                text: "Что можно детям"
                color: Theme.text1; font.family: Theme.font; font.pixelSize: 40; font.weight: 800
            }
            Row {
                anchors.verticalCenter: parent.verticalCenter
                spacing: 12
                Repeater {
                    model: page.chipKeys
                    delegate: Rectangle {
                        id: chip
                        required property int index
                        required property string modelData
                        readonly property bool on: page.filter === modelData
                        readonly property bool foc: page.zone === "chips" && page.ci === index && !page.panelOpen && !pinPad.opened
                        height: 48; width: chipTxt.implicitWidth + 40; radius: 24
                        color: on ? Theme.text1 : (foc ? Qt.rgba(1, 1, 1, 0.14) : Theme.surface2)
                        // The ring outside the pill: on the white chosen one a white border would not show.
                        Rectangle {
                            visible: chip.foc
                            anchors.fill: parent; anchors.margins: -6
                            radius: height / 2; color: "transparent"
                            border.color: "#ffffff"; border.width: 3
                        }
                        Text {
                            id: chipTxt
                            anchors.centerIn: parent
                            text: page.chipNames[chip.modelData] + " · " + page.counts[chip.modelData]
                            color: chip.on ? Theme.bgDefault : Theme.text2
                            font.family: Theme.font; font.pixelSize: 19; font.weight: 700
                        }
                        MouseArea { anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                                    onEntered: { page.zone = "chips"; page.ci = chip.index }
                                    onClicked: { page.filter = chip.modelData; page.gi = 0 } }
                    }
                }
            }
        }
        Rectangle {
            anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter
            height: 44; width: ageTxt.implicitWidth + 32; radius: 22
            color: Qt.rgba(1, 0.82, 0.25, 0.12)
            Text {
                id: ageTxt
                anchors.centerIn: parent
                text: page.cap + "+ сразу · " + (page.cap < 6 ? 6 : page.cap < 12 ? 12 : page.cap < 16 ? 16 : 18) + "+ на решение"
                color: "#ffd23f"; font.family: Theme.font; font.pixelSize: 18; font.weight: 700
            }
        }
    }
    Text {   // a decision that did not go through
        visible: page.msg !== ""
        x: 64; anchors.top: header.bottom; anchors.topMargin: -18
        text: page.msg
        color: Theme.error; font.family: Theme.font; font.pixelSize: 19; font.weight: 700
    }

    GridView {
        id: grid
        x: 52; anchors.top: header.bottom; anchors.topMargin: 14
        width: parent.width - 104; anchors.bottom: parent.bottom; anchors.bottomMargin: 80
        cellWidth: Math.floor(width / page.cols); cellHeight: 372
        interactive: false
        clip: true
        model: page.shown
        highlightMoveDuration: 0
        delegate: Item {
            id: cell
            required property int index
            required property var modelData
            readonly property bool foc: page.zone === "grid" && page.gi === index && !pinPad.opened
            readonly property bool off: modelData.verdict === "deny" || modelData.verdict === "hidden"
            width: grid.cellWidth; height: grid.cellHeight
            Poster {
                id: poster
                x: (cell.width - width) / 2; y: 14
                w: 188
                t: page.card(cell.modelData)
                showRating: false
                focused: cell.foc
                onClicked: { page.zone = "grid"; page.gi = cell.index; page.ai = 0; page.panelOpen = true }
                onHoverEntered: if (!page.panelOpen) { page.zone = "grid"; page.gi = cell.index }
                // Hidden from the child: dimmed, as in the mockup.
                Rectangle { anchors.fill: parent; radius: 14; color: "#000000"; opacity: cell.off ? 0.55 : 0; z: 1 }
                // The age the rule reads (TMDB's or the source's), top left.
                Rectangle {
                    z: 2
                    x: 10; y: 10
                    height: 28; width: ageLbl.implicitWidth + 16; radius: 8
                    color: Qt.rgba(0, 0, 0, 0.66)
                    Text { id: ageLbl; anchors.centerIn: parent; text: page.ageText(cell.modelData)
                           color: "#ffffff"; font.family: Theme.font; font.pixelSize: 15; font.weight: 800 }
                }
            }
            // The state under the poster: mint «Можно», yellow «Решить», grey «Скрыто».
            Rectangle {
                anchors.horizontalCenter: parent.horizontalCenter
                y: poster.y + poster.height + 14
                height: 34; width: stRow.implicitWidth + 26; radius: 17
                readonly property bool ok: page.isOk(cell.modelData)
                readonly property bool wait: cell.modelData.verdict === "pending"
                color: ok ? Qt.rgba(0.37, 0.88, 0.71, 0.16) : wait ? Qt.rgba(1, 0.82, 0.25, 0.16) : Qt.rgba(1, 1, 1, 0.07)
                Row {
                    id: stRow
                    anchors.centerIn: parent
                    spacing: 6
                    Glyph { visible: !parent.parent.wait; name: parent.parent.ok ? "check" : "close"; size: 16; stroke: 3
                            color: parent.parent.ok ? "#5ee0b5" : Theme.text3; anchors.verticalCenter: parent.verticalCenter }
                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        text: page.busyId === cell.modelData.id ? "Сохраняю…" : page.stateText(cell.modelData)
                        color: parent.parent.ok ? "#5ee0b5" : parent.parent.wait ? "#ffd23f" : Theme.text3
                        font.family: Theme.font; font.pixelSize: 16; font.weight: 700
                    }
                }
            }
        }
    }

    // Empty, loading, no PC.
    Column {
        visible: !pinPad.opened && (page.loading || page.error !== "" || page.shown.length === 0)
        anchors.centerIn: parent
        spacing: 10
        Text {
            anchors.horizontalCenter: parent.horizontalCenter
            text: page.loading ? "Загружаю список…" : page.error !== "" ? page.error
                  : page.filter === "pending" ? "Решать нечего" : "Здесь пусто"
            color: Theme.text2; font.family: Theme.font; font.pixelSize: 28; font.weight: 700
        }
    }

    Rectangle {   // the hint at the bottom
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom; anchors.bottomMargin: 22
        height: 44; width: hintTxt.implicitWidth + 40; radius: 22
        color: Qt.rgba(1, 1, 1, 0.05); border.color: Theme.border
        Text { id: hintTxt; anchors.centerIn: parent
               text: "OK — разрешить или скрыть · стрелки — выбор · «Назад» — готово"
               color: Theme.text3; font.family: Theme.font; font.pixelSize: 17; font.weight: 600 }
    }

    // ---- the panel: what to do with this title ----------------------------------------------------
    Rectangle {
        visible: page.panelOpen
        anchors.fill: parent
        color: Qt.rgba(0.03, 0.035, 0.08, 0.72)
        z: 50
        MouseArea { anchors.fill: parent; onClicked: page.panelOpen = false }
        Rectangle {
            anchors.centerIn: parent
            width: 980; height: 420; radius: 28
            color: Theme.bgRaised
            border.color: Qt.rgba(1, 1, 1, 0.10)
            MouseArea { anchors.fill: parent }
            Poster {
                x: 40; y: 40
                w: 226
                t: page.cur ? page.card(page.cur) : ({})
                showRating: false
            }
            Column {
                x: 306; y: 46
                width: parent.width - x - 40
                spacing: 12
                Text {
                    width: parent.width
                    text: page.cur ? String(page.cur.title) + (page.cur.year > 0 ? " (" + page.cur.year + ")" : "") : ""
                    color: Theme.text1; font.family: Theme.font; font.pixelSize: 34; font.weight: 800
                    wrapMode: Text.WordWrap; maximumLineCount: 2; elide: Text.ElideRight
                }
                Text {
                    width: parent.width
                    text: !page.cur ? "" : "Возраст: " + page.ageText(page.cur)
                          + (page.cur.ageCert ? " (" + page.cur.ageCountry + " " + page.cur.ageCert + ")" : "")
                          + " · " + (page.cur.genre === true ? "детский жанр" : "не детский жанр")
                    color: Theme.text2; font.family: Theme.font; font.pixelSize: 20; font.weight: 600
                }
                Text {
                    width: parent.width
                    text: page.cur ? page.why(page.cur) + (page.cur.requestedMs ? " · ребёнок попросил" : "") + (page.cur.ageSource ? " · оценка: " + page.cur.ageSource + " " + (page.cur.ageCountry || "") + " " + (page.cur.ageCert || "") : "") : ""
                    color: Theme.text3; font.family: Theme.font; font.pixelSize: 20; font.weight: 500
                    wrapMode: Text.WordWrap
                }
                Item { width: 1; height: 26 }
                Row {
                    spacing: 16
                    Repeater {
                        model: page.actions
                        delegate: Rectangle {
                            id: btn
                            required property int index
                            required property var modelData
                            readonly property bool foc: page.ai === index
                            readonly property bool main: modelData.k === "allow"
                            height: 60; width: btnTxt.implicitWidth + 50; radius: 30
                            color: main ? (foc ? Theme.accent : Theme.accentDim) : (foc ? Qt.rgba(1, 1, 1, 0.16) : Theme.surface2)
                            border.color: foc ? "#ffffff" : "transparent"; border.width: 3
                            Text { id: btnTxt; anchors.centerIn: parent; text: btn.modelData.n
                                   color: btn.main && btn.foc ? Theme.accentInk : Theme.text1
                                   font.family: Theme.font; font.pixelSize: 21; font.weight: 800 }
                            MouseArea { anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                                        onEntered: page.ai = btn.index; onClicked: page.act(btn.modelData.k) }
                        }
                    }
                }
            }
        }
    }

    // The kids PIN on the way in; Back there leaves the screen.
    PinPad {
        id: pinPad
        anchors.fill: parent
        z: 500
        onAccepted: (p) => { page.pin = p; page.load() }
        onClosed: if (page.pin === "") page.back()
    }
    Loader { id:episodeEditor; anchors.fill:parent; z:720; active:false
        sourceComponent: KidsEpisodes { onClosed:{episodeEditor.active=false;page.forceActiveFocus()} } }

}
