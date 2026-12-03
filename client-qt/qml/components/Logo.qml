import QtQuick
import App

// Brand lockup — bare "u" monogram (orange-dot tittle) + "Umedia+" wordmark (Logo Assets.html).
Row {
    id: root
    property int markSize: 40
    spacing: 13

    UMark {
        anchors.verticalCenter: parent.verticalCenter
        size: root.markSize
        uColor: Theme.text1
        dotColor: Theme.accent
    }

    Row {
        anchors.verticalCenter: parent.verticalCenter
        Text {
            text: "Umedia"
            color: Theme.text1
            font.family: Theme.font
            font.weight: 800
            font.pixelSize: 30
            font.letterSpacing: -0.9   // -0.03em
        }
        Text {
            text: "+"
            color: Theme.accent
            font.family: Theme.font
            font.weight: 800
            font.pixelSize: 30
            font.letterSpacing: -0.9
        }
    }
}
