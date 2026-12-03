import QtQuick
import App

Item {
    id: pb
    property real value: 0
    property int barHeight: 5
    property color track: Qt.rgba(1, 1, 1, 0.22)
    implicitHeight: barHeight
    height: barHeight

    Rectangle {
        anchors.fill: parent
        radius: height / 2
        color: pb.track
        Rectangle {
            width: parent.width * Math.max(0, Math.min(1, pb.value))
            height: parent.height
            radius: height / 2
            color: Theme.accent
        }
    }
}
