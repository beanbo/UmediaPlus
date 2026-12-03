import QtQuick
import App

Rectangle {
    id: panel
    required property var entry
    signal dismiss()
    signal openChannel(var item)
    signal playRecommendation(var item)

    readonly property string videoId: String(entry.id || "").slice(4)
    readonly property string channelId: info.channelId || entry.channelId || ""
    readonly property string channelName: info.channel || entry.channel || ""
    readonly property string channelThumb: info.channelThumb || entry.channelThumb || ""
    readonly property var related: info.related || []
    property var info: ({})
    property string infoError: ""
    property bool loading: true
    property string section: ""
    property var comments: []
    property string nextComments: ""
    property string commentsError: ""
    property bool commentsLoaded: false
    property bool commentsLoading: false

    height: 655
    color: Theme.bgBase
    border.color: Theme.border2
    border.width: 1
    radius: 22
    clip: true

    function fetchInfo() {
        loading = true
        infoError = ""
        YouTube.get("video", { id: videoId }, function (ok, data, error) {
            panel.loading = false
            if (ok) panel.info = data
            else panel.infoError = error
        })
    }

    function fetchComments() {
        if (commentsLoading || (commentsLoaded && nextComments === "")) return
        var next = nextComments
        commentsLoading = true
        commentsError = ""
        YouTube.get("comments", { id: videoId, next: next }, function (ok, data, error) {
            if (!ok) { panel.commentsLoading = false; panel.commentsError = error; return }
            panel.commentsLoaded = true
            panel.nextComments = data.next && data.next !== next ? data.next : ""
            var seen = new Set(panel.comments.map(function (comment) { return comment.id }))
            panel.comments = panel.comments.concat((data.items || []).filter(function (comment) {
                if (seen.has(comment.id)) return false
                seen.add(comment.id)
                return true
            }))
            panel.commentsLoading = false
        })
    }

    function openSection(name) {
        section = name
        reader.contentY = 0
        if (name === "comments" && !commentsLoaded) fetchComments()
        if (name === "description" && infoError !== "") fetchInfo()
    }

    function activateChannel() {
        if (channelId === "") { if (infoError !== "") fetchInfo(); return }
        openChannel({ kind: "channel", id: channelId, title: channelName, poster: channelThumb })
    }

    function handle(key) {
        if (section === "") {
            if (key === Qt.Key_Up && pad.r === 0) { dismiss(); return true }
            return pad.handle(key)
        }
        if (key === Qt.Key_Escape || key === Qt.Key_Back || key === Qt.Key_Backspace) {
            section = ""
            return true
        }
        if (key === Qt.Key_Up) {
            if (reader.contentY <= 1) section = ""
            else reader.contentY = Math.max(0, reader.contentY - 180)
            return true
        }
        if (key === Qt.Key_Down) {
            if (reader.atYEnd && section === "comments" && commentsError === "") fetchComments()
            reader.contentY = Math.min(Math.max(0, reader.contentHeight - reader.height), reader.contentY + 180)
            return true
        }
        if (key === Qt.Key_Return || key === Qt.Key_Enter || key === Qt.Key_Select) {
            if (section === "comments" && commentsError !== "") fetchComments()
            else if (section === "description" && infoError !== "") fetchInfo()
            else if (reader.atYEnd && section === "comments" && nextComments !== "") fetchComments()
            else if (reader.contentY <= 1) section = ""
            return true
        }
        return key === Qt.Key_Left || key === Qt.Key_Right
    }

    Component.onCompleted: fetchInfo()

    Dpad {
        id: pad
        rowsFn: () => [1, 1, 1, panel.related.length]
        onBack: panel.dismiss()
        onActivated: (r, c) => {
            if (r === 0) panel.activateChannel()
            else if (r === 1) panel.openSection("description")
            else if (r === 2) panel.openSection("comments")
            else if (panel.related[c]) panel.playRecommendation(panel.related[c])
        }
    }

    // Hold the pointer inside the drawer; clicking a gap must not act on the player below.
    MouseArea { anchors.fill: parent }

    Column {
        visible: panel.section === ""
        anchors.fill: parent
        anchors.margins: 25
        spacing: 13

        Item {
            width: parent.width
            height: 92
            PanelButton {
                width: Math.min(620, parent.width * 0.47)
                label: panel.channelName || "Канал"
                note: panel.info.subscribers || (panel.infoError !== "" ? "Повторить загрузку" : "Открыть канал")
                thumbnail: panel.channelThumb
                iconName: "video"
                selected: pad.r === 0
                onHovered: pad.set(0, 0)
                onPressed: panel.activateChannel()
            }
            Text {
                anchors.left: parent.left; anchors.leftMargin: Math.min(645, parent.width * 0.49)
                anchors.right: closeButton.left; anchors.rightMargin: 18
                anchors.verticalCenter: parent.verticalCenter
                text: panel.info.title || panel.entry.title || ""
                textFormat: Text.PlainText
                color: Theme.text1; font.family: Theme.font; font.pixelSize: 26; font.weight: 700
                wrapMode: Text.Wrap; maximumLineCount: 2; elide: Text.ElideRight
            }
            Rectangle {
                id: closeButton
                anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter
                width: 50; height: 50; radius: 25
                color: Theme.surface2
                Glyph { anchors.centerIn: parent; name: "chevronDown"; rotation: 180; size: 24; color: Theme.text1 }
                MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; onClicked: panel.dismiss() }
            }
        }

        PanelButton {
            width: parent.width
            height: 70
            label: "Описание"
            note: panel.info.description ? panel.info.description.replace(/\s+/g, " ") :
                  [panel.info.views || "", panel.info.date || ""].filter(Boolean).join("  ·  ")
            selected: pad.r === 1
            onHovered: pad.set(1, 0)
            onPressed: panel.openSection("description")
        }
        PanelButton {
            width: parent.width
            height: 62
            label: "Комментарии"
            selected: pad.r === 2
            onHovered: pad.set(2, 0)
            onPressed: panel.openSection("comments")
        }

        Text {
            text: "Рекомендации"
            color: Theme.text1; font.family: Theme.font; font.pixelSize: 25; font.weight: 800
        }
        Text {
            visible: panel.related.length === 0
            text: panel.infoError || (panel.loading ? "Загружаем рекомендации…" : "Рекомендаций пока нет")
            color: Theme.text3; font.family: Theme.font; font.pixelSize: 21
        }
        YtStrip {
            width: parent.width
            cardW: 300
            clip: true
            visible: count > 0
            model: panel.related
            focusedIndex: pad.r === 3 ? pad.c : -1
            onActivated: (index) => panel.playRecommendation(panel.related[index])
            onHovered: (index) => pad.set(3, index)
        }
    }

    Item {
        visible: panel.section !== ""
        anchors.fill: parent
        anchors.margins: 25

        Btn {
            id: backButton
            icon: "arrowLeft"
            text: "Назад"
            onClicked: panel.section = ""
        }
        Text {
            anchors.left: backButton.right; anchors.leftMargin: 28
            anchors.verticalCenter: backButton.verticalCenter
            text: panel.section === "description" ? "Описание" : "Комментарии"
            color: Theme.text1; font.family: Theme.font; font.pixelSize: 30; font.weight: 800
        }
        Flickable {
            id: reader
            anchors.top: backButton.bottom; anchors.topMargin: 18
            anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            contentHeight: reading.implicitHeight
            contentWidth: width
            onAtYEndChanged: if (atYEnd && panel.section === "comments" && panel.commentsError === ""
                                 && panel.nextComments !== "") panel.fetchComments()

            Column {
                id: reading
                width: reader.width
                spacing: 16
                Text {
                    visible: panel.section === "description"
                    width: parent.width
                    text: panel.info.description || panel.infoError || (panel.loading ? "Загружаем описание…" : "Нет описания")
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                    color: Theme.text1; font.family: Theme.font; font.pixelSize: 22; lineHeight: 1.2
                }
                Repeater {
                    model: panel.section === "comments" ? panel.comments : []
                    delegate: Column {
                        required property var modelData
                        width: reading.width
                        spacing: 6
                        Text {
                            width: parent.width
                            text: [modelData.author, modelData.published].filter(Boolean).join("  ·  ")
                            textFormat: Text.PlainText; elide: Text.ElideRight
                            color: Theme.text2; font.family: Theme.font; font.pixelSize: 18; font.weight: 700
                        }
                        Text {
                            width: parent.width; text: modelData.text; textFormat: Text.PlainText
                            wrapMode: Text.Wrap
                            color: Theme.text1; font.family: Theme.font; font.pixelSize: 21
                        }
                        Rectangle { width: parent.width; height: 1; color: Theme.border2 }
                    }
                }
                Text {
                    visible: panel.section === "comments" && text !== ""
                    text: panel.commentsError || (panel.commentsLoading ? "Загружаем комментарии…" :
                          (panel.commentsLoaded && panel.comments.length === 0 ? "Нет доступных комментариев" : ""))
                    color: Theme.text3; font.family: Theme.font; font.pixelSize: 21
                }
                Btn {
                    readonly property bool retry: (panel.section === "comments" ? panel.commentsError : panel.infoError) !== ""
                    visible: retry || (panel.section === "comments" && panel.nextComments !== "" && !panel.commentsLoading)
                    text: retry ? "Повторить" : "Ещё комментарии"
                    onClicked: panel.section === "comments" ? panel.fetchComments() : panel.fetchInfo()
                }
            }
        }
    }

    component PanelButton: Rectangle {
        id: button
        property string label: ""
        property string note: ""
        property string thumbnail: ""
        property string iconName: ""
        property bool selected: false
        signal hovered()
        signal pressed()

        height: 86
        radius: 15
        color: Theme.surface2
        border.color: selected ? "white" : Theme.border2
        border.width: selected ? 3 : 1
        Rectangle {
            id: avatar
            visible: button.iconName !== ""
            width: visible ? 58 : 0; height: 58; radius: 29
            anchors.left: parent.left; anchors.leftMargin: 16
            anchors.verticalCenter: parent.verticalCenter
            color: Theme.bgRaised
            Glyph { anchors.centerIn: parent; name: button.iconName; size: 25; color: Theme.text2 }
            Image {
                anchors.fill: parent; source: button.thumbnail; sourceSize.width: 112
                fillMode: Image.PreserveAspectCrop; asynchronous: true
                visible: status === Image.Ready
            }
            Rectangle {
                anchors.centerIn: parent
                width: 82; height: width; radius: width / 2
                color: "transparent"; border.color: button.color; border.width: 12
                visible: button.thumbnail !== ""
            }
        }
        Column {
            anchors.left: avatar.right; anchors.leftMargin: avatar.visible ? 14 : 6
            anchors.right: parent.right; anchors.rightMargin: 18
            anchors.verticalCenter: parent.verticalCenter
            spacing: 4
            Text {
                width: parent.width; text: button.label; textFormat: Text.PlainText; elide: Text.ElideRight
                color: Theme.text1; font.family: Theme.font; font.pixelSize: 23; font.weight: 800
            }
            Text {
                visible: text !== ""
                width: parent.width; text: button.note; textFormat: Text.PlainText; elide: Text.ElideRight
                color: Theme.text3; font.family: Theme.font; font.pixelSize: 18
            }
        }
        MouseArea {
            anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
            onEntered: button.hovered(); onClicked: button.pressed()
        }
    }
}
