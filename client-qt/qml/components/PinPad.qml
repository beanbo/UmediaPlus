import QtQuick
import App

// The grown-ups' PIN panel of kids mode (docs/27-kids-mode.md). The Станция's remote has no digit
// keys, so the digits are on the screen and the D-pad picks them; a remote or keyboard that has
// digits types them straight in. Four digits submit by themselves.
//   mode "exit"  — leave kids mode: KidsMode.tryExit (the gateway checks the PIN, locks it after three
//                  wrong ones);
//   mode "setup" — the first time: choose a PIN, repeat it, KidsMode.setup creates the kids profile
//                  and enters the mode; the people Трой Ear knows now may leave it by voice;
//   mode "extend" — 15 minutes more for today;
//   mode "nobreak" — end the break after a row of episodes now (KidsMode.verifyPin, then endBreak);
//   mode "media" — a YouTube channel or a song playlist for the child, or away from them (stage 6,
//                  KidsMode.setMedia): open("media", {kind: "channel"|"song", on, item, name});
//   mode "check" — the PIN alone, checked by the gateway (KidsMode.verifyPin) → accepted(pin): «Что можно детям» and
//                  the kids settings keep it while they are open; open("check", {title, text}) says what for;
//   mode "newpin" — a new PIN, typed twice, saved with the current one: open("newpin", {pin}) → accepted(newPin);
//   mode "decide" — one title for the child or away from them (the grown-ups' title page, KidsMode.decide):
//                  open("decide", {id, decision: "allow"|"deny", name}).
// Not a focus owner: the screen that hosts it forwards its keys (handleKey) while it is open, so no
// screen's focus binding has to know about it.
Item {
    id: pad
    property bool opened: false
    property string mode: "exit"
    property string digits: ""
    property string first: ""          // setup: the PIN typed the first time
    property string msg: ""
    property int waitSec: 0
    property int fi: 4                 // focused key: 0..11 over keys[], starts on «5»
    readonly property var keys: ["1", "2", "3", "4", "5", "6", "7", "8", "9", "del", "0", "ok"]
    signal closed()
    signal accepted(string pin)        // mode "check": the gateway took this PIN; "newpin": the new one is saved

    visible: opened
    z: 500

    // The voices Трой Ear knows right now (persons; never his own), as the set-up lists them.
    property var voices: []
    readonly property string voiceNames: {
        var n = []
        for (var i = 0; i < voices.length; i++) n.push(voices[i].name)
        return n.join(", ")
    }

    // mode "media": what is being allowed or taken away — {kind, on, item, name}; "check": {title, text};
    // "newpin": {pin} — the current one; "decide": {id, decision, name}.
    property var media: ({})
    function open(m, what) {
        mode = m; digits = ""; first = ""; msg = ""; waitSec = 0; fi = 4
        voices = Haiku.knownVoices()
        media = what || ({})
        opened = true
    }
    function close() { opened = false; closed() }

    function press(k) {
        if (KidsMode.busy || waitSec > 0) return
        if (k === "del") { digits = digits.slice(0, -1); return }
        if (k === "ok") { if (digits.length === 4) submit(); return }
        if (digits.length >= 4) return
        digits += k
        msg = ""
        if (digits.length === 4) submitLater.restart()   // let the fourth dot show first
    }
    function submit() {
        if (digits.length !== 4) return
        if (mode === "exit") { KidsMode.tryExit(digits); return }
        if (mode === "extend") { KidsMode.extend(digits, 15); return }
        if (mode === "finishEpisode") { KidsMode.setEpisodeRule(media.id,media.s,media.e,"finish",digits,media.session); return }
        if (mode === "media") { KidsMode.setMedia(media.kind, media.on === true, media.item, digits); return }
        if (mode === "decide") { KidsMode.decide(String(media.id), String(media.decision), digits); return }
        if (mode === "nobreak") { KidsMode.endBreak(digits); return }
        if (mode === "check") { KidsMode.verifyPin(digits); return }
        if (first === "") { first = digits; digits = ""; return }
        if (first !== digits) { msg = "PIN не совпал, ещё раз"; first = ""; digits = ""; return }
        if (mode === "newpin") { KidsMode.saveSettings(String(media.pin || ""), { pin: digits }); return }
        KidsMode.setup(digits, voices)
    }
    Timer { id: submitLater; interval: 180; onTriggered: pad.submit() }
    Timer {
        id: countdown
        interval: 1000; repeat: true; running: pad.waitSec > 0 && pad.opened
        onTriggered: { pad.waitSec--; if (pad.waitSec <= 0) pad.msg = "" }
    }

    Connections {
        target: KidsMode
        function onExitRefused(reason, waitSec) {
            if (!pad.opened) return
            pad.digits = ""; pad.msg = reason; pad.waitSec = waitSec
        }
        function onExited() { if (pad.opened) pad.close() }
        function onSetupDone(ok, error) {
            if (!pad.opened) return
            if (ok) pad.close()
            else { pad.msg = error; pad.first = ""; pad.digits = "" }
        }
        function onEpisodeRuleDone(ok,reason) {
            if (!pad.opened || pad.mode!=="finishEpisode") return
            if (ok) { pad.accepted(""); pad.close() } else { pad.digits="";pad.msg=reason }
        }
        function onExtendDone(ok, reason, waitSec) {
            if (!pad.opened || pad.mode !== "extend") return
            if (ok) pad.close()
            else { pad.digits = ""; pad.msg = reason; pad.waitSec = waitSec }
        }
        function onBreakEnded(ok, reason, waitSec) {
            if (!pad.opened || pad.mode !== "nobreak") return
            if (ok) pad.close()
            else { pad.digits = ""; pad.msg = reason; pad.waitSec = waitSec }
        }
        function onPinVerified(ok, reason, waitSec) {
            if (!pad.opened || pad.mode !== "check") return
            if (ok) {
                var p = pad.digits
                pad.accepted(p)
                pad.close()
            }
            else { pad.digits = ""; pad.msg = reason; pad.waitSec = waitSec }
        }
        function onDecided(id, ok, verdict, reason, waitSec) {
            if (!pad.opened || pad.mode !== "decide" || id !== String(pad.media.id)) return
            if (ok) pad.close()
            else { pad.digits = ""; pad.msg = reason; pad.waitSec = waitSec }
        }
        function onSettingsSaved(ok, change, reason, waitSec) {
            if (!pad.opened || pad.mode !== "newpin" || change.pin === undefined) return
            if (ok) { pad.accepted(String(change.pin)); pad.close() }
            else { pad.first = ""; pad.digits = ""; pad.msg = reason; pad.waitSec = waitSec }
        }
        function onMediaDone(ok, reason, waitSec) {
            if (!pad.opened || pad.mode !== "media") return
            if (ok) pad.close()
            else { pad.digits = ""; pad.msg = reason; pad.waitSec = waitSec }
        }
    }

    // Returns true when the key was this panel's.
    function handleKey(e) {
        if (!opened) return false
        var k = e.key
        if (k >= Qt.Key_0 && k <= Qt.Key_9) { press(String(k - Qt.Key_0)); return true }
        if (k === Qt.Key_Escape || k === Qt.Key_Back) { close(); return true }
        if (k === Qt.Key_Backspace || k === Qt.Key_Delete) { press("del"); return true }
        var r = Math.floor(fi / 3), c = fi % 3
        if (k === Qt.Key_Left) c = Math.max(0, c - 1)
        else if (k === Qt.Key_Right) c = Math.min(2, c + 1)
        else if (k === Qt.Key_Up) r = Math.max(0, r - 1)
        else if (k === Qt.Key_Down) r = Math.min(3, r + 1)
        else if (k === Qt.Key_Return || k === Qt.Key_Enter || k === Qt.Key_Select) { press(keys[fi]); return true }
        else return true                    // everything else is swallowed while the panel is up
        fi = r * 3 + c
        return true
    }

    // The screen behind, dimmed.
    Rectangle { anchors.fill: parent; color: Qt.rgba(0.03, 0.035, 0.08, 0.78) }
    MouseArea { anchors.fill: parent }    // clicks do not fall through to the shelves

    Rectangle {
        id: panel
        width: 600
        height: col.implicitHeight + 76
        anchors.horizontalCenter: parent.horizontalCenter
        y: 90
        radius: 30
        color: Theme.bgRaised
        border.color: Qt.rgba(1, 1, 1, 0.10)

        Column {
            id: col
            anchors.horizontalCenter: parent.horizontalCenter
            y: 38
            spacing: 0

            Rectangle {
                width: 72; height: 72; radius: 36
                anchors.horizontalCenter: parent.horizontalCenter
                color: Theme.accentDim
                Glyph { name: "lock"; size: 34; color: Theme.accent; anchors.centerIn: parent }
            }
            Item { width: 1; height: 18 }
            Text {
                anchors.horizontalCenter: parent.horizontalCenter
                text: pad.mode === "exit" ? "Для взрослых" : pad.mode === "extend" ? "Ещё 15 минут"
                      : pad.mode === "nobreak" ? "Без перерыва"
                      : pad.mode === "media" ? (pad.media.on === true ? "Разрешить детям" : "Убрать у детей")
                      : pad.mode === "decide" ? (pad.media.decision === "allow" ? "Разрешить детям" : "Скрыть от детей")
                      : pad.mode === "check" ? String(pad.media.title || "Что можно детям")
                      : pad.mode === "newpin" ? (pad.first === "" ? "Новый PIN" : "Повторите PIN")
                      : (pad.first === "" ? "PIN для выхода" : "Повторите PIN")
                color: Theme.text1
                font.family: Theme.font; font.pixelSize: 36; font.weight: 800
            }
            Item { width: 1; height: 8 }
            Text {
                width: 500
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.WordWrap
                text: pad.mode === "finishEpisode" ? "Введите PIN, чтобы досмотреть только эту серию"
                      : pad.mode === "exit" ? "Введите PIN, чтобы выйти из детского режима"
                      : pad.mode === "extend" ? "Введите PIN, и мультики продлятся на 15 минут сегодня"
                      : pad.mode === "nobreak" ? "Введите PIN, и мультики можно смотреть дальше без перерыва"
                      : pad.mode === "decide"
                        ? (pad.media.decision === "allow" ? "«" + pad.media.name + "» появится в детском режиме."
                                                          : "«" + pad.media.name + "» пропадёт из детского режима.")
                      : pad.mode === "check" ? String(pad.media.text || "Введите PIN детского режима, чтобы решать, что видят дети.")
                      : pad.mode === "newpin" ? "Его спросят, когда кто-то захочет выйти из детского режима."
                      : pad.mode === "media"
                        ? (pad.media.kind === "channel"
                           ? (pad.media.on === true ? "Новые видео канала «" + pad.media.name + "» появятся на детском экране. Без рекомендаций и комментариев."
                                                    : "Канал «" + pad.media.name + "» пропадёт с детского экрана.")
                           : (pad.media.on === true ? "«" + pad.media.name + "» появится в детских «Песенках»."
                                                    : "«" + pad.media.name + "» пропадёт из детских «Песенок»."))
                      : "Его спросят, когда кто-то захочет выйти из детского режима. Войти можно без PIN."
                        + (pad.voiceNames !== "" ? " Голосом выключать сможет: " + pad.voiceNames + "." : "")
                color: Theme.text3
                font.family: Theme.font; font.pixelSize: 18; font.weight: 500
            }
            Item { width: 1; height: 26 }
            Row {
                anchors.horizontalCenter: parent.horizontalCenter
                spacing: 20
                Repeater {
                    model: 4
                    delegate: Rectangle {
                        required property int index
                        width: 22; height: 22; radius: 11
                        color: index < pad.digits.length ? Theme.text1 : "transparent"
                        border.color: index < pad.digits.length ? Theme.text1 : Qt.rgba(1, 1, 1, 0.45)
                        border.width: 3
                    }
                }
            }
            Item { width: 1; height: 16 }
            Item {   // a fixed line, so the keys do not jump when a message appears
                width: 500; height: 30
                Text {
                    anchors.centerIn: parent
                    text: KidsMode.busy ? "Проверяю…"
                          : pad.msg !== "" ? pad.msg + (pad.waitSec > 0 ? " · подождите " + pad.waitSec + " с" : "")
                          : ""
                    color: pad.msg !== "" ? Theme.error : Theme.text3
                    font.family: Theme.font; font.pixelSize: 19; font.weight: 700
                }
            }
            Item { width: 1; height: 12 }
            Grid {
                anchors.horizontalCenter: parent.horizontalCenter
                columns: 3
                spacing: 14
                Repeater {
                    model: pad.keys
                    delegate: Rectangle {
                        id: key
                        required property int index
                        required property string modelData
                        readonly property bool foc: pad.fi === index
                        readonly property bool isOk: modelData === "ok"
                        width: 152; height: 84; radius: 20
                        color: isOk ? (pad.digits.length === 4 ? Theme.accent : Theme.accentDim)
                                    : foc ? Qt.rgba(1, 1, 1, 0.16) : Qt.rgba(1, 1, 1, 0.06)
                        scale: foc ? 1.06 : 1.0
                        Behavior on scale { NumberAnimation { duration: 140 } }
                        FocusRing { anchors.fill: parent; on: key.foc; radius: 20 }
                        Text {
                            visible: key.modelData !== "del" && !key.isOk
                            anchors.centerIn: parent
                            text: key.modelData
                            color: Theme.text1
                            font.family: Theme.font; font.pixelSize: 34; font.weight: 700
                        }
                        Glyph { visible: key.modelData === "del"; name: "delete"; size: 32; color: Theme.text2; anchors.centerIn: parent }
                        Glyph { visible: key.isOk; name: "check"; size: 34; stroke: 3
                                color: pad.digits.length === 4 ? Theme.accentInk : Theme.accent; anchors.centerIn: parent }
                        MouseArea {
                            anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                            onEntered: pad.fi = key.index
                            onClicked: pad.press(key.modelData)
                        }
                    }
                }
            }
        }
    }
    Text {
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.top: panel.bottom; anchors.topMargin: 28
        text: pad.mode === "setup" ? "«Назад» — не включать детский режим"
              : pad.mode === "exit" && KidsMode.voiceAdults.length > 0
                ? "Или скажите: «Трой, выключи детский режим» — если Трой узнает ваш голос · «Назад» — вернуться"
                : "«Назад» — вернуться"
        color: Theme.text3
        font.family: Theme.font; font.pixelSize: 18; font.weight: 500
    }
}
