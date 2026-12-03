import QtQuick
import App

// TV focus ring: 3px accent outline + soft outer halo (scale is applied by the
// host item). Overlay on a focusable: anchors.fill + set `on`.
Item {
    id: fr
    property bool on: false
    property real radius: Theme.rBtn
    visible: on

    Rectangle {
        anchors.fill: parent
        radius: fr.radius
        color: "transparent"
        border.color: Theme.accent
        border.width: 3
    }
    Rectangle {
        anchors.fill: parent
        anchors.margins: -4
        radius: fr.radius + 4
        color: "transparent"
        border.color: Theme.alpha(Theme.accent, 0.22)
        border.width: 4
    }
    // soft outer glow — approximates the §3 drop-shadow (0 26px 60px accent/45%)
    Rectangle {
        anchors.fill: parent
        anchors.margins: -11
        radius: fr.radius + 11
        color: "transparent"
        border.color: Theme.alpha(Theme.accent, 0.10)
        border.width: 7
    }
}
