import QtQuick
import App

// «Попросить у взрослых» (docs/27-kids-mode.md, 2026-10-30): the grown-ups' answer to what the child asked Трой for,
// once, over the kids Home (KidsMode.answer → show; KidsMode.askShown on the way out). «Можно!» — the title's poster
// and «Смотреть», which opens the title and plays it. «Сегодня нет» / «Пока нельзя» — the fox and «Хорошо»: the
// poster of a title the child may not watch is not shown. Трой says it as well (Haiku.house): the child may not read.
Item {
    id: ka
    signal watch(string id)

    property var ask: ({})
    readonly property bool opened: ask.id !== undefined
    readonly property bool yes: (ask.state === "yes" || ask.state === "once")
    // «Можно»: the kids catalog has the title once it is fetched again (Catalog.reloadNow) — «Смотреть» waits for that.
    readonly property var title: Catalog.revision >= 0 && yes ? Catalog.title(String(ask.title)) : ({})
    readonly property bool ready: !yes || (title !== null && title !== undefined && title.id !== undefined)
    readonly property string poster: !yes ? "" : ready && title.poster ? String(title.poster) : String(ask.poster || "")
    readonly property var buttons: yes ? [{ n: ready ? "Смотреть" : "Загружаю…", g: "play" }, { n: "Потом", g: "" }]
                                       : [{ n: "Хорошо", g: "check" }]
    property int bi: 0

    visible: opened

    function show(a) {
        ask = a
        bi = 0
        if (yes) Catalog.reloadNow()
        Haiku.house({ say: spoken(a) })
    }
    function spoken(a) {
        var n = "«" + String(a.name || "") + "»"
        if (a.state === "once") return "Можно посмотреть один раз. Нажми ОК, когда будешь готов."
        if (a.state === "yes") return "Взрослые разрешили " + n + "! Нажми ОК — и смотрим."
        if (a.state === "later") return "Взрослые сказали, что " + n + " сегодня не смотрим. Спроси завтра!"
        return "Взрослые сказали, что " + n + " пока нельзя. Давай выберем другой мультик!"
    }
    function close() {
        if (!opened) return
        var id = String(ask.id)
        ask = ({})
        KidsMode.askShown(id)
    }
    function press(i) {
        if (yes && i === 0) {
            if (!ready) return
            var tid = String(ask.title)
            close()
            watch(tid)
        } else {
            close()
        }
    }
    function handleKey(k) {
        if (!opened) return false
        if (k === Qt.Key_Left) bi = 0
        else if (k === Qt.Key_Right) bi = buttons.length - 1
        else if (k === Qt.Key_Return || k === Qt.Key_Enter || k === Qt.Key_Select) press(bi)
        else if (k === Qt.Key_Escape || k === Qt.Key_Back || k === Qt.Key_Backspace) close()
        return true   // nothing under the card moves while it is up
    }

    readonly property color green: "#5ee0b5"
    readonly property color sun: "#ffd23f"

    Rectangle {
        anchors.fill: parent
        color: Qt.rgba(0.03, 0.035, 0.1, 0.84)
        MouseArea { anchors.fill: parent }
    }
    Rectangle {
        id: panel
        anchors.centerIn: parent
        width: 1240; height: 640; radius: 44
        color: "#1d2250"
        border.color: Qt.rgba(1, 1, 1, 0.12)

        // «Можно»: the poster with a green tick. Otherwise the fox.
        Rectangle {
            id: pic
            visible: ka.yes
            x: 80; anchors.verticalCenter: parent.verticalCenter
            width: 320; height: 480; radius: 26
            color: Qt.rgba(1, 1, 1, 0.06)
            clip: true
            Image {
                id: img
                anchors.fill: parent
                source: ka.poster
                fillMode: Image.PreserveAspectCrop
                asynchronous: true
            }
            Text {
                visible: img.status !== Image.Ready
                anchors.fill: parent; anchors.margins: 24
                horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter
                wrapMode: Text.WordWrap
                text: String(ka.ask.name || "")
                color: "#ffffff"; font.family: Theme.font; font.pixelSize: 34; font.weight: 800
            }
        }
        Rectangle {
            visible: ka.yes
            x: pic.x + pic.width - 70; y: pic.y - 34
            width: 104; height: 104; radius: 52
            color: ka.green
            border.color: "#1d2250"; border.width: 6
            Glyph { anchors.centerIn: parent; name: "check"; size: 54; stroke: 4; color: "#0d3a2c" }
        }
        KidsFox {
            visible: !ka.yes
            size: 300
            x: 90; anchors.verticalCenter: parent.verticalCenter
        }

        Column {
            x: 480
            width: panel.width - x - 80
            anchors.verticalCenter: parent.verticalCenter
            spacing: 16
            Text {
                text: ka.yes ? "Можно!" : ka.ask.state === "later" ? "Сегодня нет" : "Пока нельзя"
                color: ka.yes ? ka.green : ka.sun
                font.family: Theme.font; font.pixelSize: 96; font.weight: 800; font.letterSpacing: -1.5
            }
            Text {
                width: parent.width
                wrapMode: Text.WordWrap; maximumLineCount: 2; elide: Text.ElideRight
                text: "«" + String(ka.ask.name || "") + "»"
                color: "#ffffff"; font.family: Theme.font; font.pixelSize: 46; font.weight: 800
            }
            Text {
                width: parent.width
                wrapMode: Text.WordWrap
                text: ka.yes ? "Взрослые разрешили смотреть."
                      : ka.ask.state === "later" ? "Взрослые сказали: сегодня не смотрим. Можно спросить завтра."
                                                 : "Взрослые сказали: этот мультик пока нельзя."
                color: Qt.rgba(1, 1, 1, 0.72); font.family: Theme.font; font.pixelSize: 28; font.weight: 700
            }
            Item { width: 1; height: 26 }
            Row {
                spacing: 24
                Repeater {
                    model: ka.buttons
                    delegate: Rectangle {
                        id: b
                        required property int index
                        required property var modelData
                        readonly property bool foc: ka.bi === index
                        readonly property bool main: index === 0
                        height: 84; width: bRow.implicitWidth + 72; radius: 42
                        color: foc && main ? ka.sun : Qt.rgba(1, 1, 1, foc ? 0.16 : 0.06)
                        border.color: foc ? "#ffffff" : Qt.rgba(1, 1, 1, 0.16); border.width: foc ? 4 : 1
                        opacity: main && ka.yes && !ka.ready ? 0.6 : 1
                        Row {
                            id: bRow
                            anchors.centerIn: parent
                            spacing: 14
                            Glyph {
                                visible: b.modelData.g !== ""
                                name: b.modelData.g || "play"; size: 28
                                color: b.foc && b.main ? "#2a1d00" : "#ffffff"
                                anchors.verticalCenter: parent.verticalCenter
                            }
                            Text {
                                text: b.modelData.n
                                color: b.foc && b.main ? "#2a1d00" : "#ffffff"
                                font.family: Theme.font; font.pixelSize: 32; font.weight: 800
                                anchors.verticalCenter: parent.verticalCenter
                            }
                        }
                        MouseArea {
                            anchors.fill: parent; cursorShape: Qt.PointingHandCursor
                            onClicked: { ka.bi = b.index; ka.press(b.index) }
                        }
                    }
                }
            }
        }
    }
}
