import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import App

Popup {
    id: panel
    parent: Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(780, parent.width - 36)
    height: Math.min(content.implicitHeight + 44, parent.height - 30)
    padding: 22
    modal: true
    focus: true
    closePolicy: Popup.CloseOnEscape
    property bool pairing: false
    property bool asking: false
    property var turns: []
    property string status: ""
    property bool voicePending: false
    background: Rectangle { radius: 16; color: "#18243b"; border.color: "#586982" }
    onOpened: {
        address.text = Settings.serverIp
        if (Settings.useGateway) question.forceActiveFocus()
        else address.forceActiveFocus()
    }
    onClosed: { voicePending = false; Voice.readAnswer("") }

    function submit(text) {
        text = text.trim()
        if (!text || asking || !Settings.useGateway) return
        question.text = text
        asking = true
        status = "Трой думает…"
        PublicGateway.ask(turns.slice(-8).concat([{role:"user", content:text}]))
    }
    Connections {
        target: PublicGateway
        function onPaired(ok, message) {
            panel.pairing = false
            panel.status = message
            if (ok) { Settings.reread(); UmediaDirect.probe(); Tmdb.refreshAccess(); Catalog.reloadNow(); question.forceActiveFocus() }
        }
        function onAnswered(ok, message) {
            panel.asking = false
            panel.status = message
            if (ok) {
                panel.turns = panel.turns.concat([{role:"user", content:question.text}, {role:"assistant", content:message}]).slice(-8)
                question.clear()
                if (panel.visible) Voice.readAnswer(message)
            }
        }
    }
    Connections {
        target: Voice
        enabled: panel.visible && panel.voicePending
        function onRecognized(text) { panel.voicePending = false; panel.submit(text) }
        function onCancelled() { panel.voicePending = false; question.forceActiveFocus() }
    }
    contentItem: ColumnLayout {
        id: content
        spacing: 9
        Keys.onBackPressed: panel.close()
        Label { text: "Домашний шлюз и Трой"; color: "white"; font.pixelSize: 26; font.bold: true }
        Label { text: "Откройте UmediaGateway.exe на ПК. Перепишите адрес и код из его окна."; color: "#d3dcee"; wrapMode: Text.Wrap; Layout.fillWidth: true }
        RowLayout {
            Layout.fillWidth: true
            TextField { id: address; objectName: "gatewayAddress"; placeholderText: "IPv4 компьютера"; Layout.fillWidth: true
                KeyNavigation.right: code; KeyNavigation.down: question; onAccepted: code.forceActiveFocus() }
            TextField { id: code; objectName: "gatewayCode"; placeholderText: "Код"; Layout.preferredWidth: 140
                inputMethodHints: Qt.ImhDigitsOnly; maximumLength: 16
                KeyNavigation.left: address; KeyNavigation.right: pairButton; KeyNavigation.down: question; onAccepted: pairButton.forceActiveFocus() }
            Button { id: pairButton; text: panel.pairing ? "Проверка…" : "Подключить"; enabled: !panel.pairing
                KeyNavigation.left: code; KeyNavigation.down: question
                onClicked: { panel.pairing = true; PublicGateway.pair(address.text, code.text) } }
        }
        Label { text: "Спросить Троя"; color: "white"; font.bold: true; font.pixelSize: 20; Layout.topMargin: 8 }
        TextField { id: question; objectName: "troyQuestion"; Layout.fillWidth: true; enabled: !panel.asking; maximumLength: 2000
            placeholderText: "Например, что посмотреть любителю фантастики?"
            KeyNavigation.up: address; KeyNavigation.down: sendButton; onAccepted: panel.submit(text) }
        RowLayout {
            Button { id: sendButton; text: "Спросить"; enabled: !panel.asking && Settings.useGateway
                KeyNavigation.up: question; KeyNavigation.right: microphone.visible ? microphone : closeButton; KeyNavigation.down: closeButton
                onClicked: panel.submit(question.text) }
            Button { id: microphone; visible: Voice.available; enabled: !panel.asking && Settings.useGateway
                text: Voice.listening ? "Слушаю…" : "Сказать голосом"
                KeyNavigation.up: question; KeyNavigation.left: sendButton; KeyNavigation.right: closeButton; KeyNavigation.down: closeButton
                onClicked: { panel.voicePending = true; Voice.start("Спросите Троя") } }
            Button { id: closeButton; text: "Закрыть"; KeyNavigation.up: question; KeyNavigation.left: microphone.visible ? microphone : sendButton
                onClicked: panel.close() }
        }
        ScrollView { Layout.fillWidth: true; Layout.preferredHeight: Math.min(150, Math.max(50, answer.implicitHeight + 8)); clip: true
            TextArea { id: answer; readOnly: true; wrapMode: TextEdit.Wrap; color: "white"; font.pixelSize: 17; text: panel.status; background: null } }
        RowLayout {
            Image { source: "qrc:/assets/tmdb.png"; Layout.preferredWidth: 43; Layout.preferredHeight: 31; fillMode: Image.PreserveAspectFit }
            Label { text: "This product uses the TMDB API but is not endorsed or certified by TMDB."; color: "#c5d0dc"; font.pixelSize: 12; wrapMode: Text.Wrap; Layout.fillWidth: true }
        }
    }
}
