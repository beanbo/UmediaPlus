import QtQuick
import App

// «Трой, погода на неделю / на месяц / на выходные» (APK 83, the owner 28.10.2026: «на весь экран красивую
// менюшечку с погодкой по дням»). Haiku::weatherScreen brings everything at once (Haiku.h): Home Assistant's days
// (met.no), then the gateway's month (Open-Meteo, /api/weather/month — after day 16 a trend, marked «≈»), HA's hours
// for the days that have them, the weather now. Two views of the same days:
//   week  — seven tiles with a curve of the day and night temperatures under them, the chosen day below;
//   month — a calendar from this Monday, the chosen day on the right.
// Remote: ◀ ▶ a day, ▲ ▼ a week (month), OK — week ⇄ month, Back — close. A film under it is paused and goes on
// when it closes; five minutes without a key close it by themselves.
Item {
    id: root

    property bool opened: false
    property var player: null        // Main.qml: the loaded player (video or music), or null
    property string hostScreen: ""   // Main.qml: win.screen — another screen opening closes this one

    property string city: ""
    property var now: ({})
    property double fetchedAt: 0
    property string errorText: ""
    property bool monthUnavailable: false
    readonly property bool canRetry: days.length === 0 || (view === "month" && monthUnavailable)
    function retry() { Haiku.forecast({days: view === "month" ? 30 : 7, say: false}) }
    property var days: []
    property var hours: []
    property int trendFrom: -1
    property string note: ""
    property string view: "week"
    property int sel: 0
    property bool pausedFilm: false
    property Item prevFocus: null

    readonly property var day: days.length > 0 ? days[Math.max(0, Math.min(sel, days.length - 1))] : null
    readonly property int weekStart: Math.floor(sel / 7) * 7
    readonly property var weekDays: days.slice(weekStart, weekStart + 7)
    // the month grid starts on this week's Monday: blank cells before today
    readonly property int lead: {
        if (days.length === 0) return 0
        var d = new Date(days[0].date + "T12:00:00")
        return (d.getDay() + 6) % 7
    }
    readonly property var dayHours: {
        if (!day) return []
        var out = []
        for (var i = 0; i < hours.length; i++)
            if (hours[i].date === day.date && Number(hours[i].h.substring(0, 2)) % 3 === 0) out.push(hours[i])
        return out.slice(0, 8)
    }

    function show(d) {
        DebugRelay.mark("weather open view=" + d.view + " days=" + (d.days ? d.days.length : 0))
        if (!opened) {
            prevFocus = Window.activeFocusItem
            var p = root.player
            pausedFilm = false
            if (p && p.nowPlaying === true && p.isMusicPlayer !== true) {
                p.handleRemote("playpause", 0)
                pausedFilm = true
            }
        }
        city = String(d.city || "")
        now = d.now || ({})
        days = d.days || []
        hours = d.hours || []
        trendFrom = d.trendFrom !== undefined ? d.trendFrom : -1
        fetchedAt = Number(d.fetchedAt || 0)
        errorText = String(d.error || "")
        monthUnavailable = d.monthUnavailable === true
        note = String(d.note || "")
        view = d.view === "month" ? "month" : "week"
        sel = Math.max(0, Math.min(Number(d.sel || 0), days.length - 1))
        opened = true
        root.forceActiveFocus()
        idle.restart()
        curve.requestPaint()
    }

    function close(restore) {
        if (!opened) return
        opened = false
        idle.stop()
        var p = root.player
        if (pausedFilm && p && p.nowPlaying !== true) p.handleRemote("playpause", 0)
        pausedFilm = false
        if (restore && prevFocus && prevFocus.visible) prevFocus.forceActiveFocus()
        prevFocus = null
    }

    onHostScreenChanged: close(false)
    onWeekStartChanged: curve.requestPaint()

    function move(dx) { sel = Math.max(0, Math.min(days.length - 1, sel + dx)) }

    // Keys from the remote queue (HA's or the phone's D-pad), same as the real remote.
    function remoteKey(k) {
        idle.restart()
        if (k === "back") close(true)
        else if (k === "ok" && canRetry) retry()
        else if (k === "ok") { view = view === "week" ? "month" : "week"; if (view === "week") curve.requestPaint() }
        else if (k === "left") move(-1)
        else if (k === "right") move(1)
        else if (k === "up") move(view === "month" ? -7 : 0)
        else if (k === "down") move(view === "month" ? 7 : 0)
    }

    Keys.onPressed: (e) => {
        var map = {}
        map[Qt.Key_Left] = "left"; map[Qt.Key_Right] = "right"; map[Qt.Key_Up] = "up"; map[Qt.Key_Down] = "down"
        map[Qt.Key_Return] = "ok"; map[Qt.Key_Enter] = "ok"; map[Qt.Key_Select] = "ok"
        map[Qt.Key_Back] = "back"; map[Qt.Key_Escape] = "back"; map[Qt.Key_Backspace] = "back"
        var k = map[e.key]
        if (k !== undefined) { remoteKey(k); e.accepted = true }
        else if (opened) e.accepted = true      // nothing else reaches the page underneath
    }

    // looked at, not touched: no screensaver over it — until five minutes without a key close it
    Timer {
        id: idle
        interval: 5 * 60 * 1000
        onTriggered: root.close(true)
    }
    Timer {
        interval: 60000; repeat: true; running: root.opened
        onTriggered: Launcher.poke()
    }

    Btn {
        anchors.centerIn: parent
        z: 8
        visible: root.opened && root.days.length === 0
        text: (root.errorText || "Прогноз закончился") + " · Повторить"
        focused: visible
        onClicked: root.retry()
    }

    // ---- looks ----------------------------------------------------------------------------------------
    function deg(v) { var n = Math.round(Number(v)); return (n > 0 ? "+" : n < 0 ? "−" : "") + Math.abs(n) + "°" }
    function num1(v) { return (Math.round(v * 10) / 10).toLocaleString(Qt.locale("ru_RU"), "f", 1) }
    function wetDay(d) { return d && ((isWet(d.cond) && (d.precip < 0 || d.precip >= 0.5)) || d.prob >= 60) }
    function isWet(c) { return c === "rainy" || c === "pouring" || c === "lightning-rainy" || c === "hail" || String(c).indexOf("snowy") === 0 }
    function icon(c, night) {
        if (c === "sunny" || c === "clear-night") return night ? "wxMoon" : "wxSun"
        if (c === "partlycloudy") return night ? "wxCloudMoon" : "wxCloudSun"
        if (c === "rainy" || c === "pouring") return "wxRain"
        if (c === "snowy" || c === "snowy-rainy" || c === "hail") return "wxSnow"
        if (c === "lightning" || c === "lightning-rainy") return "wxStorm"
        if (c === "fog") return "wxFog"
        if (c && String(c).indexOf("windy") === 0) return "wxWind"
        return "wxCloud"
    }
    function tint(c, night) {
        if (c === "sunny") return "#ffc861"
        if (c === "clear-night" || night && c === "partlycloudy") return "#d9d4ff"
        if (c === "partlycloudy") return "#ffd98a"
        if (c === "rainy" || c === "pouring") return "#7fb4ff"
        if (c === "snowy" || c === "snowy-rainy" || c === "hail") return "#dcefff"
        if (c === "lightning" || c === "lightning-rainy") return "#c7a4ff"
        if (c && String(c).indexOf("windy") === 0) return "#a6e3d2"
        return "#c3cbd8"
    }
    // the sky behind it all follows the weather now
    readonly property bool nightNow: { var h = new Date().getHours(); return h >= 21 || h < 6 }
    readonly property string nowCond: now && now.cond ? now.cond : (day ? day.cond : "cloudy")
    readonly property var sky: {
        var c = nowCond
        if (nightNow) return ["#141a3d", "#07080f", "#6f6bd6"]
        if (c === "sunny") return ["#1f4b8a", "#0a1222", "#ffb547"]
        if (c === "partlycloudy") return ["#24406b", "#0a101c", "#ffcf7a"]
        if (c === "rainy" || c === "pouring") return ["#1c2a3b", "#080b11", "#4f8be0"]
        if (c === "snowy" || c === "snowy-rainy" || c === "hail") return ["#2c3d55", "#0b0f17", "#bfe0ff"]
        if (c === "lightning" || c === "lightning-rainy") return ["#2a2145", "#09080f", "#a07cff"]
        return ["#262d3a", "#0a0c12", "#8ea3c4"]
    }

    Rectangle {
        anchors.fill: parent
        visible: root.opened
        gradient: Gradient {
            GradientStop { position: 0.0; color: root.sky[0] }
            GradientStop { position: 1.0; color: root.sky[1] }
        }
        // a soft glow of the sky's own light, top right
        Rectangle {
            x: parent.width - 900; y: -620
            width: 1400; height: 1400; radius: 700
            opacity: 0.22
            gradient: Gradient {
                GradientStop { position: 0.0; color: root.sky[2] }
                GradientStop { position: 0.55; color: "transparent" }
            }
        }

        // ---- header: the place and the weather now ----
        Row {
            x: 80; y: 56
            spacing: 18
            Rectangle { anchors.verticalCenter: parent.verticalCenter; width: 18; height: 18; radius: 9; color: "#d97757" }
            Text {
                anchors.verticalCenter: parent.verticalCenter
                text: "Погода"
                color: Theme.text1; font.family: Theme.font; font.weight: 800; font.pixelSize: 46
            }
            Text {
                anchors.verticalCenter: parent.verticalCenter
                text: root.city !== "" ? "·  " + root.city : ""
                color: Theme.text2; font.family: Theme.font; font.weight: 600; font.pixelSize: 36
            }
        }
        Row {
            anchors.right: parent.right; anchors.rightMargin: 80
            y: 36
            spacing: 22
            visible: root.now && root.now.t !== undefined
            Glyph {
                anchors.verticalCenter: parent.verticalCenter
                size: 76; stroke: 1.5
                name: root.icon(root.nowCond, root.nightNow)
                color: root.tint(root.nowCond, root.nightNow)
            }
            Text {
                anchors.verticalCenter: parent.verticalCenter
                text: root.now && root.now.t !== undefined ? root.deg(root.now.t) : ""
                color: Theme.text1; font.family: Theme.font; font.weight: 700; font.pixelSize: 86
            }
            Column {
                anchors.verticalCenter: parent.verticalCenter
                spacing: 2
                Text {
                    text: "Сейчас · " + (root.now && root.now.text ? root.now.text : "")
                    color: Theme.text1; font.family: Theme.font; font.weight: 600; font.pixelSize: 28
                }
                Text {
                    text: {
                        var a = []
                        if (root.now && root.now.hum >= 0) a.push("влажность " + root.now.hum + " %")
                        if (root.now && root.now.wind >= 0) a.push("ветер " + root.num1(root.now.wind) + " м/с")
                        return a.join("  ·  ")
                    }
                    color: Theme.text3; font.family: Theme.font; font.weight: 500; font.pixelSize: 24
                }
            }
        }

        // ---- week: seven tiles and the curve ----
        Item {
            id: weekView
            visible: root.view === "week"
            x: 80; y: 190
            width: parent.width - 160
            height: 560
            readonly property real gap: 20
            readonly property real tileW: (width - 6 * gap) / 7

            Repeater {
                model: root.weekDays
                delegate: Rectangle {
                    id: tile
                    required property var modelData
                    required property int index
                    readonly property bool chosen: root.weekStart + index === root.sel
                    readonly property var d: modelData
                    x: index * (weekView.tileW + weekView.gap)
                    width: weekView.tileW; height: 420
                    radius: 30
                    color: chosen ? Qt.rgba(1, 1, 1, 0.16) : Qt.rgba(1, 1, 1, 0.06)
                    border.width: chosen ? 3 : 1
                    border.color: chosen ? "#ffffff" : Qt.rgba(1, 1, 1, 0.08)
                    scale: chosen ? 1.04 : 1.0
                    opacity: d.trend ? 0.8 : 1.0
                    Behavior on scale { NumberAnimation { duration: 140; easing.type: Easing.OutCubic } }
                    Column {
                        anchors.horizontalCenter: parent.horizontalCenter
                        y: 26
                        spacing: 6
                        Text {
                            anchors.horizontalCenter: parent.horizontalCenter
                            text: tile.d.label !== "" ? tile.d.label : tile.d.wdLong
                            color: tile.d.weekend ? "#ffb38a" : Theme.text1
                            font.family: Theme.font; font.weight: 800; font.pixelSize: 30
                        }
                        Text {
                            anchors.horizontalCenter: parent.horizontalCenter
                            text: tile.d.dn + " " + tile.d.mon
                            color: Theme.text3; font.family: Theme.font; font.weight: 600; font.pixelSize: 22
                        }
                    }
                    Glyph {
                        anchors.horizontalCenter: parent.horizontalCenter
                        y: 118
                        size: 96; stroke: 1.4
                        name: root.icon(tile.d.cond, false)
                        color: root.tint(tile.d.cond, false)
                    }
                    Text {
                        anchors.horizontalCenter: parent.horizontalCenter
                        y: 228
                        text: (tile.d.trend ? "≈" : "") + root.deg(tile.d.hi)
                        color: Theme.text1; font.family: Theme.font; font.weight: 800; font.pixelSize: 62
                    }
                    Text {
                        anchors.horizontalCenter: parent.horizontalCenter
                        y: 306
                        text: root.deg(tile.d.lo)
                        color: Theme.text3; font.family: Theme.font; font.weight: 600; font.pixelSize: 34
                    }
                    Row {
                        anchors.horizontalCenter: parent.horizontalCenter
                        y: 364
                        spacing: 8
                        visible: tile.d.prob >= 0 || tile.d.precip > 0
                        Glyph {
                            anchors.verticalCenter: parent.verticalCenter
                            size: 24; stroke: 2; name: "droplet"
                            color: root.wetDay(tile.d) ? "#7fb4ff" : Theme.text4
                        }
                        Text {
                            anchors.verticalCenter: parent.verticalCenter
                            text: tile.d.prob >= 0 ? tile.d.prob + " %" : root.num1(tile.d.precip) + " мм"
                            color: root.wetDay(tile.d) ? "#a9cbff" : Theme.text3
                            font.family: Theme.font; font.weight: 700; font.pixelSize: 24
                        }
                    }
                }
            }

            // day (warm) and night (cool) temperatures through the week, a band between them
            Canvas {
                id: curve
                y: 436
                width: parent.width; height: 124
                onPaint: {
                    var g = getContext("2d")
                    g.reset()
                    var ds = root.weekDays
                    if (ds.length < 2) return
                    var top = -100, bot = 100
                    for (var i = 0; i < ds.length; i++) { top = Math.max(top, ds[i].hi); bot = Math.min(bot, ds[i].lo) }
                    var span = Math.max(4, top - bot)
                    function px(i) { return i * (weekView.tileW + weekView.gap) + weekView.tileW / 2 }
                    function py(t) { return 18 + (top - t) / span * (height - 36) }
                    function path(key) {
                        g.moveTo(px(0), py(ds[0][key]))
                        for (var i = 1; i < ds.length; i++) {
                            var mx = (px(i - 1) + px(i)) / 2
                            g.bezierCurveTo(mx, py(ds[i - 1][key]), mx, py(ds[i][key]), px(i), py(ds[i][key]))
                        }
                    }
                    // the band
                    g.beginPath()
                    path("hi")
                    for (var j = ds.length - 1; j >= 0; j--) {
                        if (j === ds.length - 1) g.lineTo(px(j), py(ds[j].lo))
                        else {
                            var m = (px(j + 1) + px(j)) / 2
                            g.bezierCurveTo(m, py(ds[j + 1].lo), m, py(ds[j].lo), px(j), py(ds[j].lo))
                        }
                    }
                    g.closePath()
                    var grad = g.createLinearGradient(0, 0, 0, height)
                    grad.addColorStop(0, "rgba(255,160,96,0.22)")
                    grad.addColorStop(1, "rgba(127,180,255,0.16)")
                    g.fillStyle = grad
                    g.fill()
                    g.lineWidth = 4; g.lineCap = "round"
                    g.strokeStyle = "#ffa060"; g.beginPath(); path("hi"); g.stroke()
                    g.strokeStyle = "#7fb4ff"; g.beginPath(); path("lo"); g.stroke()
                    for (var k = 0; k < ds.length; k++) {
                        var on = root.weekStart + k === root.sel
                        g.fillStyle = "#ffa060"; g.beginPath(); g.arc(px(k), py(ds[k].hi), on ? 9 : 6, 0, 2 * Math.PI); g.fill()
                        g.fillStyle = "#7fb4ff"; g.beginPath(); g.arc(px(k), py(ds[k].lo), on ? 9 : 6, 0, 2 * Math.PI); g.fill()
                    }
                }
                Connections {
                    target: root
                    function onSelChanged() { curve.requestPaint() }
                    function onDaysChanged() { curve.requestPaint() }
                }
            }
        }

        // ---- month: the calendar ----
        Item {
            id: monthView
            visible: root.view === "month"
            x: 80; y: 180
            width: 1220
            height: parent.height - y - 90
            readonly property real gap: 12
            readonly property int rows: Math.ceil((root.lead + root.days.length) / 7)
            readonly property real cellW: (width - 6 * gap) / 7
            readonly property real cellH: Math.min(134, (height - 44 - (rows - 1) * gap) / Math.max(1, rows))
            Repeater {
                model: ["Пн", "Вт", "Ср", "Чт", "Пт", "Сб", "Вс"]
                delegate: Text {
                    required property string modelData
                    required property int index
                    x: index * (monthView.cellW + monthView.gap) + 14
                    text: modelData
                    color: index >= 5 ? "#ffb38a" : Theme.text3
                    font.family: Theme.font; font.weight: 700; font.pixelSize: 24
                }
            }
            Repeater {
                model: root.lead + root.days.length
                delegate: Rectangle {
                    id: cell
                    required property int index
                    readonly property int di: index - root.lead
                    readonly property var d: di >= 0 ? root.days[di] : null
                    readonly property bool chosen: di === root.sel
                    x: (index % 7) * (monthView.cellW + monthView.gap)
                    y: 44 + Math.floor(index / 7) * (monthView.cellH + monthView.gap)
                    width: monthView.cellW; height: monthView.cellH
                    radius: 20
                    visible: d !== null
                    color: chosen ? Qt.rgba(1, 1, 1, 0.17) : d && d.trend ? Qt.rgba(1, 1, 1, 0.035) : Qt.rgba(1, 1, 1, 0.07)
                    border.width: chosen ? 3 : 1
                    border.color: chosen ? "#ffffff" : Qt.rgba(1, 1, 1, d && d.trend ? 0.05 : 0.09)
                    Text {
                        x: 14; y: 10
                        text: cell.d ? (cell.d.dn === 1 || cell.di === 0 ? cell.d.dn + " " + cell.d.mon.substring(0, 3) : cell.d.dn) : ""
                        color: cell.d && cell.d.weekend ? "#ffb38a" : Theme.text2
                        font.family: Theme.font; font.weight: 800; font.pixelSize: 24
                    }
                    Glyph {
                        anchors.right: parent.right; anchors.rightMargin: 12
                        y: 10
                        size: 42; stroke: 1.7
                        name: cell.d ? root.icon(cell.d.cond, false) : ""
                        color: cell.d ? root.tint(cell.d.cond, false) : "transparent"
                        opacity: cell.d && cell.d.trend ? 0.7 : 1.0
                    }
                    Row {
                        x: 14
                        anchors.bottom: parent.bottom; anchors.bottomMargin: 10
                        spacing: 10
                        Text {
                            id: cellHi
                            text: cell.d ? (cell.d.trend ? "≈" : "") + root.deg(cell.d.hi) : ""
                            color: Theme.text1; font.family: Theme.font; font.weight: 800; font.pixelSize: 34
                        }
                        Text {
                            anchors.baseline: cellHi.baseline
                            text: cell.d ? root.deg(cell.d.lo) : ""
                            color: Theme.text3; font.family: Theme.font; font.weight: 600; font.pixelSize: 24
                        }
                    }
                    // a wet day: a blue line along the bottom
                    Rectangle {
                        visible: cell.d !== null && root.wetDay(cell.d)
                        anchors.bottom: parent.bottom; anchors.bottomMargin: 4
                        anchors.horizontalCenter: parent.horizontalCenter
                        width: parent.width - 40; height: 4; radius: 2
                        color: "#7fb4ff"; opacity: cell.d && cell.d.trend ? 0.5 : 0.9
                    }
                }
            }
        }

        // ---- the chosen day: below the tiles (week), right of the calendar (month) ----
        Rectangle {
            id: panel
            visible: root.day !== null
            readonly property bool side: root.view === "month"
            x: side ? monthView.x + monthView.width + 40 : 80
            y: side ? monthView.y : weekView.y + weekView.height + 10
            width: side ? parent.width - x - 80 : parent.width - 160
            height: side ? monthView.height : parent.height - y - 80
            radius: 30
            color: Qt.rgba(0, 0, 0, 0.22)
            border.color: Qt.rgba(1, 1, 1, 0.07)

            readonly property var d: root.day
            readonly property var stats: {
                var d = panel.d, a = []
                if (!d) return a
                a.push({ k: "Днём", v: root.deg(d.hi) })
                a.push({ k: "Ночью", v: root.deg(d.lo) })
                if (d.precip === 0 && d.prob < 30)
                    a.push({ k: "Осадки", v: "нет" })
                else if (d.precip >= 0 || d.prob >= 0)
                    a.push({ k: "Осадки", v: (d.precip >= 0 ? root.num1(d.precip) + " мм" : "")
                                            + (d.precip >= 0 && d.prob >= 0 ? " · " : "") + (d.prob >= 0 ? d.prob + " %" : "") })
                if (d.wind >= 0) a.push({ k: "Ветер", v: root.num1(d.wind) + " м/с" })
                return a
            }

            Column {
                id: pHead
                x: 36; y: 26
                width: panel.side ? panel.width - 72 : 640
                spacing: 6
                Text {
                    width: parent.width
                    text: panel.d ? (panel.d.label !== "" ? panel.d.label + ", " + panel.d.wdLong.toLowerCase() : panel.d.wdLong) : ""
                    color: Theme.text1; font.family: Theme.font; font.weight: 800; font.pixelSize: 38
                    elide: Text.ElideRight
                }
                Text {
                    text: panel.d ? panel.d.dn + " " + panel.d.mon + "  ·  " + panel.d.text : ""
                    color: Theme.text2; font.family: Theme.font; font.weight: 600; font.pixelSize: 28
                }
                Text {
                    visible: panel.d !== null && panel.d.trend
                    width: parent.width
                    wrapMode: Text.Wrap
                    text: "Ориентировочно: долгосрочная тенденция, не точный прогноз"
                    color: "#ffcf8a"; font.family: Theme.font; font.weight: 600; font.pixelSize: 22
                }
            }
            // the big picture of the day (month: under the title)
            Glyph {
                visible: panel.side
                x: 36; y: pHead.y + pHead.height + 24
                size: 120; stroke: 1.3
                name: panel.d ? root.icon(panel.d.cond, false) : ""
                color: panel.d ? root.tint(panel.d.cond, false) : "transparent"
            }
            Grid {
                id: pStats
                x: 36
                y: panel.side ? pHead.y + pHead.height + 164 : pHead.y + pHead.height + 18
                columns: panel.side ? 2 : 4
                columnSpacing: panel.side ? 60 : 44; rowSpacing: panel.side ? 16 : 0
                Repeater {
                    model: panel.stats
                    delegate: Column {
                        required property var modelData
                        spacing: 2
                        Text { text: modelData.k; color: Theme.text3; font.family: Theme.font; font.weight: 600; font.pixelSize: 22 }
                        Text { text: modelData.v; color: Theme.text1; font.family: Theme.font; font.weight: 700; font.pixelSize: 32 }
                    }
                }
            }
            // the day by hours, where HA has them (today, tomorrow)
            Row {
                id: pHours
                visible: root.dayHours.length > 0 && !panel.side
                anchors.right: parent.right; anchors.rightMargin: 36
                anchors.verticalCenter: parent.verticalCenter
                spacing: 10
                Repeater {
                    model: root.dayHours
                    delegate: Column {
                        required property var modelData
                        width: 104
                        spacing: 6
                        Text {
                            anchors.horizontalCenter: parent.horizontalCenter
                            text: modelData.h
                            color: Theme.text3; font.family: Theme.font; font.weight: 600; font.pixelSize: 22
                        }
                        Glyph {
                            anchors.horizontalCenter: parent.horizontalCenter
                            size: 44; stroke: 1.7
                            name: root.icon(modelData.cond, modelData.night)
                            color: root.tint(modelData.cond, modelData.night)
                        }
                        Text {
                            anchors.horizontalCenter: parent.horizontalCenter
                            text: root.deg(modelData.t)
                            color: Theme.text1; font.family: Theme.font; font.weight: 700; font.pixelSize: 30
                        }
                    }
                }
            }
            Column {
                visible: root.dayHours.length > 0 && panel.side
                x: 36
                anchors.bottom: parent.bottom; anchors.bottomMargin: 28
                spacing: 4
                Text { text: "По часам"; color: Theme.text3; font.family: Theme.font; font.weight: 600; font.pixelSize: 22 }
                Repeater {
                    model: root.dayHours.slice(0, 6)
                    delegate: Row {
                        required property var modelData
                        spacing: 18
                        Text { width: 84; text: modelData.h; color: Theme.text3; font.family: Theme.font; font.weight: 600; font.pixelSize: 24 }
                        Glyph { size: 30; stroke: 1.8; name: root.icon(modelData.cond, modelData.night); color: root.tint(modelData.cond, modelData.night) }
                        Text { text: root.deg(modelData.t); color: Theme.text1; font.family: Theme.font; font.weight: 700; font.pixelSize: 26 }
                    }
                }
            }
        }

        // ---- footer ----
        Text {
            x: 80
            anchors.bottom: parent.bottom; anchors.bottomMargin: 26
            text: root.note + (root.fetchedAt > 0 ? " · обновлено " + Qt.formatDateTime(new Date(root.fetchedAt * 1000), "dd.MM HH:mm") : "") + (root.view === "month" && root.trendFrom >= 0 ? "   ·   ≈ — ориентировочно (после " + root.trendFrom + "-го дня)" : "")
            color: Theme.text3; font.family: Theme.font; font.weight: 500; font.pixelSize: 20
        }
        Text {
            anchors.right: parent.right; anchors.rightMargin: 80
            anchors.bottom: parent.bottom; anchors.bottomMargin: 26
            text: root.canRetry ? "ОК — повторить загрузку     Назад — закрыть" : "◀ ▶  день" + (root.view === "month" ? "     ▲ ▼  неделя" : "")
                  + "     ОК  " + (root.view === "week" ? "месяц" : "неделя") + "     Назад  закрыть"
            color: Theme.text4; font.family: Theme.font; font.weight: 600; font.pixelSize: 22
        }
    }
}
