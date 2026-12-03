import QtQuick
import App

Rectangle {
    id: gallery
    color: "#101216"

    signal dismissed()
    property string ticket: ""
    property string baseUrl: ""
    property var view: null
    property var inFlight: null
    property string queuedKey: ""
    property string backLevel: ""
    property string viewJson: ""
    property string errorText: ""
    property var items: []
    property string cardSignature: ""
    property var lastGrid: null
    property var lastPicker: null
    readonly property bool inAlbum: !!view && view.mode === "album"
    readonly property bool inPicker: !!view && view.mode === "albums"
    readonly property bool showingPhoto: !!view && !!view.photo

    function start(session, port) {
        stop(true)
        ticket = session
        baseUrl = "http://" + Settings.serverIp + ":" + port + "/troy/photos/" + session + "/"
        request("state")
    }

    function stop(notify) {
        const base = baseUrl
        baseUrl = ""; ticket = ""; queuedKey = ""; backLevel = ""; view = null; viewJson = ""; items = []; cardSignature = ""; lastGrid = null; lastPicker = null; errorText = ""
        requestDeadline.stop()
        if (inFlight) {
            const old = inFlight
            inFlight = null
            old.abort()
        }
        if (notify && base !== "") {
            const close = new XMLHttpRequest()
            close.open("POST", base + "close")
            close.setRequestHeader("X-Troy-Photos", "1")
            close.send()
        }
    }

    function request(action) {
        if (baseUrl === "" || inFlight) return
        if (action==="state" && backLevel) action="back-"+backLevel
        const x = new XMLHttpRequest()
        inFlight = x
        x.open(action === "state" ? "GET" : "POST", baseUrl + action)
        if (action !== "state") x.setRequestHeader("X-Troy-Photos", "1")
        x.onreadystatechange = function () {
            if (x.readyState !== XMLHttpRequest.DONE || inFlight !== x) return
            inFlight = null
            requestDeadline.stop()
            if (x.status === 404) {
                stop(false)
                dismissed()
                return
            }
            if (x.status === 200) {
                try {
                    const result = JSON.parse(x.responseText)
                    if (result.closed) {
                        stop(false)
                        dismissed()
                        return
                    }
                    if (action==="back-"+backLevel) backLevel=""
                    if (x.responseText !== viewJson) adopt(result)
                    errorText = ""
                } catch (_) {
                    errorText = "Не удалось открыть фотографии"
                }
            } else {
                errorText = "Не удалось загрузить фотографии"
            }
            const next = queuedKey
            queuedKey = ""
            if (next !== "") remoteKey(next)
        }
        x.send()
        requestDeadline.restart()
    }

    function adopt(result) {
        const cards = result.photo ? [] : (result.items || [])
        const signature = JSON.stringify(cards)
        if (signature !== cardSignature) { cardSignature = signature; items = cards }
        viewJson = JSON.stringify(result)
        view = result
        if (!result.photo) {
            lastGrid = result
            if (result.mode === "albums") lastPicker = result
        }
    }

    function backLocal() {
        const wasPhoto = showingPhoto
        const wasAlbum = inAlbum
        const pending = inFlight
        inFlight = null
        queuedKey = ""
        requestDeadline.stop()
        if (pending) pending.abort()
        if (!view || (!wasPhoto && !wasAlbum)) { dismissed(); return }
        const target = wasPhoto ? "grid" : "albums"
        const cached = wasPhoto ? lastGrid : lastPicker
        adopt(cached || {mode:wasPhoto ? view.mode : "albums",title:wasPhoto ? view.title : "Альбомы",
                         items:[],index:0,start:0,photo:""})
        errorText = ""
        backLevel=target
        request("back-" + target)
    }

    function remoteKey(key) {
        if (baseUrl === "") return
        if (key === "back") { backLocal(); return }
        if (["left", "right", "up", "down", "ok", "back"].indexOf(key) === -1) return
        if (inFlight) {
            if (queuedKey !== "back") queuedKey = key
        } else {
            request(key)
        }
    }

    Timer {
        interval: 10000
        repeat: true
        running: gallery.visible && gallery.ticket !== "" && Qt.application.state === Qt.ApplicationActive
        onTriggered: gallery.request("state")
    }
    Timer {
        id: requestDeadline
        interval: 18000
        onTriggered: {
            if (!gallery.inFlight) return
            const old = gallery.inFlight
            gallery.inFlight = null
            old.abort()
            gallery.queuedKey = ""
            gallery.errorText = "Сервер фотографий не ответил"
        }
    }

    Item {
        anchors.fill: parent
        visible: !gallery.showingPhoto
        Text {
            x: 72; y: 48
            width: parent.width - 144
            text: gallery.view ? gallery.view.title : "Google Фото"
            color: Theme.text1; font.family: Theme.font; font.pixelSize: 54; font.weight: Font.DemiBold
            elide: Text.ElideRight
        }
        Rectangle {
            readonly property bool selected: gallery.inAlbum && gallery.view.index === -1
            visible: gallery.inAlbum
            x: 72; y: 137
            width: 248; height: 57; radius: 10
            color: selected ? "#c4d8ff" : "#232a36"
            Text {
                anchors.centerIn: parent
                text: "‹  К альбомам"
                color: parent.selected ? "#101216" : Theme.text1
                font.family: Theme.font; font.pixelSize: 28
            }
        }
        Grid {
            id: cells
            x: 72; y: gallery.inAlbum ? 222 : 165
            width: gallery.width - 144; height: gallery.height - y - 100
            columns: 4; spacing: 20
            Repeater {
                model: gallery.items
                delegate: Rectangle {
                    required property var modelData
                    required property int index
                    readonly property bool selected: gallery.view && gallery.view.start + index === gallery.view.index
                    width: (cells.width - 3 * cells.spacing) / 4
                    height: (cells.height - cells.spacing) / 2
                    radius: 10
                    color: "#252d39"
                    Image {
                        x: 0; y: 0; width: parent.width; height: parent.height - (gallery.inPicker ? 55 : 0)
                        source: gallery.baseUrl && modelData ? gallery.baseUrl + modelData.id + (modelData.version ? "?v="+modelData.version : "") : ""
                        asynchronous: true; cache: false; smooth: true; mipmap: true
                        fillMode: Image.PreserveAspectCrop
                        clip: true
                    }
                    Text {
                        x: 16; width: parent.width - 32
                        anchors.bottom: parent.bottom; anchors.bottomMargin: 11
                        visible: gallery.inPicker
                        text: modelData.title || ""
                        color: Theme.text1; font.family: Theme.font; font.pixelSize: 29
                        elide: Text.ElideRight
                    }
                    Rectangle {
                        anchors.fill: parent
                        visible: parent.selected
                        color: "transparent"; border.color: "#c4d8ff"; border.width: 5
                        radius: 10
                    }
                }
            }
        }
        Text {
            x: 72; y: 395
            visible: gallery.items.length === 0 || gallery.errorText !== ""
            text: gallery.errorText || (gallery.view ? (gallery.inPicker ? "Альбомов пока нет" : "Нет фотографий") : "Загружаю…")
            color: Theme.text1; font.family: Theme.font; font.pixelSize: 36
        }
    }

    Image {
        id: full
        x: 14; y: 10
        width: gallery.width - 28; height: gallery.height - 71
        visible: gallery.showingPhoto
        source: visible && gallery.baseUrl ? gallery.baseUrl + gallery.view.photo + (gallery.view.photoVersion ? "?v="+gallery.view.photoVersion : "") : ""
        asynchronous: true
        cache: false
        smooth: true; mipmap: true
        fillMode: Image.PreserveAspectFit
        onStatusChanged: {
            if (status === Image.Ready)
                DebugRelay.mark("photos native image " + sourceSize.width + "x" + sourceSize.height)
        }
    }
    Text {
        anchors.centerIn: parent
        visible: gallery.showingPhoto && full.status !== Image.Ready
        text: full.status === Image.Error ? "Фотография не загрузилась" : "Загружаю фотографию…"
        color: Theme.text1; font.family: Theme.font; font.pixelSize: 36
    }
    Text {
        x: 72; anchors.bottom: parent.bottom; anchors.bottomMargin: 19
        text: gallery.showingPhoto ? "◀ ▶  фото     Назад  к списку снимков"
            : "Стрелки  выбрать     ОК  открыть     Назад  " + (gallery.inAlbum ? "к альбомам" : "выйти")
        color: Theme.text2; font.family: Theme.font; font.pixelSize: 27
    }
    Text {
        anchors.right: parent.right; anchors.rightMargin: 72
        anchors.bottom: parent.bottom; anchors.bottomMargin: 19
        visible: !!gallery.view && gallery.view.count > 0
        text: {
            if (!visible) return ""
            const page = gallery.showingPhoto ? gallery.view.index + 1 : Math.floor(gallery.view.start / 8) + 1
            const total = gallery.showingPhoto ? gallery.view.count : Math.ceil(gallery.view.count / 8)
            return page + (gallery.view.end ? " / " + total : "")
        }
        color: Theme.text2; font.family: Theme.font; font.pixelSize: 27
    }
}
