import QtQuick
import App

// Bottom-center remote/keyboard hint bar.
Rectangle {
    id: hint
    radius: 999
    color: Qt.rgba(0.063, 0.071, 0.102, 0.82)
    border.color: Qt.rgba(1, 1, 1, 0.10)
    border.width: 1
    implicitHeight: 46
    height: 46
    implicitWidth: row.implicitWidth + 36
    width: implicitWidth

    component KeyCap: Rectangle {
        property string label: ""
        property bool wide: false
        height: 26
        width: wide ? Math.max(44, capTxt.implicitWidth + 16) : 26
        radius: 7
        color: Qt.rgba(1, 1, 1, 0.10)
        border.color: Qt.rgba(1, 1, 1, 0.16); border.width: 1
        Text {
            id: capTxt
            anchors.centerIn: parent
            text: parent.label
            font.family: Theme.font; font.weight: 700; font.pixelSize: Theme.readingSize(13)
            color: "#eef1f7"
        }
    }
    component Sep: Rectangle { width: 1; height: 18; color: Qt.rgba(1, 1, 1, 0.12); anchors.verticalCenter: parent.verticalCenter }
    component Lbl: Text {
        property string t: ""
        text: t; color: Theme.text2
        font.family: Theme.font; font.weight: 600; font.pixelSize: Theme.readingSize(13)
        anchors.verticalCenter: parent.verticalCenter
    }

    Row {
        id: row
        anchors.centerIn: parent
        spacing: 10

        Row {
            spacing: 3; anchors.verticalCenter: parent.verticalCenter
            KeyCap { label: "↑" }
            KeyCap { label: "↓" }
            KeyCap { label: "←" }
            KeyCap { label: "→" }
        }
        Lbl { t: "Навигация" }
        Sep {}
        KeyCap { label: "Enter"; wide: true; anchors.verticalCenter: parent.verticalCenter }
        Lbl { t: "Выбрать" }
        Sep {}
        KeyCap { label: "Esc"; wide: true; anchors.verticalCenter: parent.verticalCenter }
        Lbl { t: "Назад" }
    }
}
