import QtQuick
import App

Item {
    id: t
    readonly property var settingRow: {
        var item = parent
        while (item && item.label === undefined) item = item.parent
        return item
    }
    Accessible.role: Accessible.CheckBox
    Accessible.name: settingRow ? String(settingRow.label) : "Переключатель"
    Accessible.checkable: true
    Accessible.checked: on
    Accessible.focusable: true
    Accessible.focused: !!settingRow && settingRow.focused === true
    Accessible.onPressAction: toggled()
    Accessible.onToggleAction: toggled()
    property bool on: false
    signal toggled()
    implicitWidth: 58
    implicitHeight: 33
    width: 58
    height: 33

    Rectangle {
        anchors.fill: parent
        radius: height / 2
        color: t.on ? Theme.accent : Qt.rgba(1, 1, 1, 0.16)
        Behavior on color { ColorAnimation { duration: 200 } }
        Rectangle {
            width: 27; height: 27; radius: 13.5
            color: "#fff"
            y: 3
            x: t.on ? parent.width - 30 : 3
            Behavior on x { NumberAnimation { duration: 220; easing.type: Easing.OutCubic } }
        }
    }
    MouseArea {
        anchors.fill: parent
        cursorShape: Qt.PointingHandCursor
        onClicked: t.toggled()
    }
}
