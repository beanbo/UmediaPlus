import QtQuick
import App

Item {
    id: notice
    required property bool saverVisible
    required property bool fryerAllowed
    property var care: []
    property double eligibleSince: Date.now()
    property double lastFryerEvent: 0

    onFryerAllowedChanged: {
        eligibleSince = Date.now()
        if (!fryerAllowed && fryerTimer.running) {
            fryerTimer.stop()
            DebugRelay.mark("home notice: fryer hidden for playback or background")
        }
    }
    onSaverVisibleChanged: if (!saverVisible) care = []

    function receive(message) {
        if (!message) return
        if (message.house_notice === "dreame") {
            if (saverVisible) Haiku.refreshDreameCare()
            return
        }
        if (message.house_notice !== "fryer_ready") return
        var sent = Number(message.at_ms)
        var age = Date.now() - sent
        if (!isFinite(sent) || sent <= lastFryerEvent || age < -2000 || age > 15000) return
        lastFryerEvent = sent
        if (!fryerAllowed || sent < eligibleSince - 1000) {
            DebugRelay.mark("home notice: fryer skipped during playback or background")
            return
        }
        DebugRelay.mark("home notice: fryer shown for 30 seconds")
        fryerTimer.restart()
    }

    Timer {
        interval: 60000; repeat: true; triggeredOnStart: true
        running: notice.saverVisible
        onTriggered: Haiku.refreshDreameCare()
    }
    Connections {
        target: Haiku
        function onDreameCareUpdated(lines) {
            if (notice.saverVisible) notice.care = lines
        }
    }
    Timer {
        id: fryerTimer
        interval: 30000
        onTriggered: DebugRelay.mark("home notice: fryer expired")
    }
    Rectangle {
        anchors.right: parent.right; anchors.top: parent.top
        anchors.rightMargin: 76; anchors.topMargin: 76
        width: 610; height: statusColumn.height + 44; radius: 18
        color: "#e8242d36"
        visible: notice.saverVisible && notice.care.length > 0 && !fryerTimer.running
        Column {
            id: statusColumn
            anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top
            anchors.margins: 22; spacing: 9
            Text { text: "Dreame X40"; font.family: Theme.font; font.pixelSize: 24; color: "#a6dbd0" }
            Repeater {
                model: notice.care
                Text {
                    required property string modelData
                    width: statusColumn.width; wrapMode: Text.WordWrap
                    text: modelData; font.family: Theme.font; font.pixelSize: 32; color: "white"
                }
            }
        }
    }
    Rectangle {
        anchors.right: parent.right; anchors.bottom: parent.bottom
        anchors.rightMargin: 70; anchors.bottomMargin: 70
        width: 640; height: 405; radius: 18; color: "#172d2c"
        visible: fryerTimer.running && notice.fryerAllowed
        Image {
            anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top
            height: 309; source: parent.visible ? "qrc:/assets/air-fryer-ready.png" : ""
            fillMode: Image.PreserveAspectCrop
        }
        Text {
            anchors.left: parent.left; anchors.leftMargin: 30; anchors.bottom: parent.bottom; anchors.bottomMargin: 24
            text: "Аэрогриль приготовил"; color: "white"; font.family: Theme.font; font.pixelSize: 39; font.weight: 600
        }
    }
}
