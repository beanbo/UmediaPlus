import QtQuick
import App

// Source / dub selector chip (label over value + chevron).
Item {
    id: chip
    property string label: ""
    property string value: ""
    property string icon: ""
    property bool focused: false
    property bool accentValue: false
    signal clicked()
    signal hoverEntered()

    implicitHeight: 56
    implicitWidth: row.implicitWidth + 40
    height: 56
    width: implicitWidth

    scale: focused ? 1.04 : 1.0
    Behavior on scale { NumberAnimation { duration: 180; easing.type: Easing.OutCubic } }

    Rectangle {
        anchors.fill: parent
        radius: 13
        color: Qt.rgba(1, 1, 1, 0.07)
        border.width: 1
        border.color: chip.focused ? Theme.accent : Theme.border2
    }
    Rectangle {
        anchors.fill: parent; anchors.margins: -4; radius: 17
        color: "transparent"
        border.color: Theme.alpha(Theme.accent, 0.22); border.width: 4
        visible: chip.focused
    }

    Row {
        id: row
        anchors.centerIn: parent
        spacing: 12
        Glyph {
            visible: chip.icon !== ""
            width: visible ? 20 : 0
            name: chip.icon; size: 20; color: Theme.text3
            anchors.verticalCenter: parent.verticalCenter
        }
        Column {
            anchors.verticalCenter: parent.verticalCenter
            spacing: 1
            Text { text: chip.label; color: Theme.text3; font.family: Theme.font; font.weight: 600; font.pixelSize: 12 }
            Text { text: chip.value; color: chip.accentValue ? Theme.accent : Theme.text1; font.family: Theme.font; font.weight: 700; font.pixelSize: 17 }
        }
        Glyph { name: "chevronDown"; size: 18; color: Theme.text3; anchors.verticalCenter: parent.verticalCenter }
    }

    MouseArea {
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        onClicked: chip.clicked()
        onEntered: chip.hoverEntered()
    }
}
