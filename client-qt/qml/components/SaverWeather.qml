import QtQuick
import App

// Under the screensaver's date (both savers — the calm video in PlayerScreen and the photographs): the weather
// outside and the living room from its air conditioner (the owner, 20.10.2026). Home Assistant through Haiku
// (refreshSaverInfo: two state reads every 5 minutes while the saver is up). A line with nothing known is
// hidden; with no HA token nothing shows at all. Line icons (Glyph) in the date's colour, no plates.
Column {
    id: wx
    property bool active: false
    spacing: 14
    readonly property var info: Haiku.saverInfo
    readonly property color ink: Qt.rgba(1, 1, 1, 0.86)
    readonly property color soft: Qt.rgba(1, 1, 1, 0.62)
    function deg(v) { var n = Math.round(v); return (n > 0 ? "+" : n < 0 ? "−" : "") + Math.abs(n) + "°" }
    function num1(v) { return (Math.round(v * 10) / 10).toLocaleString(Qt.locale("ru_RU"), "f", 1) }
    // HA's condition → an icon; the sun and the moon by the hour, as on the photographs' night pool.
    function icon(c) {
        var h = new Date().getHours(), night = h >= 21 || h < 7
        if (c === "sunny" || c === "clear-night") return night ? "wxMoon" : "wxSun"
        if (c === "partlycloudy") return night ? "wxCloudMoon" : "wxCloudSun"
        if (c === "rainy" || c === "pouring") return "wxRain"
        if (c === "snowy" || c === "snowy-rainy" || c === "hail") return "wxSnow"
        if (c === "lightning" || c === "lightning-rainy") return "wxStorm"
        if (c === "fog") return "wxFog"
        if (c && c.indexOf("windy") === 0) return "wxWind"
        return "wxCloud"
    }
    Item { width: 1; height: 8 }
    Row {
        visible: wx.info.outT !== undefined
        spacing: 16
        Glyph { anchors.verticalCenter: parent.verticalCenter; size: 44; stroke: 1.6; color: wx.ink
                name: wx.icon(wx.info.outCond || "") }
        Text { anchors.verticalCenter: parent.verticalCenter
               text: wx.info.outT !== undefined ? wx.deg(wx.info.outT) : ""
               color: wx.ink; font.family: Theme.font; font.pixelSize: 40; font.weight: 500
               style: Text.Raised; styleColor: Qt.rgba(0, 0, 0, 0.25) }
        Text { anchors.verticalCenter: parent.verticalCenter
               text: wx.info.outText || ""
               color: wx.soft; font.family: Theme.font; font.pixelSize: 28; font.weight: 500 }
    }
    Row {
        visible: wx.info.inT !== undefined
        spacing: 12
        Text { anchors.verticalCenter: parent.verticalCenter; text: "Зал"
               color: wx.soft; font.family: Theme.font; font.pixelSize: 28; font.weight: 500 }
        Item { width: 4; height: 1 }
        Glyph { anchors.verticalCenter: parent.verticalCenter; size: 30; stroke: 1.8; color: wx.ink; name: "thermometer" }
        Text { anchors.verticalCenter: parent.verticalCenter
               text: wx.info.inT !== undefined ? wx.num1(wx.info.inT) + "°" : ""
               color: wx.ink; font.family: Theme.font; font.pixelSize: 30; font.weight: 500
               style: Text.Raised; styleColor: Qt.rgba(0, 0, 0, 0.25) }
        Item { width: 10; height: 1; visible: wx.info.inH !== undefined }
        Glyph { anchors.verticalCenter: parent.verticalCenter; size: 28; stroke: 1.8; color: wx.ink; name: "droplet"
                visible: wx.info.inH !== undefined }
        Text { anchors.verticalCenter: parent.verticalCenter; visible: wx.info.inH !== undefined
               text: wx.info.inH !== undefined ? Math.round(wx.info.inH) + " %" : ""
               color: wx.ink; font.family: Theme.font; font.pixelSize: 30; font.weight: 500
               style: Text.Raised; styleColor: Qt.rgba(0, 0, 0, 0.25) }
    }
    Timer {
        interval: 5 * 60 * 1000; repeat: true; triggeredOnStart: true; running: wx.active
        onTriggered: Haiku.refreshSaverInfo()
    }
}
