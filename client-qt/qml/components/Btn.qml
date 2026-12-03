import QtQuick
import App

// Button — variants primary / secondary / ghost. Focus driven externally (Dpad);
// hover emits hoverEntered so screens can sync the focus cursor (Windows).
Item {
    id: b
    Accessible.role: Accessible.Button
    Accessible.name: b.text
    Accessible.focusable: true
    Accessible.focused: b.focused
    Accessible.onPressAction: b.clicked()
    property string variant: "secondary"
    property string icon: ""
    property string text: ""
    property bool focused: false
    property bool full: false
    signal clicked()
    signal hoverEntered()

    implicitHeight: 60
    implicitWidth: row.implicitWidth + 56
    height: 60
    width: full ? (parent ? parent.width : implicitWidth) : implicitWidth

    scale: Settings.reduceMotion ? 1 : focused ? 1.05 : 1.0
    Behavior on scale { NumberAnimation { duration: Theme.motionMs(180); easing.type: Easing.OutCubic } }

    Rectangle {
        id: bg
        anchors.fill: parent
        radius: Theme.rBtn
        color: b.variant === "primary" ? Theme.accent
             : b.variant === "ghost"   ? Qt.rgba(1, 1, 1, 0.05)
                                       : Theme.surface2
        border.width: b.variant === "primary" ? 0 : 1
        border.color: b.variant === "ghost" ? Qt.rgba(1, 1, 1, 0.10) : Theme.border2
    }

    Rectangle {
        anchors.fill: parent
        anchors.margins: -3
        radius: Theme.rBtn + 3
        color: "transparent"
        border.color: Theme.accent
        border.width: 3
        visible: b.focused
    }

    Row {
        id: row
        anchors.centerIn: parent
        spacing: 11
        Glyph {
            visible: b.icon !== ""
            width: visible ? 22 : 0
            name: b.icon; size: 22
            color: txt.color
            anchors.verticalCenter: parent.verticalCenter
        }
        Text {
            id: txt
            anchors.verticalCenter: parent.verticalCenter
            text: b.text
            font.family: Theme.font; font.weight: 700; font.pixelSize: 18
            color: b.variant === "primary" ? Theme.accentInk : Theme.text1
        }
    }

    MouseArea {
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        onClicked: b.clicked()
        onEntered: b.hoverEntered()
    }
}
