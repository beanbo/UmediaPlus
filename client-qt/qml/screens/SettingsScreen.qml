import QtQuick
import App

Item {
    id: st
    focus: true
    GatewaySetup { id: gatewaySetup }
    signal back()
    property var homeShelves: []
    property string deliveryText: ""
    Timer {
        interval: 2000; repeat: true; triggeredOnStart: true; running: st.visible
        onTriggered: st.deliveryText = ProgressStore.deliveryStatus(Settings.profileName)
    }
    signal toggleFullscreen()           // bubbles to Main.qml (the window owns the fullscreen state)
    property bool isFullscreen: false   // mirror of the window state, for the toggle's on/off

    readonly property var sourceOpts: Array.from(new Set(["Авто"].concat(Array.from(Catalog.sources()))))
    readonly property var dubOpts: Array.from(new Set([Settings.defaultDub].concat(Array.from(Settings.observedDubs),Array.from(Catalog.dubs()).map(function(d){return d.name})).filter(function(n){return !!n})))
    readonly property var qualOpts: ["Авто", "1080p", "720p", "480p"]
    function cycle(list, cur) { var i = list.indexOf(cur); return list[(i + 1) % list.length] }
    readonly property var navRows: [
        { key: "source", group: "playback", cells: 1 },
        { key: "dub", group: "playback", cells: 1 },
        { key: "quality", group: "playback", cells: 1 },
        { key: "autoNext", group: "playback", cells: 1 },
        { key: "intro", group: "playback", cells: 1 },
        { key: "vsr", group: "playback", cells: platformVsr ? 1 : 0 },
        { key: "level", group: "sound", cells: 1 },
        { key: "sync", group: "sound", cells: 2 },
        { key: "sound", group: "sound", cells: 1 },
        { key: "passthrough", group: "sound", cells: Updater.available ? 1 : 0 },
        { key: "gateway", group: "general", cells: 1 },
        { key: "ip", group: "general", cells: 1 },
        { key: "fullscreen", group: "general", cells: 1 },
        { key: "hideWatched", group: "general", cells: 1 },
        { key: "decode", group: "general", cells: 1 },
        { key: "diagnostic", group: "general", cells: 1 },
        { key: "largeText", group: "general", cells: 1 },
        { key: "reduceMotion", group: "general", cells: 1 },
        { key: "albumRadio", group: "general", cells: 1 },
        { key: "shelves", group: "general", cells: 1 },
        { key: "identity", group: "general", cells: 1 },
        { key: "micCheck", group: "general", cells: isAndroid ? 1 : 0 },
        { key: "rebuild", group: "side", cells: 1 },
        { key: "direct", group: "side", cells: 1 },
        { key: "update", group: "side", cells: Updater.available ? 1 : 0 },
        { key: "engine", group: "side", cells: isAndroid ? 1 : 0 },
        { key: "voice", group: "side", cells: isAndroid ? 1 : 0 },
        { key: "voices", group: "side", cells: 0 },
        { key: "restart", group: "side", cells: 1 },
        { key: "keys", group: "side", cells: isAndroid ? 1 : 0 }
    ]
    function focusSetting(key, col) {
        var index = navRows.findIndex(function (row) { return row.key === key })
        if (index >= 0 && navRows[index].cells > 0) dpad.set(index, col)
    }
    function isFoc(key) { return navRows[dpad.r] && navRows[dpad.r].key === key }
    readonly property bool isAndroid: Qt.platform.os === "android"

    function activate(key, c) {
        if (key === "source") Settings.defaultSource = cycle(sourceOpts, Settings.defaultSource)
        else if (key === "dub") Settings.defaultDub = cycle(dubOpts, Settings.defaultDub)
        else if (key === "quality") Settings.quality = cycle(qualOpts, Settings.quality)
        else if (key === "autoNext") Settings.autoNext = !Settings.autoNext
        else if (key === "intro") Settings.skipIntro = !Settings.skipIntro
        else if (key === "vsr") { if (platformVsr) Settings.videoEnhance = !Settings.videoEnhance }
        else if (key === "level") Settings.audioLevel = !Settings.audioLevel   // «Ровная громкость»
        else if (key === "sync") Settings.syncMs = Math.max(-1000, Math.min(1000, Settings.syncMs + (c === 0 ? -50 : 50)))
        else if (key === "sound") Settings.uiSound = !Settings.uiSound
        else if (key === "passthrough") { if (Updater.available) Settings.audioPassthrough = !Settings.audioPassthrough }   // Android only
        else if (key === "gateway") Settings.useGateway = !Settings.useGateway
        else if (key === "ip") gatewaySetup.open()
        else if (key === "fullscreen") st.toggleFullscreen()
        else if (key === "hideWatched") Settings.hideWatched = !Settings.hideWatched   // #41
        else if (key === "decode") Settings.hwDecode = !Settings.hwDecode         // Android video plane (default on)
        else if (key === "diagnostic") Settings.debugHud = !Settings.debugHud         // on-screen diagnostics
        else if (key === "rebuild") st.rebuildCatalog()    // "Обновить каталог" (side card)
        else if (key === "direct") st.cycleDirectMode()   // "Без шлюза" (side card)
        else if (key === "update") { if (Updater.available) Updater.update() }   // OTA — Android only
        else if (key === "engine") { if (st.isAndroid) st.cycleEngine() }         // player engine — Android only
        else if (key === "voice") { gatewaySetup.open() }   // voice commands («Трой, …»)
        else if (key === "voices") { if (st.isAndroid) Haiku.enrollToggle() }   // «Голоса»: record a voice on the PC (Трой Ear)
        else if (key === "restart") Updater.restart()                             // «Перезапустить приложение»
        else if (key === "shelves") { shelfEditor.active=true; shelfEditor.item.open(homeShelves) }
        else if (key === "micCheck") Haiku.startMicCheck()
        else if (key === "identity") { identityEditor.active=true; identityEditor.item.open() }
        else if (key === "largeText") Settings.largeText = !Settings.largeText
        else if (key === "reduceMotion") Settings.reduceMotion = !Settings.reduceMotion
        else if (key === "albumRadio") Settings.albumRadio = !Settings.albumRadio
        else if (key === "keys") { if (st.isAndroid) TvHome.openKeysSettings() }   // «Кнопки пульта»: the TV's accessibility settings
    }
    // The remote's keys service (UmpGuard / UmpKeys): asked when the screen shows and when the app comes back from the
    // TV's settings, where it is turned on.
    property bool keysOn: false
    function refreshKeys() { if (st.isAndroid) st.keysOn = TvHome.keysServiceOn() }
    onVisibleChanged: { if (visible) { refreshKeys(); Updater.refreshBuilds() } else Haiku.stopMicCheck() }
    Component.onCompleted: { refreshKeys(); if (visible) Updater.refreshBuilds() }
    Connections {
        target: Qt.application
        function onStateChanged() { if (Qt.application.state === Qt.ApplicationActive && st.visible) st.refreshKeys() }
    }
    // Авто → ExoPlayer → VLC → Авто. Takes effect from the next video: the engine is picked per play().
    function cycleEngine() {
        Settings.playerEngine = Settings.playerEngine === "auto" ? "exo"
                              : Settings.playerEngine === "exo" ? "vlc" : "auto"
    }
    function engineLabel(v) { return v === "exo" ? "ExoPlayer" : v === "vlc" ? "VLC" : "авто" }
    // авто → всегда → никогда → авто. Re-probes immediately so the change is visible now rather than
    // at the next 30 s tick — pressing a mode switch and seeing nothing happen reads as a broken button.
    function cycleDirectMode() {
        Settings.directMode = Settings.directMode === "auto" ? "on"
                            : Settings.directMode === "on" ? "off" : "auto"
        UmediaDirect.probe()
    }

    // Manual umedia re-crawl. The automatic one runs at most weekly now — it is the heaviest thing
    // the gateway does to that site, and hammering it is what got us rate-limited — so this button
    // is the way to get today's new arrivals without waiting.
    property bool rebuildRunning: false
    property string rebuildMsg: ""
    function rebuildCatalog() {
        if (UmediaDirect.active) { Catalog.reloadNow(); st.rebuildMsg = "Обновляем каталог Unet…"; return }
        if (st.rebuildRunning) return
        st.rebuildRunning = true
        st.rebuildMsg = "запускаю…"
        Catalog.requestCatalogRebuild()
    }
    Connections {
        target: Catalog
        function onCatalogRebuildChanged(running, message) {
            st.rebuildRunning = running
            st.rebuildMsg = message
        }
    }

    Dpad {
        id: dpad
        rowsFn: (function () { return st.navRows.map(function (row) { return row.cells }) })
        onActivated: (r, c) => st.activate(st.navRows[r].key, c)
        onBack: st.back()
        onRChanged: prefsFlick.scrollToRow(dpad.r)   // keep the focused row on-screen (IP row overflows)
    }
    Keys.onPressed: (e) => { if (dpad.handle(e.key)) e.accepted = true }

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
            MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: st.back() }
        }
        Text { text: "Настройки"; color: Theme.text1; font.family: Theme.font; font.weight: 800; font.pixelSize: 40; font.letterSpacing: -0.8; anchors.verticalCenter: parent.verticalCenter }
    }

    Row {
        x: 72; y: 140
        width: parent.width - 144
        spacing: 36

        // Side card. The profile block that used to live here (avatar, name, «Главный профиль»,
        // «Сменить профиль») is gone: it was a placeholder that showed one hard-coded identity and
        // led nowhere. Settings.profileName itself STAYS — it is part of every watch-progress key
        // (id, season, episode, dub, profile), so deleting the value would orphan the whole history.
        Rectangle {
            width: 360
            height: profileCol.implicitHeight + 64
            radius: 20
            color: Qt.rgba(1, 1, 1, 0.03); border.color: Qt.rgba(1, 1, 1, 0.07)
            Column {
                id: profileCol
                width: parent.width
                y: 32
                spacing: 0
                // Row 16 — the first of the rows in this card.
                Rectangle {
                    anchors.horizontalCenter: parent.horizontalCenter
                    height: 50; width: rbT.implicitWidth + 48; radius: 12
                    color: st.isFoc("rebuild") ? Theme.alpha(Theme.accent, 0.16) : Qt.rgba(1, 1, 1, 0.08)
                    border.color: st.isFoc("rebuild") ? Theme.accent : Qt.rgba(1, 1, 1, 0.12)
                    border.width: st.isFoc("rebuild") ? 2 : 1
                    Text {
                        id: rbT; anchors.centerIn: parent
                        text: st.rebuildRunning ? "Обновляю каталог…" : "Обновить каталог"
                        color: st.isFoc("rebuild") ? Theme.accent : Theme.text1
                        font.family: Theme.font; font.weight: 700; font.pixelSize: 16
                    }
                    MouseArea {
                        anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                        onEntered: st.focusSetting("rebuild", 0)
                        onClicked: { st.focusSetting("rebuild", 0); st.rebuildCatalog() }
                    }
                }
                Item { width: 1; height: 6 }
                Text {
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: 300; horizontalAlignment: Text.AlignHCenter; wrapMode: Text.WordWrap
                    text: st.rebuildMsg !== "" ? st.rebuildMsg
                                               : "Новинки сайта подтягиваются раз в неделю · здесь можно сразу, обход занимает несколько минут"
                    color: Theme.text3; font.family: Theme.font; font.weight: 500; font.pixelSize: 13
                }

                // Row 17 — APPENDED, and appended HERE rather than to the preferences list on the
                // left. Rows are addressed by index, and 16 already lives in this side card: a new
                // row in the left list would make Down walk list → side card → back to the list.
                // It also belongs here by subject — this and «Обновить каталог» are the two controls
                // about the gateway connection itself.
                Item { width: 1; height: 18 }
                Rectangle {
                    anchors.horizontalCenter: parent.horizontalCenter
                    height: 50; width: dmT.implicitWidth + 48; radius: 12
                    color: st.isFoc("direct") ? Theme.alpha(Theme.accent, 0.16) : Qt.rgba(1, 1, 1, 0.08)
                    border.color: st.isFoc("direct") ? Theme.accent : Qt.rgba(1, 1, 1, 0.12)
                    border.width: st.isFoc("direct") ? 2 : 1
                    Text {
                        id: dmT; anchors.centerIn: parent
                        text: "Без шлюза: " + (Settings.directMode === "on" ? "всегда"
                                             : Settings.directMode === "off" ? "никогда" : "авто")
                        color: st.isFoc("direct") ? Theme.accent : Theme.text1
                        font.family: Theme.font; font.weight: 700; font.pixelSize: 16
                    }
                    MouseArea {
                        anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                        onEntered: st.focusSetting("direct", 0)
                        onClicked: { st.focusSetting("direct", 0); st.cycleDirectMode() }
                    }
                }
                Item { width: 1; height: 6 }
                Text {
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: 300; horizontalAlignment: Text.AlignHCenter; wrapMode: Text.WordWrap
                    text: UmediaDirect.active
                          ? "Сейчас без шлюза: только «Продолжить» и воспроизведение напрямую из umedia"
                          : "Авто — сам включится, если шлюз не ответит за 5 секунд"
                    color: UmediaDirect.active ? "#ffd9a0" : Theme.text3
                    font.family: Theme.font; font.weight: 500; font.pixelSize: 13
                }

                // Row 18 — the app's own OTA update. The home screen shows its pill only when there
                // IS a newer build; here the row is unconditional, because Settings is where you come
                // to ask the question deliberately ("is there an update?") rather than to be told.
                // The label answers it without pressing anything: version on offer, or that this is
                // already the latest. Greyed out off-Android, where there is nothing to install —
                // same treatment as the RTX row, so the index is identical on every platform.
                Item { width: 1; height: 18 }
                Rectangle {
                    anchors.horizontalCenter: parent.horizontalCenter
                    height: 50; width: upT.implicitWidth + 48; radius: 12
                    opacity: Updater.available ? 1.0 : 0.4
                    color: st.isFoc("update") ? Theme.alpha(Theme.accent, 0.16) : Qt.rgba(1, 1, 1, 0.08)
                    border.color: st.isFoc("update") ? Theme.accent : Qt.rgba(1, 1, 1, 0.12)
                    border.width: st.isFoc("update") ? 2 : 1
                    Text {
                        id: upT; anchors.centerIn: parent
                        text: Updater.busy || Updater.status !== "" ? Updater.status
                            : Updater.updateAvailable ? "Обновить приложение" : "Проверить обновление"
                        color: st.isFoc("update") ? Theme.accent : Theme.text1
                        font.family: Theme.font; font.weight: 700; font.pixelSize: 16
                    }
                    MouseArea {
                        anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                        onEntered: st.focusSetting("update", 0)
                        onClicked: { st.focusSetting("update", 0); if (Updater.available) Updater.update() }
                    }
                }
                Item { width: 1; height: 6 }
                Text {
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: 300; horizontalAlignment: Text.AlignHCenter; wrapMode: Text.WordWrap
                    text: !Updater.available ? "Обновление по воздуху есть только на Android TV"
                        : Updater.updateAvailable ? ("Версия " + Updater.offeredVersion + " на шлюзе · сейчас " + Updater.currentVersion)
                        : ("Установлена версия " + Updater.currentVersion)
                    color: Updater.updateAvailable ? "#ffd9a0" : Theme.text3
                    font.family: Theme.font; font.weight: 500; font.pixelSize: 13
                }

                // Row 19 — the player engine (Android TV). APPENDED after 18, in this card, for the
                // reason spelled out at row 16: rows are addressed by index, and inserting it next to
                // «Аппаратное декодирование» in the list would renumber 14-17 in five places. Present
                // but greyed off Android (the desktop only has libVLC), so the index is the same on
                // every platform.
                Item { width: 1; height: 18 }
                Rectangle {
                    anchors.horizontalCenter: parent.horizontalCenter
                    height: 50; width: engT.implicitWidth + 48; radius: 12
                    opacity: st.isAndroid ? 1.0 : 0.4
                    color: st.isFoc("engine") ? Theme.alpha(Theme.accent, 0.16) : Qt.rgba(1, 1, 1, 0.08)
                    border.color: st.isFoc("engine") ? Theme.accent : Qt.rgba(1, 1, 1, 0.12)
                    border.width: st.isFoc("engine") ? 2 : 1
                    Text {
                        id: engT; anchors.centerIn: parent
                        text: "Движок плеера: " + st.engineLabel(Settings.playerEngine)
                        color: st.isFoc("engine") ? Theme.accent : Theme.text1
                        font.family: Theme.font; font.weight: 700; font.pixelSize: 16
                    }
                    MouseArea {
                        anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                        onEntered: st.focusSetting("engine", 0)
                        onClicked: { st.focusSetting("engine", 0); if (st.isAndroid) st.cycleEngine() }
                    }
                }
                Item { width: 1; height: 6 }
                Text {
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: 300; horizontalAlignment: Text.AlignHCenter; wrapMode: Text.WordWrap
                    text: !st.isAndroid ? "Только на Android TV — на компьютере всегда VLC"
                        : Settings.playerEngine === "vlc" ? "VLC для всех файлов, как раньше · со следующего видео"
                        : Settings.playerEngine === "exo" ? "ExoPlayer для всех файлов; не откроет — сам переключится на VLC · со следующего видео"
                        : (Settings.hwDecode ? "ExoPlayer на видеослое ТВ; не откроет файл — сам переключится на VLC"
                                             : "Сейчас VLC: ExoPlayer работает только с аппаратным декодированием")
                    color: Theme.text3
                    font.family: Theme.font; font.weight: 500; font.pixelSize: 13
                }
                // Row 20 — voice commands («Трой, …») through the TV's microphone (Haiku.h). APPENDED
                // after 18 for the same reason as 18 itself.
                Item { width: 1; height: 18 }
                Rectangle {
                    anchors.horizontalCenter: parent.horizontalCenter
                    height: 50; width: haikuT.implicitWidth + 48; radius: 12
                    opacity: st.isAndroid ? 1.0 : 0.4
                    color: st.isFoc("voice") ? Theme.alpha(Theme.accent, 0.16) : Qt.rgba(1, 1, 1, 0.08)
                    border.color: st.isFoc("voice") ? Theme.accent : Qt.rgba(1, 1, 1, 0.12)
                    border.width: st.isFoc("voice") ? 2 : 1
                    Text {
                        id: haikuT; anchors.centerIn: parent
                        text: "Домашний шлюз и Трой"
                        color: st.isFoc("voice") ? Theme.accent : Theme.text1
                        font.family: Theme.font; font.weight: 700; font.pixelSize: 16
                    }
                    MouseArea {
                        anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                        onEntered: st.focusSetting("voice", 0)
                        onClicked: { st.focusSetting("voice", 0); gatewaySetup.open() }
                    }
                }
                Item { width: 1; height: 6 }
                Text {
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: 300; horizontalAlignment: Text.AlignHCenter; wrapMode: Text.WordWrap
                    text: "Подключение ПК и разговор с помощником"
                    color: Theme.text3
                    font.family: Theme.font; font.weight: 500; font.pixelSize: 13
                }
                // Row 22 — the app started over in a fresh process (Updater.restart): the cure for a
                // long day that left it slow. APPENDED after 20 for the same reason as 18 itself; on
                // every platform (the desktop starts its own binary again).
                Item { width: 1; height: 18 }
                Rectangle {
                    anchors.horizontalCenter: parent.horizontalCenter
                    height: 50; width: rsT.implicitWidth + 48; radius: 12
                    color: st.isFoc("restart") ? Theme.alpha(Theme.accent, 0.16) : Qt.rgba(1, 1, 1, 0.08)
                    border.color: st.isFoc("restart") ? Theme.accent : Qt.rgba(1, 1, 1, 0.12)
                    border.width: st.isFoc("restart") ? 2 : 1
                    Text {
                        id: rsT; anchors.centerIn: parent
                        text: Updater.restarting ? "Перезапускаю…" : "Перезапустить приложение"
                        color: st.isFoc("restart") ? Theme.accent : Theme.text1
                        font.family: Theme.font; font.weight: 700; font.pixelSize: 16
                    }
                    MouseArea {
                        anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                        onEntered: st.focusSetting("restart", 0)
                        onClicked: { st.focusSetting("restart", 0); Updater.restart() }
                    }
                }
                Item { width: 1; height: 6 }
                Text {
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: 300; horizontalAlignment: Text.AlignHCenter; wrapMode: Text.WordWrap
                    text: "Если всё стало тормозить · закроется и откроется заново"
                    color: Theme.text3
                    font.family: Theme.font; font.weight: 500; font.pixelSize: 13
                }
                // Row 23 — «Кнопки пульта» (06.11.2026): «Домой» opens this app's Home, the voice key is Трой's
                // push-to-talk. Both need the keys service (UmpGuard) turned on once in the TV's accessibility
                // settings; OK opens them. APPENDED after 22 for the same reason as 18 itself.
                Item { width: 1; height: 18 }
                Rectangle {
                    anchors.horizontalCenter: parent.horizontalCenter
                    height: 50; width: keysT.implicitWidth + 48; radius: 12
                    opacity: st.isAndroid ? 1.0 : 0.4
                    color: st.isFoc("keys") ? Theme.alpha(Theme.accent, 0.16) : Qt.rgba(1, 1, 1, 0.08)
                    border.color: st.isFoc("keys") ? Theme.accent : Qt.rgba(1, 1, 1, 0.12)
                    border.width: st.isFoc("keys") ? 2 : 1
                    Text {
                        id: keysT; anchors.centerIn: parent
                        text: "Кнопки пульта: " + (st.keysOn ? "включены" : "выключены")
                        color: st.isFoc("keys") ? Theme.accent : Theme.text1
                        font.family: Theme.font; font.weight: 700; font.pixelSize: 16
                    }
                    MouseArea {
                        anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                        onEntered: st.focusSetting("keys", 0)
                        onClicked: { st.focusSetting("keys", 0); st.activate("keys", 0) }
                    }
                }
                Item { width: 1; height: 6 }
                Text {
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: 300; horizontalAlignment: Text.AlignHCenter; wrapMode: Text.WordWrap
                    text: !st.isAndroid ? "Только на Android TV"
                        : st.keysOn ? "«Домой» — главная Umedia+ (подержать — экран ТВ) · кнопка голоса: держите и говорите"
                        : "OK → «Umedia+: кнопки пульта» → Вкл. Тогда «Домой» откроет главную Umedia+"
                    color: Theme.text3
                    font.family: Theme.font; font.weight: 500; font.pixelSize: 13
                }
            }
        }

        // preferences — scrollable: the network/IP rows overflow the 1080 stage on small screens
        Flickable {
            id: prefsFlick
            width: parent.width - 360 - 36
            height: st.height - 200
            contentWidth: width
            contentHeight: prefsCol.height
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            Behavior on contentY { NumberAnimation { duration: Theme.motionMs(240); easing.type: Easing.OutCubic } }
            // Playback rows: the top. Sound rows (6-9): the sound card at the top of the view; the bottom
            // would leave its first rows above the view once «Ровная громкость» made it four rows tall.
            // Everything after: the bottom.
            function scrollToRow(r) {
                var bottom = Math.max(0, contentHeight - height)
                var row = st.navRows[r]
                contentY = !row || row.group === "playback" ? 0 : row.group === "sound" ? Math.min(bottom, soundSection.y) : bottom
            }
            Column {
            id: prefsCol
            width: prefsFlick.width
            spacing: 26
            Text {
                width: parent.width; wrapMode: Text.WrapAnywhere
                color: Theme.text2; font.family: Theme.font; font.pixelSize: Theme.readingSize(15)
                text: ["Эта сборка · " + Updater.buildLabel].concat(Array.from(Updater.deviceBuilds)).join("\n")
            }

            // --- Playback ---
            Column {
                width: parent.width; spacing: 14
                Text { text: "ВОСПРОИЗВЕДЕНИЕ"; color: Theme.text3; font.family: Theme.font; font.weight: 800; font.pixelSize: 16; font.letterSpacing: 1.3; leftPadding: 4 }
                Rectangle {
                    width: parent.width; height: pbCard.height; radius: 20; clip: true
                    color: Qt.rgba(1, 1, 1, 0.03); border.color: Qt.rgba(1, 1, 1, 0.07)
                    Column {
                        id: pbCard; width: parent.width
                        SettingRow {
                            icon: "plug"; label: "Источник по умолчанию"; sub: "Откуда брать видеопоток"; focused: st.isFoc("source")
                            control: CycleBox { value: Settings.defaultSource; onTapped: { st.focusSetting("source", 0); st.activate("source", 0) } }
                        }
                        SettingRow {
                            icon: "audioLines"; label: "Озвучка по умолчанию"; sub: "Аудиодорожка может быть из другого источника"; focused: st.isFoc("dub")
                            control: CycleBox { value: Settings.defaultDub; onTapped: { st.focusSetting("dub", 0); st.activate("dub", 0) } }
                        }
                        SettingRow {
                            icon: "gauge"; label: "Качество"; sub: "Максимальное разрешение видео"; focused: st.isFoc("quality")
                            control: CycleBox { value: Settings.quality; onTapped: { st.focusSetting("quality", 0); st.activate("quality", 0) } }
                        }
                        SettingRow {
                            icon: "skipForward"; label: "Авто-следующая серия"; sub: "Через 10 с после начала титров, иначе в конце серии"; focused: st.isFoc("autoNext")
                            control: Toggle { on: Settings.autoNext; onToggled: { st.focusSetting("autoNext", 0); Settings.autoNext = !Settings.autoNext } }
                        }
                        SettingRow {
                            icon: "skipForward"; label: "Пропуск заставок"; sub: "Автоматически пропускать интро"; focused: st.isFoc("intro")
                            control: Toggle { on: Settings.skipIntro; onToggled: { st.focusSetting("intro", 0); Settings.skipIntro = !Settings.skipIntro } }
                        }
                        SettingRow {
                            icon: "sparkles"; label: "Улучшение видео (NVIDIA RTX)"
                            sub: platformVsr ? ("RTX Video Super Resolution · " + platformGpuName)
                                             : "Требуется видеокарта NVIDIA RTX (только Windows)"
                            focused: st.isFoc("vsr"); last: true
                            enabled: platformVsr; opacity: platformVsr ? 1.0 : 0.4
                            control: Toggle {
                                on: Settings.videoEnhance && platformVsr
                                onToggled: { if (platformVsr) { st.focusSetting("vsr", 0); Settings.videoEnhance = !Settings.videoEnhance } }
                            }
                        }
                    }
                }
            }

            // --- Sound ---
            Column {
                id: soundSection
                width: parent.width; spacing: 14
                Text { text: "ЗВУК"; color: Theme.text3; font.family: Theme.font; font.weight: 800; font.pixelSize: 16; font.letterSpacing: 1.3; leftPadding: 4 }
                Rectangle {
                    width: parent.width; height: sndCard.height; radius: 20; clip: true
                    color: Qt.rgba(1, 1, 1, 0.03); border.color: Qt.rgba(1, 1, 1, 0.07)
                    Column {
                        id: sndCard; width: parent.width
                        // «Ровная громкость» (Settings.audioLevel, on by default). Row 6, the first of the
                        // sound card: INSERTED 06.11.2026, so every row from the old 6 up moved by one.
                        SettingRow {
                            icon: "volume"; label: "Ровная громкость"
                            sub: "Тихие сцены громче, взрывы тише, все фильмы на одном уровне"
                            focused: st.isFoc("level")
                            control: Toggle { on: Settings.audioLevel; onToggled: { st.focusSetting("level", 0); Settings.audioLevel = !Settings.audioLevel } }
                        }
                        SettingRow {
                            icon: "languages"; label: "Синхронизация по умолчанию"; sub: "Сдвиг аудиодорожки относительно видео"; focused: st.isFoc("sync")
                            control: Row {
                                spacing: 12
                                Rectangle {
                                    width: 42; height: 42; radius: 11
                                    color: st.isFoc("sync") && dpad.c === 0 ? Theme.alpha(Theme.accent, 0.18) : Qt.rgba(1, 1, 1, 0.08)
                                    border.color: st.isFoc("sync") && dpad.c === 0 ? Theme.accent : Qt.rgba(1, 1, 1, 0.12)
                                    Glyph { name: "minus"; size: 18; color: Theme.text1; anchors.centerIn: parent }
                                    MouseArea { anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onEntered: st.focusSetting("sync", 0); onClicked: { st.focusSetting("sync", 0); Settings.syncMs = Math.max(-1000, Settings.syncMs - 50) } }
                                }
                                Text { text: (Settings.syncMs > 0 ? "+" : "") + Settings.syncMs + " мс"; color: Theme.accent; font.family: Theme.font; font.weight: 700; font.pixelSize: 18; width: 92; horizontalAlignment: Text.AlignHCenter; anchors.verticalCenter: parent.verticalCenter }
                                Rectangle {
                                    width: 42; height: 42; radius: 11
                                    color: st.isFoc("sync") && dpad.c === 1 ? Theme.alpha(Theme.accent, 0.18) : Qt.rgba(1, 1, 1, 0.08)
                                    border.color: st.isFoc("sync") && dpad.c === 1 ? Theme.accent : Qt.rgba(1, 1, 1, 0.12)
                                    Glyph { name: "plus"; size: 18; color: Theme.text1; anchors.centerIn: parent }
                                    MouseArea { anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onEntered: st.focusSetting("sync", 1); onClicked: { st.focusSetting("sync", 1); Settings.syncMs = Math.min(1000, Settings.syncMs + 50) } }
                                }
                            }
                        }
                        SettingRow {
                            icon: "volume"; label: "Звук интерфейса"; sub: "Щелчки при навигации пультом"; focused: st.isFoc("sound"); last: false
                            control: Toggle { on: Settings.uiSound; onToggled: { st.focusSetting("sound", 0); Settings.uiSound = !Settings.uiSound } }
                        }
                        // Digital audio: hand AC3/DTS to the TV or receiver untouched instead of
                        // decoding and downmixing them to stereo here. Off by default and kept that
                        // way deliberately — a receiver that cannot decode the format answers with
                        // silence, not an error, and nothing on our side can tell the difference.
                        // Present but greyed off Android (like the RTX row), so the row indices this
                        // screen dispatches on are the same on every platform.
                        SettingRow {
                            icon: "audioLines"; label: "Цифровой звук (HDMI)"
                            sub: Updater.available
                                 ? "Отдавать AC3/DTS телевизору или ресиверу как есть, без сведения в стерео · применится при следующем запуске видео"
                                 : "Только на Android TV"
                            focused: st.isFoc("passthrough"); last: true
                            enabled: Updater.available; opacity: Updater.available ? 1.0 : 0.4
                            control: Toggle {
                                on: Settings.audioPassthrough && Updater.available
                                onToggled: { if (Updater.available) { st.focusSetting("passthrough", 0); Settings.audioPassthrough = !Settings.audioPassthrough } }
                            }
                        }
                    }
                }
            }

            // --- Network ---
            Column {
                width: parent.width; spacing: 14
                Text { text: "СЕТЬ"; color: Theme.text3; font.family: Theme.font; font.weight: 800; font.pixelSize: 16; font.letterSpacing: 1.3; leftPadding: 4 }
                Rectangle {
                    width: parent.width; height: netCard.height; radius: 20; clip: true
                    color: Qt.rgba(1, 1, 1, 0.03); border.color: Qt.rgba(1, 1, 1, 0.07)
                    Column {
                        id: netCard; width: parent.width
                        SettingRow {
                            icon: "cast"; label: "Использовать ПК-шлюз"; sub: "Включить возможности домашнего ПК"; focused: st.isFoc("gateway")
                            control: Toggle { on: Settings.useGateway; onToggled: { st.focusSetting("gateway", 0); Settings.useGateway = !Settings.useGateway } }
                        }
                        SettingRow {
                            icon: "cast"; label: "Адрес сервера обработки"; sub: "IP-адрес ПК для подкачки и обработки аудиодорожек"; focused: st.isFoc("ip"); last: true
                            control: Rectangle {
                                width: 240; height: 48; radius: 12
                                color: st.isFoc("ip") ? Theme.alpha(Theme.accent, 0.1) : Qt.rgba(1, 1, 1, 0.07)
                                border.color: st.isFoc("ip") ? Theme.accent : Qt.rgba(1, 1, 1, 0.12)
                                TextInput {
                                    id: ipInput; readOnly: true
                                    anchors.fill: parent; anchors.leftMargin: 16; anchors.rightMargin: 16
                                    verticalAlignment: TextInput.AlignVCenter
                                    text: Settings.serverIp
                                    color: st.isFoc("ip") ? Theme.accent : Theme.text1
                                    font.family: Theme.font; font.weight: 700; font.pixelSize: 18
                                    onEditingFinished: Settings.serverIp = text
                                    Keys.onReturnPressed: { Settings.serverIp = text; focus = false; st.forceActiveFocus() }
                                    Keys.onEscapePressed: { Settings.serverIp = text; focus = false; st.forceActiveFocus() }
                                    // TV remote: Back saves + leaves the field (no Escape key on a remote).
                                    Keys.onPressed: (e) => { if (e.key === Qt.Key_Back) { Settings.serverIp = text; focus = false; st.forceActiveFocus(); e.accepted = true } }
                                }
                                MouseArea { anchors.fill: parent; cursorShape: Qt.IBeamCursor; onClicked: { st.focusSetting("ip", 0); gatewaySetup.open() } }
                            }
                        }
                    }
                }
            }

            // --- Display ---
            Column {
                width: parent.width; spacing: 14
                Text { text: "ЭКРАН"; color: Theme.text3; font.family: Theme.font; font.weight: 800; font.pixelSize: 16; font.letterSpacing: 1.3; leftPadding: 4 }
                Rectangle {
                    width: parent.width; height: dispCard.height; radius: 20; clip: true
                    color: Qt.rgba(1, 1, 1, 0.03); border.color: Qt.rgba(1, 1, 1, 0.07)
                    Column {
                        id: dispCard; width: parent.width
                        SettingRow {
                            icon: "maximize"; label: "Полноэкранный режим"; sub: "Без рамки окна · переключение клавишей F11"; focused: st.isFoc("fullscreen"); last: false
                            control: Toggle { on: st.isFullscreen; onToggled: { st.focusSetting("fullscreen", 0); st.toggleFullscreen() } }
                        }
                        // #41: hide finished movies (the gateway filters them; applies on the next launch / catalog reload).
                        SettingRow {
                            icon: "check"; label: "Скрывать просмотренное"; sub: "Прятать досмотренные фильмы из каталога · применится при следующем запуске"; focused: st.isFoc("hideWatched"); last: false
                            control: Toggle { on: Settings.hideWatched; onToggled: { st.focusSetting("hideWatched", 0); Settings.hideWatched = !Settings.hideWatched } }
                        }
                        // Android hardware decoding = the TV video plane (the translucent window with the
                        // decoder's SurfaceView under it). ON by default on Android: it is the production
                        // path and the only output of the ExoPlayer engine (row 18). Turning it ON needs
                        // an app restart — the window's translucency is decided at startup (main.cpp).
                        SettingRow {
                            icon: "sparkles"; label: "Аппаратное декодирование"
                            sub: "Видео идёт на видеослой ТВ: работает его процессор улучшения, картинка в родном разрешении панели · включение применится после перезапуска приложения"
                            focused: st.isFoc("decode")
                            control: Toggle { on: Settings.hwDecode; onToggled: { st.focusSetting("decode", 0); Settings.hwDecode = !Settings.hwDecode } }
                        }
                        SettingRow {
                            icon: "settings"; label: "Отладочная информация"
                            sub: st.deliveryText
                            focused: st.isFoc("diagnostic"); last: false
                            control: Toggle { on: Settings.debugHud; onToggled: { st.focusSetting("diagnostic", 0); Settings.debugHud = !Settings.debugHud } }
                        }
                        Repeater {
                            model: [{ key: "largeText", label: "Крупный текст" },
                                    { key: "reduceMotion", label: "Меньше движения" },
                                    { key: "albumRadio", label: "Радио после альбома" }]
                            delegate: SettingRow {
                                id: option
                                required property var modelData
                                icon: "settings"; label: modelData.label; focused: st.isFoc(modelData.key)
                                control: Toggle {
                                    on: Settings[option.modelData.key]
                                    onToggled: { st.focusSetting(option.modelData.key, 0); st.activate(option.modelData.key, 0) }
                                }
                            }
                        }
                        Repeater {
                            model: [{key:"shelves",label:"Полки главной"}, {key:"identity",label:"Сопоставление сериалов IMDb"}]
                            delegate: SettingRow {
                                id: entry
                                required property var modelData
                                icon:"listPlus"; label:modelData.label; focused:st.isFoc(modelData.key)
                                control: Btn { text:"Открыть"; onClicked:{ st.focusSetting(entry.modelData.key,0); st.activate(entry.modelData.key,0) } }
                            }
                        }
                        SettingRow {
                            id: micCard; visible: st.isAndroid
                            icon: "mic"; label: "Проверка микрофона"
                            sub: (Haiku.micCheckActive ? "Скажите «Трой, проверка микрофона» · " : "") + Haiku.micCheckStatus
                            focused: st.isFoc("micCheck")
                            control: Btn {text:"Проверить"; onClicked:{st.focusSetting("micCheck",0);Haiku.startMicCheck()}}
                            Connections { target:Haiku
                                function onMicCheckChanged() {
                                    if (Haiku.micCheckActive && Haiku.micRecognized) Qt.callLater(function(){Haiku.observeMicCard(micCard)})
                                }
                            }
                        }
                    }
                }
            }
        }
        }
    }


    // cycle control
    component CycleBox: Item {
        property string value: ""
        signal tapped()
        implicitWidth: 170; implicitHeight: 46
        Rectangle {
            anchors.fill: parent; radius: 12
            color: Qt.rgba(1, 1, 1, 0.08); border.color: Qt.rgba(1, 1, 1, 0.12)
            Row {
                anchors.fill: parent; anchors.leftMargin: 18; anchors.rightMargin: 14
                Text { width: parent.width - 24; text: value; color: Theme.text1; font.family: Theme.font; font.weight: 700; font.pixelSize: 16; anchors.verticalCenter: parent.verticalCenter; elide: Text.ElideRight }
                Glyph { name: "chevronRight"; size: 18; color: Theme.text3; anchors.verticalCenter: parent.verticalCenter }
            }
        }
        MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: tapped() }
    }
    Loader { id:shelfEditor; anchors.fill:parent; z:600; active:false
        sourceComponent:ShelfSettings { onClosed:{shelfEditor.active=false;st.forceActiveFocus()} } }
    Loader { id:identityEditor; anchors.fill:parent; z:600; active:false
        sourceComponent:IdentityReview { onClosed:{identityEditor.active=false;st.forceActiveFocus()} } }
    function remoteKey(dir) {
        if (shelfEditor.item && shelfEditor.item.opened) { shelfEditor.item.remoteKey(dir); return }
        if (identityEditor.item && identityEditor.item.opened) { identityEditor.item.remoteKey(dir); return }
        const keys={left:Qt.Key_Left,right:Qt.Key_Right,up:Qt.Key_Up,down:Qt.Key_Down,ok:Qt.Key_Select,back:Qt.Key_Back}
        if (keys[dir] !== undefined) dpad.handle(keys[dir])
    }

}
