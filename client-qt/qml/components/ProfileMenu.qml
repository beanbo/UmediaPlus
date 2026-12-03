import QtQuick
import App

// «Кто смотрит» under the profile button in the top bar (grown-up side only; in kids mode the button
// opens the PIN panel straight away). The grown-up, ticked, and the kids profile — entered at once, no
// PIN — or, before there is one, «Детский режим» that first asks for the PIN to leave it. Once there is
// one, a third row (the plan's mockup 1): «Настройки детского режима» — KidsSettingsScreen, behind the PIN: the age,
// the time, what the child may watch, who may leave by voice, the remote's «Домой».
// Like PinPad, not a focus owner: the hosting screen forwards its keys (handleKey).
Item {
    id: menu
    property bool opened: false
    property int fi: 1
    signal enterKids()      // the kids profile exists: enter
    signal setupKids()      // it does not yet: choose the PIN first
    signal settingsKids()   // «Настройки детского режима»: the screen asks the PIN itself
    signal closed()

    visible: opened
    z: 400

    // The rows by what they do (see the model below): the grown-up, the kids profile, then — once there is one —
    // its settings.
    readonly property var keys: KidsMode.configured ? ["adult", "kids", "settings", "family"] : ["adult", "kids", "family"]
    readonly property int rows: keys.length

    function open() { fi = 1; opened = true; KidsMode.refresh() }
    function close() { opened = false; closed() }
    function choose(i) {
        var k = keys[i]
        close()
        if (k === "kids") { if (KidsMode.configured) enterKids(); else setupKids() }
        else if (k === "settings") settingsKids()
        else if (k === "family") Settings.familyViewing = !Settings.familyViewing
    }
    function handleKey(e) {
        if (!opened) return false
        var k = e.key
        if (k === Qt.Key_Escape || k === Qt.Key_Back) close()
        else if (k === Qt.Key_Up) fi = Math.max(0, fi - 1)
        else if (k === Qt.Key_Down) fi = Math.min(rows - 1, fi + 1)
        else if (k === Qt.Key_Return || k === Qt.Key_Enter || k === Qt.Key_Select) choose(fi)
        return true
    }

    MouseArea { anchors.fill: parent; onClicked: menu.close() }

    Rectangle {
        id: box
        width: 470
        height: col.implicitHeight + 20
        anchors.right: parent.right; anchors.rightMargin: 64
        y: 100
        radius: 20
        color: Theme.bgOverlay
        border.color: Qt.rgba(1, 1, 1, 0.12)

        Column {
            id: col
            x: 10; y: 10
            width: parent.width - 20
            Repeater {
                model: {
                    var m = [
                        { name: KidsMode.adultName, sub: "смотрит сейчас", kids: false },
                        { name: KidsMode.configured ? KidsMode.kidsName : "Детский режим",
                          sub: KidsMode.configured ? "детский режим · без PIN" : "сначала задать PIN для выхода", kids: true }
                    ]
                    if (KidsMode.configured)
                        m.push({ name: "Настройки детского режима", kids: false, voices: true, icon: "lock",
                                 sub: "возраст, время, что можно детям · спросит PIN" })
                    m.push({name: "Смотрим вместе", sub: Settings.familyViewing ? "Включено · семейная история" : "Выключено · личная история", kids: false})
                    return m
                }
                delegate: Rectangle {
                    id: row
                    required property int index
                    required property var modelData
                    readonly property bool foc: menu.fi === index
                    width: col.width; height: 84; radius: 14
                    color: foc ? Qt.rgba(1, 1, 1, 0.08) : "transparent"
                    border.color: foc ? Theme.text1 : "transparent"
                    border.width: 3
                    Row {
                        anchors.left: parent.left; anchors.leftMargin: 16
                        anchors.verticalCenter: parent.verticalCenter
                        spacing: 18
                        Rectangle {
                            width: 54; height: 54; radius: row.modelData.kids ? 27 : 14
                            color: row.modelData.kids ? "#ffd23f" : row.modelData.voices ? Qt.rgba(1, 1, 1, 0.06) : Theme.navy
                            Glyph {
                                visible: row.modelData.voices === true
                                name: row.modelData.icon || "lock"; size: 26; color: Theme.text2; anchors.centerIn: parent
                            }
                            Text {
                                visible: row.modelData.voices !== true
                                anchors.centerIn: parent
                                text: String(row.modelData.name).charAt(0).toUpperCase()
                                color: row.modelData.kids ? "#2a1d00" : Theme.text1
                                font.family: Theme.font; font.pixelSize: 24; font.weight: 800
                            }
                        }
                        Column {
                            anchors.verticalCenter: parent.verticalCenter
                            spacing: 2
                            Text { text: row.modelData.name; color: Theme.text1; font.family: Theme.font; font.pixelSize: 21; font.weight: 700 }
                            Text { text: row.modelData.sub; color: Theme.text3; font.family: Theme.font; font.pixelSize: 15; font.weight: 500 }
                        }
                    }
                    Glyph {
                        visible: !row.modelData.kids && row.modelData.voices !== true
                        name: "check"; size: 24; color: Theme.accent
                        anchors.right: parent.right; anchors.rightMargin: 20; anchors.verticalCenter: parent.verticalCenter
                    }
                    MouseArea {
                        anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                        onEntered: menu.fi = row.index
                        onClicked: menu.choose(row.index)
                    }
                }
            }
        }
    }
}
