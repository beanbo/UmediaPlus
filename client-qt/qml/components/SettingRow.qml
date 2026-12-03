import QtQuick
import App

// A settings row: icon + label/sub on the left, a `control` item on the right.
Item {
    id: r
    property string icon: ""
    property string label: ""
    property string sub: ""
    property bool focused: false
    property bool last: false
    property Item control: null

    width: parent ? parent.width : 600
    height: 88
    onControlChanged: if (control) control.parent = holder

    Rectangle { anchors.fill: parent; color: r.focused ? Theme.alpha(Theme.accent, 0.07) : "transparent" }
    Rectangle {
        visible: !r.last
        anchors.bottom: parent.bottom; anchors.left: parent.left; anchors.right: parent.right
        height: 1; color: Qt.rgba(1, 1, 1, 0.06)
    }

    Rectangle {
        id: ic
        x: 26; anchors.verticalCenter: parent.verticalCenter
        width: 46; height: 46; radius: 12
        color: r.focused ? Theme.alpha(Theme.accent, 0.18) : Qt.rgba(1, 1, 1, 0.06)
        Glyph { name: r.icon; size: 22; color: r.focused ? Theme.accent : Theme.text2; anchors.centerIn: parent }
    }
    Column {
        anchors.left: ic.right; anchors.leftMargin: 18
        anchors.right: holder.left; anchors.rightMargin: 18
        anchors.verticalCenter: parent.verticalCenter
        spacing: 3
        Text { width: parent.width; text: r.label; color: r.focused ? "#fff" : Theme.text1; font.family: Theme.font; font.weight: 700; font.pixelSize: Theme.readingSize(19); elide: Text.ElideRight }
        Text { width: parent.width; visible: r.sub !== ""; text: r.sub; color: Theme.text3; font.family: Theme.font; font.weight: 500; font.pixelSize: Theme.readingSize(14); elide: Text.ElideRight }
    }
    Item {
        id: holder
        anchors.right: parent.right; anchors.rightMargin: 26
        anchors.verticalCenter: parent.verticalCenter
        width: childrenRect.width; height: childrenRect.height
    }
}
