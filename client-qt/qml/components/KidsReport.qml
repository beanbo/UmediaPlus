import QtQuick
import App

// «Что смотрели» (docs/27-kids-mode.md): the grown-ups' report over the kids settings, which asked the PIN already.
// Seven days as bars — the minutes against that day's limit, today on the right — and for the chosen day what was
// watched, the longest first: the title, what it is, the episodes, the minutes. The gateway keeps it from the TV's
// ticks (GET /api/kids/report). ←→ pick the day, ↑↓ scroll the list, «Назад» closes. The page passes the keys in.
Item {
    id: rep
    visible: opened
    property bool opened: false
    property bool wanted: false            // asked for: opened, or preloaded for the settings row's week total
    property var days: []                  // the latest first
    property bool loading: false
    property string error: ""
    property int di: 0                     // the chosen day in `days` (0 = today)
    readonly property var day: di < days.length ? days[di] : null
    readonly property var titles: day ? day.titles : []

    function open() {
        opened = true; wanted = true; loading = true; error = ""; di = 0; list.contentY = 0
        KidsMode.loadReport(7)
    }
    // The week's total for the settings row, the report itself not shown.
    function preload() { wanted = true; loading = true; KidsMode.loadReport(7) }
    function close() { opened = false }
    Connections {
        target: KidsMode
        function onReportLoaded(d, err) {
            if (!rep.wanted) return
            rep.loading = false
            rep.error = err
            rep.days = d
        }
    }
    onDiChanged: list.contentY = 0

    // ←→ the day (older to the left), ↑↓ the list, «Назад» closes. True when the key was the report's.
    function handleKey(k) {
        if (!opened) return false
        if (k === Qt.Key_Escape || k === Qt.Key_Back || k === Qt.Key_Backspace) close()
        else if (k === Qt.Key_Left) di = Math.min(Math.max(0, days.length - 1), di + 1)
        else if (k === Qt.Key_Right) di = Math.max(0, di - 1)
        else if (k === Qt.Key_Down) list.contentY = Math.max(0, Math.min(list.contentHeight - list.height, list.contentY + 2 * 104))
        else if (k === Qt.Key_Up) list.contentY = Math.max(0, list.contentY - 2 * 104)
        return true
    }

    // ---- words -----------------------------------------------------------------------------------
    readonly property var wdShort: ["Вс", "Пн", "Вт", "Ср", "Чт", "Пт", "Сб"]
    readonly property var wdLong: ["Воскресенье", "Понедельник", "Вторник", "Среда", "Четверг", "Пятница", "Суббота"]
    readonly property var months: ["января", "февраля", "марта", "апреля", "мая", "июня", "июля", "августа",
                                   "сентября", "октября", "ноября", "декабря"]
    function plural(n, one, few, many) {
        var m10 = n % 10, m100 = n % 100
        return (m10 === 1 && m100 !== 11) ? one : (m10 >= 2 && m10 <= 4 && (m100 < 12 || m100 > 14)) ? few : many
    }
    function dur(sec) {
        if (sec <= 0) return "0 мин"
        if (sec < 60) return "меньше минуты"
        var min = Math.round(sec / 60), h = Math.floor(min / 60), m = min % 60
        return (h > 0 ? h + " ч" : "") + (h > 0 && m > 0 ? " " : "") + (m > 0 || h === 0 ? m + " мин" : "")
    }
    function dateText(d) {
        var p = String(d.date).split("-")
        return wdLong[d.weekday] + ", " + parseInt(p[2], 10) + " " + months[parseInt(p[1], 10) - 1]
    }
    function shortDate(d) {
        var p = String(d.date).split("-")
        return parseInt(p[2], 10) + "." + p[1]
    }
    // What the thing is — as the kids title page says it, from the catalog's genres.
    function kindText(t) {
        if (t.kind === "video") return "Видео с YouTube"
        if (t.kind === "songs") return "Песенки"
        var c = Catalog.title(t.id) || {}
        var g = (c.genres || []).map(function (x) { return String(x).toLowerCase() })
        var series = t.kind === "series"
        if (g.indexOf("documentary") >= 0 || g.indexOf("документальный") >= 0) return series ? "Сериал о природе" : "Фильм о природе"
        if (g.indexOf("animation") >= 0 || g.indexOf("мультфильм") >= 0) return series ? "Мультсериал" : "Мультфильм"
        return series ? "Сериал" : "Фильм"
    }
    // [[2, 12], [2, 13], [2, 14]] → «2 сезон: серии 12–14»; one season (the first) without its number.
    function epsText(eps) {
        if (!eps || eps.length === 0) return ""
        var by = {}, order = []
        for (var i = 0; i < eps.length; i++) {
            var s = eps[i][0], e = eps[i][1]
            if (by[s] === undefined) { by[s] = []; order.push(s) }
            by[s].push(e)
        }
        var parts = []
        for (var j = 0; j < order.length; j++) {
            var l = by[order[j]], out = [], a = 0
            while (a < l.length) {
                var b = a
                while (b + 1 < l.length && l[b + 1] === l[b] + 1) b++
                out.push(b - a >= 2 ? l[a] + "–" + l[b] : b > a ? l[a] + ", " + l[b] : String(l[a]))
                a = b + 1
            }
            var shown = out.length > 5 ? out.slice(0, 5).join(", ") + "…" : out.join(", ")
            parts.push((order.length > 1 || order[j] > 1 ? order[j] + " сезон: " : "") + (l.length === 1 ? "серия " : "серии ") + shown)
        }
        return parts.join(" · ")
    }
    function posterOf(t) {
        var c = Catalog.title(t.id) || {}
        return String(c.poster || t.poster || "")
    }
    readonly property int weekSec: {
        var s = 0
        for (var i = 0; i < days.length; i++) s += days[i].watchedSec
        return s
    }
    readonly property int scaleSec: {
        var m = 60
        for (var i = 0; i < days.length; i++) m = Math.max(m, days[i].watchedSec, days[i].limitSec)
        return m
    }

    // ---- look --------------------------------------------------------------------------------------
    Rectangle {
        anchors.fill: parent
        color: Qt.rgba(0.03, 0.035, 0.08, 0.82)
        MouseArea { anchors.fill: parent; onClicked: rep.close() }
    }
    Rectangle {
        id: panel
        anchors.horizontalCenter: parent.horizontalCenter
        y: 70
        width: 1480; height: 940
        radius: 28
        color: Theme.bgRaised; border.color: Qt.rgba(1, 1, 1, 0.10)
        MouseArea { anchors.fill: parent }

        Text {
            x: 48; y: 40
            text: "Что смотрели"
            color: Theme.text1; font.family: Theme.font; font.pixelSize: 38; font.weight: 800
        }
        Text {
            x: 48; y: 94
            width: panel.width - 96; elide: Text.ElideRight
            text: rep.loading ? "Загружаю…" : rep.error !== "" ? rep.error
                  : "За " + rep.days.length + " " + rep.plural(rep.days.length, "день", "дня", "дней") + " — " + rep.dur(rep.weekSec)
                    + (rep.days.length > 0 ? " · в среднем " + rep.dur(Math.round(rep.weekSec / rep.days.length)) + " в день" : "")
            color: rep.error !== "" ? Theme.error : Theme.text3
            font.family: Theme.font; font.pixelSize: 20; font.weight: 600
        }

        // The week: oldest on the left, today on the right; the line is that day's limit.
        Row {
            id: week
            x: 48; y: 150
            spacing: 18
            visible: rep.days.length > 0
            Repeater {
                model: rep.days.length
                delegate: Rectangle {
                    id: col
                    required property int index
                    readonly property int dIdx: rep.days.length - 1 - index
                    readonly property var d: rep.days[dIdx]
                    readonly property bool foc: rep.di === dIdx
                    readonly property real full: 150
                    width: (panel.width - 96 - 18 * (rep.days.length - 1)) / rep.days.length
                    height: 262
                    radius: 18
                    color: foc ? Qt.rgba(1, 1, 1, 0.07) : "transparent"
                    border.color: foc ? "#ffffff" : "transparent"; border.width: 3
                    Text {
                        anchors.horizontalCenter: parent.horizontalCenter
                        y: 16
                        text: col.d.watchedSec > 0 ? rep.dur(col.d.watchedSec) : "—"
                        color: col.d.watchedSec > col.d.limitSec ? "#ff8a6b" : col.foc ? Theme.text1 : Theme.text2
                        font.family: Theme.font; font.pixelSize: 19; font.weight: 800
                    }
                    Item {
                        id: barBox
                        anchors.horizontalCenter: parent.horizontalCenter
                        y: 52
                        width: 64; height: col.full
                        Rectangle {   // the track
                            anchors.fill: parent; radius: 12
                            color: Qt.rgba(1, 1, 1, 0.06)
                        }
                        Rectangle {   // what was watched
                            anchors.bottom: parent.bottom
                            width: parent.width; radius: 12
                            height: col.d.watchedSec > 0 ? Math.max(8, col.full * Math.min(1, col.d.watchedSec / rep.scaleSec)) : 0
                            color: "#ffd23f"
                        }
                        Rectangle {   // that day's limit
                            visible: col.d.limitSec > 0
                            x: -10; width: parent.width + 20; height: 3; radius: 1.5
                            y: parent.height - col.full * Math.min(1, col.d.limitSec / rep.scaleSec) - 1
                            color: Qt.rgba(1, 1, 1, 0.55)
                        }
                    }
                    Text {
                        anchors.horizontalCenter: parent.horizontalCenter
                        y: 214
                        text: col.dIdx === 0 ? "Сегодня" : rep.wdShort[col.d.weekday] + " " + rep.shortDate(col.d)
                        color: col.foc ? Theme.text1 : Theme.text3
                        font.family: Theme.font; font.pixelSize: 18; font.weight: col.foc ? 800 : 600
                    }
                    MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: rep.di = col.dIdx }
                }
            }
        }

        // The chosen day.
        Text {
            id: dayHead
            x: 48; y: 440
            width: panel.width - 96; elide: Text.ElideRight
            visible: rep.day !== null
            text: rep.day === null ? ""
                  : rep.dateText(rep.day) + " — " + rep.dur(rep.day.watchedSec) + " из " + rep.dur(rep.day.limitSec)
                    + (rep.day.bonusMin > 0 ? " · +" + rep.day.bonusMin + " мин от взрослых" : "")
            color: Theme.text1; font.family: Theme.font; font.pixelSize: 26; font.weight: 800
        }
        Text {
            x: 48; y: 500
            visible: rep.day !== null && rep.titles.length === 0
            width: panel.width - 96; wrapMode: Text.WordWrap
            text: rep.day !== null && rep.day.watchedSec > 0
                  ? "Время шло, но что именно смотрели, ТВ не сказал: так считала прежняя версия приложения."
                  : "В этот день ничего не смотрели."
            color: Theme.text2; font.family: Theme.font; font.pixelSize: 21; font.weight: 600
        }
        Flickable {
            id: list
            x: 36; y: 492
            width: panel.width - 72
            height: panel.height - y - 84
            contentHeight: listCol.implicitHeight
            clip: true
            // The glyphs are Shapes, which the clip does not cut (see KidsSettingsScreen): drawn into a layer, they are.
            layer.enabled: true
            interactive: false
            Behavior on contentY { NumberAnimation { duration: Theme.motionMs(160); easing.type: Easing.OutCubic } }
            Column {
                id: listCol
                width: list.width
                Repeater {
                    model: rep.titles
                    delegate: Item {
                        id: tr
                        required property int index
                        required property var modelData
                        readonly property bool wide: tr.modelData.kind === "video"
                        readonly property bool square: tr.modelData.kind === "songs"
                        width: listCol.width; height: 104
                        Rectangle {   // the hairline between rows
                            visible: tr.index > 0
                            anchors.left: parent.left; anchors.right: parent.right
                            anchors.leftMargin: 12; anchors.rightMargin: 12
                            height: 1; color: Qt.rgba(1, 1, 1, 0.07)
                        }
                        Rectangle {
                            id: pic
                            x: 12
                            anchors.verticalCenter: parent.verticalCenter
                            width: tr.wide ? 140 : tr.square ? 80 : 58
                            height: tr.wide ? 79 : tr.square ? 80 : 86
                            radius: 10
                            color: Theme.surface2
                            clip: true
                            Glyph {
                                anchors.centerIn: parent
                                visible: img.status !== Image.Ready
                                name: tr.wide ? "video" : tr.square ? "music" : "video"
                                size: 26; color: Theme.text3
                            }
                            Image {
                                id: img
                                anchors.fill: parent
                                source: rep.posterOf(tr.modelData)
                                fillMode: Image.PreserveAspectCrop; asynchronous: true
                            }
                        }
                        Column {
                            anchors.left: pic.right; anchors.leftMargin: 24
                            anchors.right: mins.left; anchors.rightMargin: 24
                            anchors.verticalCenter: parent.verticalCenter
                            spacing: 4
                            Text {
                                width: parent.width; elide: Text.ElideRight
                                text: tr.modelData.name !== "" ? tr.modelData.name : "Без названия"
                                color: Theme.text1; font.family: Theme.font; font.pixelSize: 24; font.weight: 700
                            }
                            Text {
                                width: parent.width; elide: Text.ElideRight
                                text: rep.kindText(tr.modelData) + (tr.modelData.eps.length > 0 ? " · " + rep.epsText(tr.modelData.eps) : "")
                                color: Theme.text3; font.family: Theme.font; font.pixelSize: 18; font.weight: 500
                            }
                        }
                        Text {
                            id: mins
                            anchors.right: parent.right; anchors.rightMargin: 16
                            anchors.verticalCenter: parent.verticalCenter
                            text: rep.dur(tr.modelData.sec)
                            color: Theme.text1; font.family: Theme.font; font.pixelSize: 22; font.weight: 800
                        }
                    }
                }
            }
        }

        Text {
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.bottom: parent.bottom; anchors.bottomMargin: 30
            text: "←→ — день · ↑↓ — список · «Назад» — к настройкам"
            color: Theme.text3; font.family: Theme.font; font.pixelSize: 17; font.weight: 600
        }
    }
}
