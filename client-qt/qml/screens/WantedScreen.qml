import QtQuick
import App

// «Желаемое» — what no source carries yet, and its download onto the HDD (src/Wanted.h ↔ server/Wanted.h).
// Left: the list — poster, title, what is happening to it. Right: the title in focus — its releases on the
// owner's own indexers (the candidate list the player's «Источник» menu offered for STREAMING until
// 2026-10-23); OK on a release downloads it whole onto the HDD, then progress, «Отменить», and once the
// catalog has it, «Смотреть». Meant for the PC (the owner picks releases there), and drivable by the remote.
// Keys: ↑/↓ within a column, ←/→ between the list and the panel, OK, Back (panel → list → leave).
Item {
    id: ws
    focus: true
    signal back()
    signal openTitle(string id)

    property string selId: ""              // the title in the right panel
    property string area: "list"           // "list" | "actions" | "releases"
    property int actIdx: 0
    property int relIdx: 0
    property var relCache: ({})            // id -> { status, items }: a Jackett sweep takes 10-30 s, once per visit
    property string relLoading: ""         // id whose releases are on the way
    property string planJobId: ""
    property bool planOpen: false
    property int planIndex: 0
    property bool confirmFocused: false
    property string previewRequested: ""
    property string toast: ""

    readonly property var items: Wanted.items
    readonly property int selIndex: {
        for (var i = 0; i < items.length; i++) if (items[i].id === selId) return i
        return -1
    }
    readonly property var sel: selIndex >= 0 ? items[selIndex] : ({})
    readonly property string selState: sel.state !== undefined ? sel.state : ""
    // The catalog's own card: whether the title plays now (from the HDD, or umedia picked it up meanwhile).
    readonly property var selCard: (Catalog.revision >= 0 && selId !== "") ? Catalog.title(selId) : ({})
    readonly property bool selPlayable: selCard.id !== undefined && selCard.available === true
    readonly property var rel: relCache[selId] !== undefined ? relCache[selId] : null
    readonly property var releases: rel ? rel.items : []
    readonly property bool canPick: selState === "wanted" || selState === "error"
    readonly property var actions: {
        if (selId === "") return []
        var a = []
        if (selPlayable) a.push({ k: "watch", t: "Смотреть", icon: "play", v: "primary" })
        if (selState === "review") a.push({ k:"plan", t:"Состав загрузки", icon:"list", v:"primary" })
        if (selState === "downloading") a.push({ k:"pause", t:"Приостановить", icon:"pause", v:"primary" })
        if (selState === "paused") a.push({ k:"resume", t:"Продолжить загрузку", icon:"play", v:"primary" })
        if (["starting","downloading","paused","review"].indexOf(selState)>=0)
            a.push({ k:"cancel", t:sel.partialBytes>0 ? "Отменить и освободить "+gb(sel.partialBytes) : "Отменить", icon:"close", v:"secondary" })
        if (canPick)
            a.push({ k: "find", t: rel ? "Искать снова" : "Найти раздачи", icon: "search", v: selPlayable ? "secondary" : "primary" })
        a.push({ k: "page", t: "Страница", icon: "chevronRight", v: "ghost" })
        a.push({ k: "remove", t: "Убрать из списка", icon: "trash", v: "ghost" })
        return a
    }

    function gb(b) {   // a size the way people say it: «640 МБ», «7,4 ГБ»
        b = b || 0
        if (b < 1073741824) return Math.round(b / 1048576) + " МБ"
        return (Math.round(b / 107374182.4) / 10).toString().replace(".", ",") + " ГБ"
    }
    function mbps(b) { return (Math.round((b || 0) / 104857.6) / 10).toString().replace(".", ",") + " МБ/с" }
    function stateLine(it) {
        var st = it.state || "wanted"
        if (st === "wanted") return it.source ? "уже есть в каталоге (" + srcName(it.source) + ")" : "ждёт раздачу"
        if (st === "starting") return "добавляем раздачу, ждём список файлов…"
        if (st === "downloading") {
            var s = Math.floor((it.progress || 0) * 100) + "% · " + gb(it.bytes) + " из " + gb(it.total)
            if ((it.stalledMs || 0) > 10 * 60000) return s + " · нет данных " + Math.floor(it.stalledMs / 60000) + " мин — мало сидов?"
            return s + ((it.speedBps || 0) > 0 ? " · " + mbps(it.speedBps) : "")
        }
        if (st === "paused") return "Приостановлено · сохранено " + gb(it.bytes)
        if (st === "review") return it.error || ("Готов состав · " + it.files + " файлов · " + gb(it.total))
        if (st === "done") return it.source ? "на HDD — можно смотреть" : "скачано на HDD, каталог обновляется…"
        return "ошибка: " + (it.error || "неизвестная")
    }
    function srcName(s) { return ({ local: "HDD", umedia: "Umedia", multi: "несколько источников" })[s] || s }
    function stateColor(it) {
        var st = it.state || "wanted"
        return st === "error" ? Theme.error : (st === "done" && it.source) ? Theme.success
             : st === "downloading" || st === "starting" ? Theme.accent : Theme.text3
    }

    function select(id) {
        if (selId === id) return
        selId = id
        actIdx = 0
        relIdx = 0
        if (area === "releases") area = "actions"
    }
    function moveSel(d) {
        if (items.length === 0) return
        var i = Math.max(0, Math.min(items.length - 1, (selIndex < 0 ? 0 : selIndex + d)))
        select(items[i].id)
        listView.positionViewAtIndex(i, ListView.Contain)
    }
    function findReleases() {
        if (selId === "" || relLoading === selId) return
        relLoading = selId
        Wanted.requestReleases(selId)
    }
    // Into the panel: a title still waiting for a release gets its search started right away.
    function enterPanel() {
        if (selId === "") return
        area = "actions"
        actIdx = 0
        if (canPick && !rel) findReleases()
    }
    function runAction(k) {
        if (k === "watch" || k === "page") { ws.openTitle(selId); return }
        if (k === "pause" || k === "resume") { Wanted.jobAction(selId,k,String(sel.jobId || "")); return }
        if (k === "plan") { planJobId=String(sel.jobId || ""); planIndex=0; confirmFocused=false; planOpen=true; return }
        if (k === "cancel") { Wanted.cancel(selId); return }
        if (k === "find") { findReleases(); return }
        if (k === "remove") {
            var i = selIndex
            Wanted.remove(selId)
            area = "list"
            Qt.callLater(function () {
                if (ws.items.length === 0) { ws.selId = ""; return }
                ws.select(ws.items[Math.min(i, ws.items.length - 1)].id)
            })
        }
    }
    function pickRelease(r) {
        if (!r || !canPick) return
        if (!Wanted.hddConfigured) { showToast("HDD-папка не настроена на ПК (UMP_LOCAL_MEDIA_DIR)"); return }
        previewRequested = selId
        Wanted.download(selId, r.link, r.title)
        area = "actions"
        actIdx = 0
        showToast("Получаем список файлов")
    }
    function showToast(t) { toast = t; toastTimer.restart() }
    Timer { id: toastTimer; interval: 7000; onTriggered: ws.toast = "" }

    readonly property bool diskAlert: Wanted.reachable && Wanted.hddStatusText !== ""
    onDiskAlertChanged: if (!diskAlert && area === "disk") area = "list"

    onSelStateChanged: {
        if (selState==="review" && previewRequested===selId) { previewRequested=""; runAction("plan") }
        if (selState!=="review") planOpen=false
    }
    function goBack() {
        if (planOpen) { planOpen=false; return }
        if (area !== "list") { area = "list"; return }
        ws.back()
    }
    function handleKey(k) {
        var ok = (k === Qt.Key_Return || k === Qt.Key_Enter || k === Qt.Key_Select)
        if (k === Qt.Key_Escape || k === Qt.Key_Back || k === Qt.Key_Backspace) { goBack(); return true }
        if (planOpen) {
            var n=(sel.plan || []).length
            if (k===Qt.Key_Right) confirmFocused=true
            else if (k===Qt.Key_Left) confirmFocused=false
            else if (k===Qt.Key_Down && planIndex+1>=n) confirmFocused=true
            else if (k===Qt.Key_Up && confirmFocused) confirmFocused=false
            else if (k===Qt.Key_Down || k===Qt.Key_Up) planIndex=Math.max(0,Math.min(n-1,planIndex+(k===Qt.Key_Down?1:-1)))
            else if (ok && confirmFocused) Wanted.jobAction(selId,"confirm",planJobId)
            planList.positionViewAtIndex(planIndex,ListView.Contain)
            return true
        }
        if (area === "disk") {
            if (ok) Wanted.checkDisk()
            else if (k === Qt.Key_Down) area = "list"
            return true
        }
        if (area === "list") {
            if (diskAlert && ((k === Qt.Key_Up && selIndex <= 0) || (ok && items.length === 0))) {
                area = "disk"
                if (ok) Wanted.checkDisk()
            } else if (k === Qt.Key_Up) moveSel(-1)
            else if (k === Qt.Key_Down) moveSel(1)
            else if (k === Qt.Key_Right || ok) enterPanel()
            else return false
            return true
        }
        if (area === "actions") {
            if (k === Qt.Key_Left) { if (actIdx > 0) actIdx--; else area = "list" }
            else if (k === Qt.Key_Right) actIdx = Math.min(actions.length - 1, actIdx + 1)
            else if (k === Qt.Key_Down) { if (canPick && releases.length > 0) { area = "releases"; relIdx = 0 } }
            else if (k === Qt.Key_Up) {}
            else if (ok) { if (actions[actIdx]) runAction(actions[actIdx].k) }
            else return false
            return true
        }
        if (k === Qt.Key_Up) { if (relIdx > 0) relIdx--; else area = "actions" }
        else if (k === Qt.Key_Down) relIdx = Math.min(releases.length - 1, relIdx + 1)
        else if (k === Qt.Key_Left) area = "list"
        else if (ok) pickRelease(releases[relIdx])
        else return false
        return true
    }
    Keys.onPressed: (e) => { if (ws.handleKey(e.key)) e.accepted = true }
    // Phone web-remote D-pad (#38): the same moves as the keyboard.
    function remoteKey(dir) {
        var m = { up: Qt.Key_Up, down: Qt.Key_Down, left: Qt.Key_Left,
                  right: Qt.Key_Right, ok: Qt.Key_Return, back: Qt.Key_Escape }
        if (m[dir] !== undefined) ws.handleKey(m[dir])
    }
    // Opened for a particular title (the title page / the «Моё» shelf): it is the one in the panel, with
    // the focus there and — when it still waits for a release — its search already running.
    property bool _enterOnLoad: false
    function openFor(id) {
        area = "list"
        if (id !== "" && id !== undefined) {
            if (selId !== id) { relIdx = 0; actIdx = 0 }
            selId = id
            _enterOnLoad = true
            Qt.callLater(_maybeEnter)
        } else if (selId === "" && items.length > 0) selId = items[0].id
        Wanted.refresh()
    }
    function _maybeEnter() { if (_enterOnLoad && selIndex >= 0) { _enterOnLoad = false; enterPanel() } }
    // The list arriving re-evaluates selIndex AFTER the items-changed handler has run — so the entry waits
    // for selIndex itself.
    onSelIndexChanged: if (_enterOnLoad) Qt.callLater(_maybeEnter)

    onVisibleChanged: if (visible) Wanted.refresh()
    // While this screen is up the list is re-read every two seconds (download progress).
    Binding { target: Wanted; property: "watching"; value: ws.visible }
    onItemsChanged: {
        if (planOpen && planJobId!==String(sel.jobId || "")) planOpen=false
        if (selId === "" && items.length > 0) selId = items[0].id
        _maybeEnter()
        if (actIdx >= actions.length) actIdx = Math.max(0, actions.length - 1)
        if (relIdx >= releases.length) relIdx = Math.max(0, releases.length - 1)
    }
    onActionsChanged: if (actIdx >= actions.length) actIdx = Math.max(0, actions.length - 1)
    Connections {
        target: Wanted
        function onReleasesReady(id, status, list) {
            var c = Object.assign({}, ws.relCache)
            c[id] = { status: status, items: list }
            ws.relCache = c
            if (ws.relLoading === id) ws.relLoading = ""
        }
        function onActionDone(id, ok, message) { if (!ok && message !== "") ws.showToast(message) }
    }

    Rectangle { anchors.fill: parent; color: Theme.bgBase }

    // ---- back ----
    Rectangle {
        x: 56; y: 34; z: 10
        height: 52; width: backRow.implicitWidth + 38; radius: 999
        color: Qt.rgba(0.03, 0.035, 0.055, 0.55)
        border.color: Qt.rgba(1, 1, 1, 0.12)
        Row {
            id: backRow
            anchors.centerIn: parent; spacing: 10
            Glyph { name: "arrowLeft"; size: 22; color: Theme.text1; anchors.verticalCenter: parent.verticalCenter }
            Text { text: "Назад"; color: Theme.text1; font.family: Theme.font; font.weight: 700; font.pixelSize: 17; anchors.verticalCenter: parent.verticalCenter }
        }
        MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: ws.back() }
    }

    // ---- header ----
    Column {
        x: 64; y: 112
        width: parent.width - 128
        spacing: 8
        Text {
            text: "Желаемое"
            color: "#f6f8fc"; font.family: Theme.font; font.weight: 800; font.pixelSize: 52; font.letterSpacing: -1.2
        }
        Text {
            width: parent.width
            text: !Wanted.reachable && Wanted.loaded ? "ПК-шлюз сейчас не отвечает — показан последний известный список."
                : ws.diskAlert ? Wanted.hddStatusText
                : !Wanted.hddConfigured && Wanted.loaded ? "На ПК не настроена HDD-папка (UMP_LOCAL_MEDIA_DIR) — скачивать некуда."
                : "Чего нет ни в Umedia, ни на HDD. Выберите раздачу — она скачается целиком на HDD и будет играть оттуда."
                  + (Wanted.hddDir !== "" ? "  HDD: " + Wanted.hddDir + (Wanted.hddFreeBytes >= 0 ? " · свободно " + ws.gb(Wanted.hddFreeBytes) + (Wanted.hddReservedBytes>0 ? " · после очереди "+ws.gb(Wanted.hddFreeAfterQueue) : "") : "") : "")
            color: (!Wanted.reachable && Wanted.loaded) || (!Wanted.hddConfigured && Wanted.loaded) ? Theme.error : Theme.text3
            font.family: Theme.font; font.weight: 500; font.pixelSize: 17
            wrapMode: Text.WordWrap
        }
        Btn {
            visible: ws.diskAlert
            text: "Проверить папку"
            focused: ws.area === "disk"
            onHoverEntered: ws.area = "disk"
            onClicked: Wanted.checkDisk()
        }
    }

    // ---- the list ----
    ListView {
        id: listView
        x: 64; y: ws.diskAlert ? 300 : 250
        width: 760
        height: parent.height - y - 40
        clip: true
        spacing: 10
        model: ws.items
        boundsBehavior: Flickable.StopAtBounds
        delegate: Rectangle {
            id: row
            required property var modelData
            required property int index
            readonly property bool selected: modelData.id === ws.selId
            readonly property bool foc: selected && ws.area === "list"
            width: listView.width
            height: 132
            radius: 16
            color: selected ? Qt.rgba(1, 1, 1, 0.08) : Qt.rgba(1, 1, 1, 0.03)
            border.width: foc ? 3 : 1
            border.color: foc ? Theme.accent : (selected ? Theme.alpha(Theme.accent, 0.45) : Theme.border)

            ArtRect {
                x: 14; y: 12; width: 72; height: 108
                posterUrl: row.modelData.poster !== undefined ? row.modelData.poster : ""
                angle: 150
            }
            Column {
                x: 104; y: 18
                width: row.width - 104 - 20
                spacing: 6
                Text {
                    width: parent.width
                    text: row.modelData.title || row.modelData.id
                    color: Theme.text1; font.family: Theme.font; font.weight: 800; font.pixelSize: 22
                    elide: Text.ElideRight
                }
                Text {
                    width: parent.width
                    text: [row.modelData.year > 0 ? String(row.modelData.year) : "", row.modelData.type === "series" ? "сериал" : "фильм",
                           row.modelData.origTitle && row.modelData.origTitle !== row.modelData.title ? row.modelData.origTitle : ""]
                          .filter(function (x) { return x !== "" }).join(" · ")
                    color: Theme.text3; font.family: Theme.font; font.weight: 500; font.pixelSize: 15
                    elide: Text.ElideRight
                }
                Text {
                    width: parent.width
                    text: ws.stateLine(row.modelData)
                    color: ws.stateColor(row.modelData); font.family: Theme.font; font.weight: 700; font.pixelSize: 15
                    elide: Text.ElideRight
                }
                ProgressBar {
                    visible: row.modelData.state === "downloading"
                    width: parent.width
                    value: row.modelData.progress || 0
                }
            }
            MouseArea {
                anchors.fill: parent
                cursorShape: Qt.PointingHandCursor
                onClicked: { ws.select(row.modelData.id); ws.area = "list"; if (ws.canPick && !ws.rel) ws.findReleases() }
            }
        }
    }
    Column {
        visible: Wanted.loaded && ws.items.length === 0
        x: 64; y: 280
        width: 760
        spacing: 12
        Text {
            text: "Здесь пока пусто"
            color: Theme.text1; font.family: Theme.font; font.weight: 800; font.pixelSize: 26
        }
        Text {
            width: parent.width
            text: "На странице фильма или сериала, которого нет ни в Umedia, ни на HDD, нажмите «В желаемое» — он появится здесь, и его можно будет скачать на HDD."
            color: Theme.text3; font.family: Theme.font; font.weight: 500; font.pixelSize: 17; lineHeight: 1.35
            wrapMode: Text.WordWrap
        }
    }

    // ---- the title in focus ----
    Item {
        id: panel
        visible: ws.selId !== "" && ws.selIndex >= 0
        x: 64 + 760 + 44; y: ws.diskAlert ? 300 : 250
        width: parent.width - x - 64
        height: parent.height - y - 40

        Column {
            id: head
            width: parent.width
            spacing: 10
            Text {
                width: parent.width
                text: ws.sel.title || ""
                color: "#f6f8fc"; font.family: Theme.font; font.weight: 800; font.pixelSize: 36
                elide: Text.ElideRight
            }
            Text {
                width: parent.width
                text: ws.stateLine(ws.sel)
                color: ws.stateColor(ws.sel); font.family: Theme.font; font.weight: 700; font.pixelSize: 18
                wrapMode: Text.WordWrap
            }
            ProgressBar {
                visible: ws.selState === "downloading"
                width: parent.width
                barHeight: 8
                value: ws.sel.progress || 0
            }
            Text {
                visible: (ws.selState === "starting" || ws.selState === "downloading" || ws.selState === "done") && (ws.sel.release || "") !== ""
                width: parent.width
                text: "Раздача: " + (ws.sel.release || "") + ((ws.sel.files || 0) > 1 ? " · файлов: " + ws.sel.filesDone + " из " + ws.sel.files : "")
                color: Theme.text3; font.family: Theme.font; font.weight: 500; font.pixelSize: 15
                wrapMode: Text.WordWrap
            }
            Row {
                spacing: 14
                topPadding: 8
                Repeater {
                    model: ws.actions
                    delegate: Btn {
                        required property var modelData
                        required property int index
                        variant: modelData.v
                        icon: modelData.icon
                        text: modelData.t
                        focused: ws.area === "actions" && ws.actIdx === index
                        onHoverEntered: { ws.area = "actions"; ws.actIdx = index }
                        onClicked: { ws.area = "actions"; ws.actIdx = index; ws.runAction(modelData.k) }
                    }
                }
            }
        }

        // ---- releases ----
        Column {
            id: relHead
            visible: ws.canPick
            y: head.height + 26
            width: parent.width
            spacing: 6
            Text {
                text: "Раздачи на ваших трекерах"
                color: Theme.text1; font.family: Theme.font; font.weight: 800; font.pixelSize: 22
            }
            Text {
                width: parent.width
                wrapMode: Text.WordWrap
                color: Theme.text3; font.family: Theme.font; font.weight: 500; font.pixelSize: 15
                text: {
                    if (ws.relLoading === ws.selId) return "Ищем по русскому и оригинальному названию… это 10–30 секунд"
                    if (!ws.rel) return "Нажмите «Найти раздачи». Выбранная раздача скачается целиком на HDD."
                    var s = ws.rel.status
                    if (s === "not_configured") return "Поиск раздач не настроен на ПК (Jackett)."
                    if (s === "indexer_down") return "Индексер (Jackett) сейчас не отвечает — попробуйте позже."
                    if (s === "error") return "Не удалось спросить ПК."
                    if (ws.releases.length === 0) return "Ничего не нашлось."
                    return (s === "stale" ? "Список сохранённый — индексер сейчас молчит. " : "")
                         + "Сверху — лучшее качество. OK / клик по раздаче — скачать её на HDD."
                }
            }
        }
        ListView {
            id: relView
            visible: ws.canPick && ws.releases.length > 0
            y: relHead.y + relHead.height + 12
            width: parent.width
            height: parent.height - y
            clip: true
            spacing: 6
            model: ws.releases
            currentIndex: ws.relIdx
            boundsBehavior: Flickable.StopAtBounds
            onCurrentIndexChanged: positionViewAtIndex(currentIndex, ListView.Contain)
            delegate: Rectangle {
                id: rr
                required property var modelData
                required property int index
                readonly property bool foc: ws.area === "releases" && ws.relIdx === index
                width: relView.width
                height: 68
                radius: 12
                color: foc ? Qt.rgba(1, 1, 1, 0.09) : Qt.rgba(1, 1, 1, 0.03)
                border.width: foc ? 2 : 1
                border.color: foc ? Theme.accent : Theme.border
                Column {
                    anchors.left: parent.left; anchors.leftMargin: 16
                    anchors.right: dl.left; anchors.rightMargin: 12
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 3
                    Text {
                        width: parent.width
                        text: (rr.modelData.quality || "?")
                              + ((rr.modelData.studios || []).length > 0 ? " · " + rr.modelData.studios.slice(0, 3).join(", ") : "")
                              + " · " + ws.gb(rr.modelData.sizeBytes)
                              + (rr.modelData.seeders > 0 ? " · сидов: " + rr.modelData.seeders : "")
                        color: Theme.text1; font.family: Theme.font; font.weight: 700; font.pixelSize: 17
                        elide: Text.ElideRight
                    }
                    Text {
                        width: parent.width
                        text: rr.modelData.title || ""
                        color: Theme.text3; font.family: Theme.font; font.weight: 500; font.pixelSize: 14
                        elide: Text.ElideRight
                    }
                }
                Row {
                    id: dl
                    anchors.right: parent.right; anchors.rightMargin: 16
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 8
                    opacity: rr.foc ? 1 : 0.55
                    Glyph { name: "download"; size: 20; color: rr.foc ? Theme.accent : Theme.text3; anchors.verticalCenter: parent.verticalCenter }
                    Text { text: "На HDD"; color: rr.foc ? Theme.accent : Theme.text3; font.family: Theme.font; font.weight: 700; font.pixelSize: 15; anchors.verticalCenter: parent.verticalCenter }
                }
                MouseArea {
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onEntered: { ws.area = "releases"; ws.relIdx = rr.index }
                    onClicked: { ws.relIdx = rr.index; ws.pickRelease(rr.modelData) }
                }
            }
        }
    }

    // ---- toast ----
    Rectangle {
        visible: ws.toast !== ""
        z: 20
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom; anchors.bottomMargin: 36
        width: Math.min(parent.width - 160, toastText.implicitWidth + 48)
        height: toastText.implicitHeight + 28
        radius: 14
        color: Qt.rgba(0.086, 0.094, 0.125, 0.96)
        border.color: Qt.rgba(1, 1, 1, 0.14)
        Text {
            id: toastText
            anchors.centerIn: parent
            width: Math.min(implicitWidth, parent.parent.width - 208)
            text: ws.toast
            color: Theme.text1; font.family: Theme.font; font.weight: 600; font.pixelSize: 17
            wrapMode: Text.WordWrap
        }
    }
    Rectangle {
        anchors.fill: parent; z: 30; visible: ws.planOpen; color: Theme.bgBase
        MouseArea { anchors.fill: parent }
        Text { x:64; y:60; width:parent.width-128; text:"Состав загрузки · "+ws.gb(ws.sel.total)
            color:Theme.text1; font.family:Theme.font; font.pixelSize:36 }
        ListView {
            id:planList; x:64; y:125; width:parent.width-128; height:parent.height-240; clip:true; spacing:4
            model:ws.planOpen ? (ws.sel.plan || []) : []
            delegate: Rectangle {
                required property var modelData; required property int index
                width:planList.width; height:60; radius:10
                color:!ws.confirmFocused && ws.planIndex===index ? Theme.accent : Theme.bgBase
                Text { anchors.left:parent.left; anchors.leftMargin:14; anchors.verticalCenter:parent.verticalCenter
                    width:parent.width-175; elide:Text.ElideMiddle; color:Theme.text1; font.pixelSize:19
                    text:(modelData.episode ? "S"+modelData.season+" E"+modelData.episode+"   " : "")+modelData.path }
                Text { anchors.right:parent.right; anchors.rightMargin:12; anchors.verticalCenter:parent.verticalCenter
                    text:ws.gb(modelData.size); color:Theme.text1; font.pixelSize:18 }
                MouseArea { anchors.fill:parent; onClicked:{ws.planIndex=index; ws.confirmFocused=false} }
            }
        }
        Row { anchors.bottom:parent.bottom; anchors.bottomMargin:36; x:64; spacing:18
            Btn { text:"Скачать "+ws.gb(ws.sel.total); variant:"primary"; focused:ws.confirmFocused
                onClicked:Wanted.jobAction(ws.selId,"confirm",ws.planJobId) }
            Btn { text:"Назад"; onClicked:ws.goBack() }
        }
    }

}
