import QtQuick
import App

// «Трой, построй график …», «сделай PDF …», «покажи код …» — what the PC made (tools/troy_show: Claude
// API with web search and code execution), on the whole screen. Main.qml hands the remote action `show`
// to handle(arg):
//   {kind: "image"|"pages", urls: [...], title, caption, note, req} — pictures: a chart, a PDF's pages
//   {kind: "code"|"text", urls: [file], title, caption, note, req}  — a UTF-8 file: HTML (code
//                                                     highlighted on the PC) or Markdown (text)
//   caption — the main conclusion under the title (two lines), note — the data's source, small below
//   {kind: "busy", title, caption, req}  — the small «Строю график…» card while the PC works
//   {kind: "error", title, caption, req} — that card turns into the failure and goes away by itself
//   {kind: "close"}                      — closes the screen and the card
// urls: a relative one ("show/<job>/p1.png") is the gateway's folder, an absolute http(s) one as it is.
// Nothing secret travels here: the remote queue is open to the whole home network.
// Remote: ◀ ▶ pages (code/text: a screen back/forward), ▲ ▼ scroll, OK — whole page ⇄ page width
// (code/text: bigger letters), Back — close. A film playing underneath is paused and resumed on close.
// OK enlarges only a picture narrower than the screen: a spread of narrow PDF pages (tools/troy_show draws it the
// screen's width, 1:1) or a wide chart stays as it is, and the hint leaves OK out.
// Every request is answered to Home Assistant with a troy_show event {req, ok, phase: busy|shown|error}:
// script.troy_pokazat waits for "busy" to know the PC and the TV both took it.
Item {
    id: root

    property bool opened: false
    property var player: null        // Main.qml: the loaded player (video or music), or null
    property string hostScreen: ""   // Main.qml: win.screen — another screen opening closes this one

    property string kind: ""
    property string title: ""
    property string caption: ""
    property string note: ""         // where the data came from, small at the bottom
    property var urls: []
    property int page: 0
    property bool zoomed: false      // pages: fit the page width (scroll ▲▼); code/text: bigger letters
    property string doc: ""          // code/text: the fetched file
    property string docError: ""
    property bool pausedFilm: false
    property Item prevFocus: null

    readonly property bool isPictures: kind === "image" || kind === "pages"
    // fitting the width makes this picture at least a tenth bigger than fitting the whole of it
    readonly property bool canZoom: pic.aspect < 0.9 * flick.width / Math.max(1, flick.height)

    function absUrl(u) {
        u = String(u || "")
        if (u.indexOf("http://") === 0 || u.indexOf("https://") === 0) return u
        while (u.charAt(0) === "/") u = u.substring(1)
        return "http://" + Settings.serverIp + ":8770/" + u
    }

    function handle(a) {
        var k = String(a.kind || "")
        var req = String(a.req || "")
        if (k === "busy") {
            card.show("busy", String(a.title || "Строю…"), String(a.caption || ""), req)
            Haiku.fireEvent("troy_show", { req: req, ok: true, phase: "busy" })
        } else if (k === "error") {
            card.show("error", String(a.title || "Не получилось"), String(a.caption || ""), req)
            Haiku.fireEvent("troy_show", { req: req, ok: false, phase: "error",
                                           error: String(a.title || "") + ". " + String(a.caption || "") })
        } else if (k === "close") {
            card.hide()
            close(true)
        } else if (k === "image" || k === "pages" || k === "code" || k === "text") {
            var list = []
            var src = a.urls || (a.url ? [a.url] : [])
            for (var i = 0; i < src.length; i++) list.push(absUrl(src[i]))
            if (list.length === 0) {
                Haiku.fireEvent("troy_show", { req: req, ok: false, phase: "error", error: "no urls" })
                return
            }
            if (card.req === req || req === "") card.hide()
            open(k, String(a.title || ""), String(a.caption || ""), list, String(a.note || ""))
            Haiku.fireEvent("troy_show", { req: req, ok: true, phase: "shown", pages: list.length })
        } else {
            Haiku.fireEvent("troy_show", { req: req, ok: false, phase: "error", error: "unknown kind " + k })
        }
    }

    function handlePhotos(command) {
        const ticket = String(command.session || "")
        if (command.op === "close") {
            if (opened && kind === "photos" && photoGallery.ticket === ticket) {
                photoGallery.stop(false)
                close(true)
            }
            return
        }
        const port = Number(command.port)
        if (!/^[0-9a-f]{32}$/.test(ticket) || !Number.isInteger(port) || port < 1 || port > 65535) return
        if (opened && kind === "photos" && photoGallery.ticket === ticket) return
        card.hide()
        open("photos", "", "", [], "")
        photoGallery.start(ticket, port)
    }

    function open(k, t, c, list, n) {
        DebugRelay.mark("show open kind=" + k + " n=" + list.length)
        if (kind === "photos" && k !== "photos") photoGallery.stop(true)
        if (!opened) {
            prevFocus = Window.activeFocusItem
            // A film under the screen would play on unseen; music may go on.
            var p = root.player
            pausedFilm = false
            if (p && p.nowPlaying === true && p.isMusicPlayer !== true) {
                p.handleRemote("playpause", 0)
                pausedFilm = true
            }
        }
        kind = k; title = t; caption = c; urls = list; note = n || ""
        page = 0; zoomed = false; doc = ""; docError = ""
        flick.contentY = 0; docFlick.contentY = 0
        opened = true
        root.forceActiveFocus()
        awake.restart()
        if (k === "code" || k === "text") fetchDoc(list[0])
    }

    // restore: give the keys back to whatever had them (false when another screen is taking over).
    function close(restore) {
        if (!opened) return
        opened = false
        if (kind === "photos") photoGallery.stop(true)
        awake.stop()
        var p = root.player
        if (pausedFilm && p && p.nowPlaying !== true) p.handleRemote("playpause", 0)
        pausedFilm = false
        if (restore && prevFocus && prevFocus.visible) prevFocus.forceActiveFocus()
        prevFocus = null
    }

    onHostScreenChanged: close(false)

    function fetchDoc(u) {
        var x = new XMLHttpRequest()
        x.onreadystatechange = function () {
            if (x.readyState !== XMLHttpRequest.DONE) return
            if (x.status === 200) root.doc = x.responseText
            else root.docError = "Не загрузилось (" + x.status + ")"
        }
        x.open("GET", u)
        x.send()
    }

    function go(dp) {
        var n = urls.length
        if (!isPictures || n < 2) return false
        var np = Math.max(0, Math.min(n - 1, page + dp))
        if (np === page) return false
        page = np
        flick.contentY = 0
        return true
    }
    function scroll(f, dy) {
        var maxY = Math.max(0, f.contentHeight - f.height)
        f.contentY = Math.max(0, Math.min(maxY, f.contentY + dy))
    }

    // Keys from the remote queue (HA's or the phone's D-pad), same as the real remote.
    function remoteKey(k) {
        if (kind === "photos") photoGallery.remoteKey(k)
        else if (k === "back") close(true)
        else if (k === "ok") { if (!isPictures || canZoom) zoomed = !zoomed }
        else if (k === "left") { if (isPictures) go(-1); else scroll(docFlick, -docFlick.height * 0.9) }
        else if (k === "right") { if (isPictures) go(1); else scroll(docFlick, docFlick.height * 0.9) }
        else if (k === "up") { if (isPictures) scroll(flick, -flick.height * 0.4); else scroll(docFlick, -docFlick.height * 0.4) }
        else if (k === "down") { if (isPictures) scroll(flick, flick.height * 0.4); else scroll(docFlick, docFlick.height * 0.4) }
    }

    Keys.onPressed: (e) => {
        var map = {}
        map[Qt.Key_Left] = "left"; map[Qt.Key_Right] = "right"; map[Qt.Key_Up] = "up"; map[Qt.Key_Down] = "down"
        map[Qt.Key_Return] = "ok"; map[Qt.Key_Enter] = "ok"; map[Qt.Key_Select] = "ok"
        map[Qt.Key_Back] = "back"; map[Qt.Key_Escape] = "back"; map[Qt.Key_Backspace] = "back"
        map[Qt.Key_PageUp] = "left"; map[Qt.Key_PageDown] = "right"
        var k = map[e.key]
        if (k !== undefined) { remoteKey(k); e.accepted = true }
        else if (opened) e.accepted = true      // nothing else reaches the page underneath
    }

    // Reading a long PDF without touching the remote must not bring the screensaver up for a while.
    Timer {
        id: awake
        interval: 60000; repeat: true
        property int left: 15
        onTriggered: { if (--left <= 0) stop(); else Launcher.poke() }
        function restart() { left = 15; start() }
    }

    // ---- the screen --------------------------------------------------------------------------------
    PhotoGallery {
        id: photoGallery
        anchors.fill: parent
        visible: root.opened && root.kind === "photos"
        onDismissed: root.close(true)
    }

    Rectangle {
        anchors.fill: parent
        visible: root.opened && root.kind !== "photos"
        color: Theme.bgBase

        // header: the request's title, the main conclusion under it (two lines at most), page counter
        Item {
            id: head
            x: 80; y: 40
            width: parent.width - 160
            height: capText.visible ? capText.y + capText.height : titleText.height
            Rectangle {   // Трой's terracotta spark, small
                id: spark
                width: 18; height: 18; radius: 9
                color: "#d97757"
                anchors.verticalCenter: titleText.verticalCenter
            }
            Text {
                id: titleText
                x: 34
                width: parent.width - 34 - counter.width - 24
                text: root.title !== "" ? root.title : "Трой"
                color: Theme.text1; font.family: Theme.font; font.weight: 800; font.pixelSize: 40
                elide: Text.ElideRight
            }
            Text {
                id: capText
                x: 34; y: titleText.height + 4
                width: titleText.width
                text: root.caption
                visible: text !== ""
                color: Theme.text2; font.family: Theme.font; font.weight: 500; font.pixelSize: 26
                wrapMode: Text.Wrap; maximumLineCount: 2; elide: Text.ElideRight
            }
            Text {
                id: counter
                anchors.right: parent.right
                anchors.verticalCenter: titleText.verticalCenter
                visible: root.isPictures && root.urls.length > 1
                text: (root.page + 1) + " / " + root.urls.length
                color: Theme.text2; font.family: Theme.font; font.weight: 700; font.pixelSize: 32
            }
        }

        // pictures: a chart, the pages of a PDF
        Flickable {
            id: flick
            visible: root.isPictures
            x: 80; y: head.y + head.height + 20
            width: parent.width - 160
            height: parent.height - y - 76
            clip: true
            interactive: true
            pixelAligned: true      // scrolled by 0.4 of a screen, a page drawn 1:1 still lands on whole pixels
            contentWidth: width
            contentHeight: Math.max(height, pic.height)
            Behavior on contentY { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
            Image {
                id: pic
                source: root.isPictures && root.urls.length > 0 ? root.urls[root.page] : ""
                asynchronous: true
                cache: true
                smooth: true
                // A page shrunk to fit: without mipmaps the GPU reads 4 texels of every ~12 and the letters' thin
                // strokes break up (04.11.2026, the Bosch manual: a 2000-px page shown 585 px wide).
                mipmap: true
                // No PreserveAspectFit: the size below keeps the aspect already, and with it Image's implicit size
                // can follow its own width — a binding loop on the first spread (tv_debug.log 04.11.2026 18:38).
                readonly property real aspect: implicitHeight > 0 ? implicitWidth / implicitHeight : 16 / 9
                // whole page in view, or the page's width filling the screen (then ▲▼ scroll)
                width: root.zoomed && root.canZoom ? flick.width : Math.min(flick.width, flick.height * aspect)
                height: width / aspect
                // whole pixels: a picture the PC drew at the screen's size stays 1:1
                x: Math.round((flick.width - width) / 2)
                y: root.zoomed && root.canZoom ? 0 : Math.round(Math.max(0, (flick.height - height) / 2))
                onStatusChanged: if (status === Image.Error) DebugRelay.mark("show image error " + source)
            }
            // the next page warms the cache while this one is read
            Image {
                visible: false
                asynchronous: true
                cache: true
                source: root.isPictures && root.page + 1 < root.urls.length ? root.urls[root.page + 1] : ""
            }
        }
        Text {
            anchors.centerIn: flick
            visible: root.isPictures && pic.status !== Image.Ready
            text: pic.status === Image.Error ? "Картинка не загрузилась" : "Загружаю…"
            color: Theme.text3; font.family: Theme.font; font.pixelSize: 30
        }

        // code / text
        Flickable {
            id: docFlick
            visible: !root.isPictures
            x: 80; y: head.y + head.height + 20
            width: parent.width - 160
            height: parent.height - y - 76
            clip: true
            contentWidth: width
            contentHeight: docText.height + 40
            Behavior on contentY { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }
            Rectangle {
                width: parent.width; height: Math.max(docFlick.height, docText.height + 40)
                radius: 18
                color: root.kind === "code" ? "#0f111a" : "transparent"
                border.color: root.kind === "code" ? Theme.border : "transparent"
            }
            Text {
                id: docText
                x: 28; y: 20
                width: docFlick.width - 56
                text: root.doc
                textFormat: root.kind === "code" ? Text.RichText : Text.MarkdownText
                wrapMode: Text.Wrap
                color: Theme.text1
                font.family: root.kind === "code" ? mono.family : Theme.font
                font.pixelSize: root.kind === "code" ? (root.zoomed ? 34 : 26) : (root.zoomed ? 38 : 30)
                lineHeight: root.kind === "code" ? 1.15 : 1.25
            }
        }
        Text {
            anchors.centerIn: docFlick
            visible: !root.isPictures && root.doc === ""
            text: root.docError !== "" ? root.docError : "Загружаю…"
            color: Theme.text3; font.family: Theme.font; font.pixelSize: 30
        }

        // where the reader is in a long code/text
        Rectangle {
            visible: !root.isPictures && docFlick.contentHeight > docFlick.height
            x: docFlick.x + docFlick.width + 24; y: docFlick.y
            width: 6; height: docFlick.height; radius: 3
            color: Theme.surface2
            Rectangle {
                width: parent.width; radius: 3; color: Theme.text3
                height: Math.max(40, parent.height * docFlick.height / docFlick.contentHeight)
                y: (parent.height - height) * docFlick.contentY / Math.max(1, docFlick.contentHeight - docFlick.height)
            }
        }

        Text {
            x: 80
            anchors.bottom: parent.bottom; anchors.bottomMargin: 26
            width: parent.width - 160 - hints.width - 48
            text: root.note
            visible: text !== ""
            color: Theme.text3; font.family: Theme.font; font.weight: 500; font.pixelSize: 20
            elide: Text.ElideRight
        }
        Text {
            id: hints
            anchors.right: parent.right; anchors.rightMargin: 80
            anchors.bottom: parent.bottom; anchors.bottomMargin: 26
            text: root.isPictures
                  ? ((root.urls.length > 1 ? "◀ ▶  страницы     " : "")
                     + (root.canZoom ? "ОК  " + (root.zoomed ? "вся страница" : "крупнее") + "     " : "")
                     + (root.zoomed && root.canZoom ? "▲ ▼  прокрутка     " : "") + "Назад  закрыть")
                  : "▲ ▼  прокрутка     ◀ ▶  экран     ОК  " + (root.zoomed ? "мельче" : "крупнее") + "     Назад  закрыть"
            color: Theme.text4; font.family: Theme.font; font.weight: 600; font.pixelSize: 22
        }
    }

    // The first monospace face the TV has (Android: Droid Sans Mono), for code.
    QtObject {
        id: mono
        readonly property string family: {
            var have = Qt.fontFamilies()
            var want = ["Droid Sans Mono", "Roboto Mono", "Noto Sans Mono", "DejaVu Sans Mono", "Cutive Mono",
                        "Consolas", "Cascadia Mono", "Courier New", "monospace"]
            for (var i = 0; i < want.length; i++) if (have.indexOf(want[i]) >= 0) return want[i]
            return "monospace"
        }
    }

    // ---- «Строю график…» / «Не получилось» -----------------------------------------------------------
    Rectangle {
        id: card
        property string mode: ""        // busy | error
        property string req: ""
        property real since: 0
        property int elapsed: 0
        function show(m, t, c, r) {
            mode = m; cardTitle.text = t; cardCaption.text = c; req = r
            if (m === "busy") { since = Date.now(); elapsed = 0 }
            visible = true
            hideTimer.interval = m === "busy" ? 360000 : 10000   // a busy card nobody answered goes after 6 min
            hideTimer.restart()
            Launcher.poke()
        }
        function hide() { visible = false; mode = ""; req = ""; hideTimer.stop() }
        visible: false
        z: 5
        // top right: Трой's own card (UmpTroy, native, above Qt) sits at the bottom centre
        x: parent.width - width - 60; y: 60
        width: 640; height: cardCol.height + 44
        radius: 26
        color: Qt.rgba(0.07, 0.08, 0.11, 0.94)
        border.color: mode === "error" ? Theme.alpha(Theme.error, 0.6) : Theme.border2
        Timer { id: hideTimer; onTriggered: card.hide() }
        Timer {
            interval: 1000; repeat: true; running: card.visible && card.mode === "busy"
            onTriggered: card.elapsed = Math.round((Date.now() - card.since) / 1000)
        }
        // a terracotta arc turning while the PC works; a red mark on failure
        Item {
            id: ring
            x: 26; y: 26; width: 54; height: 54
            Canvas {
                anchors.fill: parent
                visible: card.mode === "busy"
                onPaint: {
                    var g = getContext("2d")
                    g.reset()
                    g.lineWidth = 6; g.lineCap = "round"
                    g.strokeStyle = "rgba(217,119,87,0.25)"
                    g.beginPath(); g.arc(27, 27, 22, 0, 2 * Math.PI); g.stroke()
                    g.strokeStyle = "#d97757"
                    g.beginPath(); g.arc(27, 27, 22, -Math.PI / 2, Math.PI * 0.35); g.stroke()
                }
                RotationAnimator on rotation {
                    from: 0; to: 360; duration: 1100; loops: Animation.Infinite
                    running: card.visible && card.mode === "busy"
                }
            }
            Rectangle {
                anchors.fill: parent; radius: 27
                visible: card.mode === "error"
                color: Theme.alpha(Theme.error, 0.18)
                Text { anchors.centerIn: parent; text: "!"; color: Theme.error; font.family: Theme.font; font.weight: 800; font.pixelSize: 34 }
            }
        }
        Column {
            id: cardCol
            x: ring.x + ring.width + 22; y: 22
            width: card.width - x - 26
            spacing: 6
            Row {
                spacing: 14
                Text {
                    id: cardTitle
                    color: Theme.text1; font.family: Theme.font; font.weight: 800; font.pixelSize: 30
                }
                Text {
                    anchors.baseline: cardTitle.baseline
                    visible: card.mode === "busy" && card.elapsed >= 3
                    text: Math.floor(card.elapsed / 60) + ":" + ("0" + (card.elapsed % 60)).slice(-2)
                    color: Theme.text3; font.family: Theme.font; font.weight: 600; font.pixelSize: 24
                }
            }
            Text {
                id: cardCaption
                width: parent.width
                visible: text !== ""
                color: Theme.text2; font.family: Theme.font; font.weight: 500; font.pixelSize: 23
                wrapMode: Text.Wrap; maximumLineCount: 3; elide: Text.ElideRight
            }
        }
    }
}
