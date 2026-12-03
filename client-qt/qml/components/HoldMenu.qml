import QtQuick
import App

// The menu a long OK opens around the card under the ring (the owner, 06.11.2026: «Зажатие клавиши ОК должно вызывать
// меню вокруг выбранного элемента. Далее стрелкой выбираем нужное действие»). Up to four actions sit above, below, to
// the left and to the right of the card; an arrow lights the action on its side, OK does it, Back — or OK with nothing
// lit — closes the menu. The rest of the screen dims, the card stays bright in its hole with the focus ring around it.
//
// open(rect, actions): rect = the card in this item's coordinates; actions = [{dir: "up"|"down"|"left"|"right",
// label, icon (a Theme.glyphs name), danger (bool, red when lit), run: function}]. handleKey(e) is called first by the
// screen that owns it, like PinPad's: true = the key was the menu's. The OK that opened the menu is still held when
// it appears — its autorepeats are swallowed here, its release by the screen (HomeScreen._okUsed).
Item {
    id: hm
    visible: opened
    z: 900

    property bool opened: false
    property rect card: Qt.rect(0, 0, 0, 0)
    property var actions: []
    property string sel: ""

    function open(rect, list) {
        if (!list || list.length === 0) return false
        hm.card = rect
        hm.actions = list
        hm.sel = ""
        hm.opened = true
        return true
    }
    function close() { hm.opened = false; hm.sel = "" }
    function actionAt(dir) {
        for (var i = 0; i < hm.actions.length; i++) if (hm.actions[i].dir === dir) return hm.actions[i]
        return null
    }
    function run(a) {
        hm.close()
        if (a && typeof a.run === "function") a.run()
    }
    function handleKey(e) {
        if (!hm.opened) return false
        if (e.isAutoRepeat) return true                         // the OK still held from the long press, a held arrow
        var k = e.key
        var d = k === Qt.Key_Up ? "up" : k === Qt.Key_Down ? "down" : k === Qt.Key_Left ? "left" : k === Qt.Key_Right ? "right" : ""
        if (d !== "") {
            if (hm.actionAt(d) !== null) hm.sel = d
            return true
        }
        if (k === Qt.Key_Return || k === Qt.Key_Enter || k === Qt.Key_Select) {
            var a = hm.actionAt(hm.sel)
            if (a !== null) hm.run(a); else hm.close()
            return true
        }
        if (k === Qt.Key_Back || k === Qt.Key_Escape || k === Qt.Key_Backspace) { hm.close(); return true }
        return true                                             // nothing else while the menu is up
    }

    readonly property real pad: 10                              // the hole around the card
    readonly property real hx: card.x - pad
    readonly property real hy: card.y - pad
    readonly property real hw: card.width + 2 * pad
    readonly property real hh: card.height + 2 * pad
    readonly property color dim: Qt.rgba(0.02, 0.02, 0.035, 0.72)

    // The dim around the hole: four bands, so the card itself is not dimmed.
    Rectangle { x: 0; y: 0; width: hm.width; height: Math.max(0, hm.hy); color: hm.dim }
    Rectangle { x: 0; y: hm.hy + hm.hh; width: hm.width; height: Math.max(0, hm.height - hm.hy - hm.hh); color: hm.dim }
    Rectangle { x: 0; y: hm.hy; width: Math.max(0, hm.hx); height: hm.hh; color: hm.dim }
    Rectangle { x: hm.hx + hm.hw; y: hm.hy; width: Math.max(0, hm.width - hm.hx - hm.hw); height: hm.hh; color: hm.dim }
    // A click outside the bubbles closes the menu (desktop).
    MouseArea { anchors.fill: parent; onClicked: hm.close() }
    Rectangle {
        x: hm.hx; y: hm.hy; width: hm.hw; height: hm.hh
        radius: 20
        color: "transparent"
        border.color: Theme.accent
        border.width: 3
    }

    Repeater {
        model: hm.opened ? hm.actions : []
        delegate: Rectangle {
            id: bub
            required property var modelData
            readonly property string dir: modelData.dir
            readonly property bool lit: hm.sel === dir
            readonly property real gap: 26
            readonly property real cx: hm.card.x + hm.card.width / 2
            readonly property real cy: hm.card.y + hm.card.height / 2
            readonly property real wantX: dir === "left" ? hm.hx - gap - width
                                        : dir === "right" ? hm.hx + hm.hw + gap
                                        : cx - width / 2
            readonly property real wantY: dir === "up" ? hm.hy - gap - height
                                        : dir === "down" ? hm.hy + hm.hh + gap
                                        : cy - height / 2
            x: Math.max(24, Math.min(hm.width - width - 24, wantX))
            y: Math.max(24, Math.min(hm.height - height - 24, wantY))
            width: row.implicitWidth + 44
            height: 66
            radius: 33
            color: lit ? (modelData.danger === true ? "#e5484d" : Theme.accent) : Qt.rgba(0.075, 0.085, 0.12, 0.97)
            border.color: lit ? "transparent" : Qt.rgba(1, 1, 1, 0.16)
            border.width: 1
            scale: Settings.reduceMotion ? 1 : lit ? 1.08 : 1.0
            Behavior on scale { NumberAnimation { duration: Theme.motionMs(140); easing.type: Easing.OutCubic } }
            Row {
                id: row
                anchors.centerIn: parent
                spacing: 12
                // which arrow lights it
                Glyph {
                    anchors.verticalCenter: parent.verticalCenter
                    name: bub.dir === "left" ? "chevronLeft" : bub.dir === "right" ? "chevronRight" : "chevronDown"
                    rotation: bub.dir === "up" ? 180 : 0
                    size: 18
                    color: bub.lit ? (bub.modelData.danger === true ? "#fff" : Theme.accentInk) : Theme.text3
                }
                Glyph {
                    visible: bub.modelData.icon !== undefined && bub.modelData.icon !== ""
                    anchors.verticalCenter: parent.verticalCenter
                    name: bub.modelData.icon !== undefined ? bub.modelData.icon : ""
                    size: 24
                    color: bub.lit ? (bub.modelData.danger === true ? "#fff" : Theme.accentInk) : Theme.text1
                }
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: bub.modelData.label
                    color: bub.lit ? (bub.modelData.danger === true ? "#fff" : Theme.accentInk) : Theme.text1
                    font.family: Theme.font; font.pixelSize: 21; font.weight: 700
                }
            }
            MouseArea {
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onEntered: hm.sel = bub.dir
                onClicked: hm.run(bub.modelData)
            }
        }
    }

    Rectangle {
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom; anchors.bottomMargin: 28
        width: hint.implicitWidth + 44; height: 44; radius: 22
        color: Qt.rgba(0.075, 0.085, 0.12, 0.92)
        border.color: Qt.rgba(1, 1, 1, 0.10)
        Text {
            id: hint
            anchors.centerIn: parent
            text: "Стрелкой — выбрать  ·  OK — выполнить  ·  Назад — закрыть"
            color: Theme.text2
            font.family: Theme.font; font.pixelSize: 17; font.weight: 600
        }
    }
}
