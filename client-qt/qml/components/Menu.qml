import QtQuick
import App

// Floating selection menu (source/dub dropdowns, player popovers).
// items: [{ id, name, sub?, other? }]. Highlight via hoverIdx (D-pad) or mouse.
Rectangle {
    id: menu
    property var items: []
    property string value: ""
    property int hoverIdx: -1
    property string note: ""
    signal selected(string id)

    width: 320
    implicitHeight: col.implicitHeight + 16
    height: implicitHeight
    radius: 16
    color: Qt.rgba(0.086, 0.094, 0.125, 0.96)
    border.color: Qt.rgba(1, 1, 1, 0.12)
    border.width: 1

    Column {
        id: col
        x: 8; y: 8
        width: parent.width - 16
        spacing: 0

        Text {
            visible: menu.note !== ""
            text: menu.note
            color: Theme.text3
            font.family: Theme.font; font.pixelSize: 13; font.weight: 500
            leftPadding: 14; topPadding: 6; bottomPadding: 8
        }

        Repeater {
            model: menu.items
            delegate: Rectangle {
                id: opt
                required property var modelData
                required property int index
                readonly property bool sel: modelData.id === menu.value
                readonly property bool hi: index === menu.hoverIdx
                width: col.width
                height: 52
                radius: 11
                color: sel ? Theme.alpha(Theme.accent, 0.14) : (hi ? Qt.rgba(1, 1, 1, 0.09) : "transparent")
                border.color: hi ? Theme.alpha(Theme.accent, 0.6) : "transparent"
                border.width: 1

                Column {
                    anchors.left: parent.left; anchors.leftMargin: 14
                    anchors.right: chk.left; anchors.rightMargin: 8
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 2
                    Text {
                        width: parent.width
                        text: opt.modelData.name
                        color: (opt.sel || opt.hi) ? "#fff" : "#dfe3ec"
                        font.family: Theme.font; font.weight: 700; font.pixelSize: 17
                        elide: Text.ElideRight
                    }
                    Text {
                        visible: opt.modelData.sub !== undefined && opt.modelData.sub !== ""
                        width: parent.width
                        text: (opt.modelData.other ? "↗ " : "") + (opt.modelData.sub || "")
                        color: opt.modelData.other ? Theme.accent : Theme.text3
                        font.family: Theme.font; font.pixelSize: 13; font.weight: 500
                        elide: Text.ElideRight
                    }
                }
                Rectangle {
                    id: chk
                    visible: opt.sel
                    anchors.right: parent.right; anchors.rightMargin: 14
                    anchors.verticalCenter: parent.verticalCenter
                    width: 24; height: 24; radius: 12; color: Theme.accent
                    Glyph { name: "check"; size: 15; color: Theme.accentInk; anchors.centerIn: parent }
                }

                MouseArea {
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: menu.selected(opt.modelData.id)
                    onEntered: menu.hoverIdx = opt.index
                }
            }
        }
    }
}
