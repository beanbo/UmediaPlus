import QtQuick
import App

Item {
    id: sheet
    required property MovieCollection movies
    property bool inPlayer: false
    property int cursor: 0
    property string errorText: ""
    readonly property var part: movies.parts[cursor] || ({})
    visible: false

    function open() {
        if (!movies.available || movies.busy) return
        cursor = movies.index
        errorText = ""
        visible = true
        list.positionViewAtIndex(cursor, ListView.Contain)
    }
    function close() {
        movies.cancel()
        visible = false
    }
    function select(i) {
        if (!movies.busy && i >= 0 && i < movies.parts.length) {
            cursor = i
            errorText = ""
        }
    }
    function choose(i) {
        if (movies.busy) return
        if (inPlayer && i === movies.index) close()
        else movies.choose(i)
    }
    function handle(key) {
        if (key === Qt.Key_Escape || key === Qt.Key_Backspace || key === Qt.Key_Back) close()
        else if (key === Qt.Key_Up || key === Qt.Key_Left) select(cursor - 1)
        else if (key === Qt.Key_Down || key === Qt.Key_Right) select(cursor + 1)
        else if (key === Qt.Key_Home) select(0)
        else if (key === Qt.Key_End) select(movies.parts.length - 1)
        else if (key === Qt.Key_Return || key === Qt.Key_Select || key === Qt.Key_Enter) choose(cursor)
    }
    Connections {
        target: sheet.movies
        function onAvailableChanged() { if (!sheet.movies.available) sheet.close() }
        function onFailed(message) { sheet.errorText = message }
    }

    Rectangle { anchors.fill: parent; color: "#cc05070c" }
    MouseArea { anchors.fill: parent; hoverEnabled: true; onClicked: sheet.close() }
    Rectangle {
        anchors.centerIn: parent
        width: Math.min(1400, parent.width - 100)
        height: Math.min(880, parent.height - 80)
        radius: 32
        color: Theme.bgRaised
        border.color: Theme.border2
        MouseArea { anchors.fill: parent; hoverEnabled: true }
        Text {
            id: heading
            x: 52; y: 38; width: parent.width - 155
            text: sheet.movies.name; textFormat: Text.PlainText
            color: Theme.text1; font.family: Theme.font; font.pixelSize: 44; font.weight: 800
            elide: Text.ElideRight
        }
        Rectangle {
            anchors.right: parent.right; anchors.rightMargin: 46
            anchors.verticalCenter: heading.verticalCenter
            width: 52; height: 52; radius: 26
            color: closeMouse.containsMouse ? Theme.accentDim : Theme.surface2
            Text { anchors.centerIn: parent; text: "×"; font.pixelSize: 32; color: Theme.text1 }
            MouseArea { id: closeMouse; anchors.fill: parent; hoverEnabled: true; onClicked: sheet.close() }
        }
        Rectangle {
            id: cover
            x: 52; y: 132
            height: Math.min(536, parent.height - 300)
            width: Math.round(height * 2 / 3); radius: 16
            color: Theme.bgOverlay
            Text {
                anchors.centerIn: parent; text: String(sheet.cursor + 1).padStart(2, "0")
                font.family: Theme.font; font.pixelSize: 88; font.weight: 800; color: Theme.border2
            }
            Image {
                anchors.fill: parent; asynchronous: true; fillMode: Image.PreserveAspectFit
                source: sheet.visible && sheet.part.poster ? Tmdb.reachableImageUrl(sheet.part.poster) : ""
                sourceSize.width: 360
            }
        }
        Text {
            anchors.top: cover.bottom; anchors.topMargin: 22
            anchors.left: cover.left; width: cover.width
            text: "Фильм " + (sheet.cursor + 1) + " из " + sheet.movies.parts.length
            color: Theme.accent; font.family: Theme.font; font.pixelSize: 23; font.weight: 700
        }
        ListView {
            id: list
            anchors.left: cover.right; anchors.leftMargin: 50
            anchors.right: parent.right; anchors.rightMargin: 52
            anchors.top: cover.top; anchors.bottom: footer.top; anchors.bottomMargin: 24
            clip: true; spacing: 8
            model: sheet.visible ? sheet.movies.parts : []
            currentIndex: sheet.cursor
            highlightMoveDuration: 110
            boundsBehavior: Flickable.StopAtBounds
            delegate: Rectangle {
                required property int index
                required property var modelData
                readonly property bool chosen: index === sheet.cursor
                width: ListView.view.width; height: 70; radius: 14
                color: chosen ? Theme.accent : Theme.surface
                Accessible.role: Accessible.Button
                Accessible.name: modelData.title + ", " + modelData.year
                Accessible.focused: chosen
                Accessible.onPressAction: sheet.choose(index)
                Text {
                    anchors.verticalCenter: parent.verticalCenter; x: 22
                    text: String(index + 1).padStart(2, "0")
                    font.family: Theme.font; font.pixelSize: 19; font.weight: 700
                    color: parent.chosen ? Theme.accentInk : Theme.text3
                }
                Text {
                    x: 76; width: parent.width - 184; anchors.verticalCenter: parent.verticalCenter
                    text: modelData.title; elide: Text.ElideRight; textFormat: Text.PlainText
                    color: parent.chosen ? Theme.accentInk : Theme.text1
                    font.family: Theme.font; font.pixelSize: 23; font.weight: 700
                }
                Text {
                    anchors.right: parent.right; anchors.rightMargin: 22
                    anchors.verticalCenter: parent.verticalCenter
                    text: modelData.year; font.family: Theme.font; font.pixelSize: 20
                    color: parent.chosen ? Theme.accentInk : Theme.text2
                }
                MouseArea {
                    anchors.fill: parent; hoverEnabled: true
                    onPositionChanged: sheet.select(index)
                    onClicked: { sheet.select(index); sheet.choose(index) }
                }
            }
        }
        Text {
            id: footer
            x: 52; height: 48; width: parent.width - 104
            anchors.bottom: parent.bottom; anchors.bottomMargin: 30
            font.family: Theme.font; font.pixelSize: 21; font.weight: 600
            color: sheet.errorText ? "#ffaf85" : Theme.text2
            text: sheet.movies.busy ? "Проверяем источник…" : sheet.errorText || "↑ ↓    Выбор фильма       ОК    Смотреть       Назад    Закрыть"
            verticalAlignment: Text.AlignVCenter
        }
    }
}
