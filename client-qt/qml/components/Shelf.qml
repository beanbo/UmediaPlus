import QtQuick
import App

// A titled horizontal shelf. Title header on top; content (a Row of cards) is
// appended below as a child.
Column {
    id: shelf
    property string title: ""
    spacing: 18
    bottomPadding: 38

    Text {
        text: shelf.title
        leftPadding: 20                 // align header with PosterStrip's leftMargin (first card inset)
        color: "#f2f4f9"
        font.family: Theme.font
        font.weight: 800
        font.pixelSize: 28
        font.letterSpacing: -0.3
    }
}
