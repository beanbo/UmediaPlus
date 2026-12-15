pragma Singleton
import QtQuick
import App

// Design tokens — 1:1 from BUILD_SPEC §3 / Design System.html.
QtObject {
    id: t

    function readingSize(normal) { return Settings.largeText ? Math.max(17, Math.round(normal * 1.28)) : normal }
    function motionMs(normal) { return Settings.reduceMotion ? 0 : normal }

    // ---- backgrounds ----
    readonly property color bgBase:    "#080910"
    readonly property color bgDefault: "#0c0e15"
    readonly property color bgRaised:  "#12141e"
    readonly property color bgOverlay: "#191c28"
    readonly property color surface:   Qt.rgba(1, 1, 1, 0.04)
    readonly property color surface2:  Qt.rgba(1, 1, 1, 0.07)
    readonly property color border:    Qt.rgba(1, 1, 1, 0.08)
    readonly property color border2:   Qt.rgba(1, 1, 1, 0.14)

    // ---- brand ----
    readonly property color navy:      "#1a2148"
    readonly property color accent:    "#ff7a18"
    readonly property color accentDim: Qt.rgba(1, 0.478, 0.094, 0.18)
    readonly property color accentInk: "#1a0c00"

    // ---- text (cool white) ----
    readonly property color text1: "#f4f6fb"
    readonly property color text2: Qt.rgba(0.914, 0.925, 0.953, 0.80)
    readonly property color text3: Qt.rgba(0.914, 0.925, 0.953, 0.50)
    readonly property color text4: Qt.rgba(0.914, 0.925, 0.953, 0.30)

    // ---- status ----
    readonly property color error:   "#ff5040"
    readonly property color success: "#3ddc97"
    readonly property color imdb:    "#f5c518"
    readonly property color tmdb:    "#01b4e4"

    // ---- typography ----
    readonly property string font: "Manrope"

    // ---- radii ----
    readonly property int rBadge: 6
    readonly property int rChip:  11
    readonly property int rBtn:   14
    readonly property int rMenu:  18
    readonly property int rPill:  999

    // ---- focus (D-pad) ----
    readonly property real focusLift: Settings.reduceMotion ? 1 : 1.07

    function alpha(c, a) { return Qt.rgba(c.r, c.g, c.b, a) }

    // ---- icons (Glyph.qml) ----
    // Lucide-style 24x24 paths: name -> { d: <svg path>, fill: <bool> }. Here, in the singleton, so the
    // table is built once — as a property of Glyph it was rebuilt for every icon on screen.
    readonly property var glyphs: ({
        "search":      { d: "M3 11a8 8 0 1 0 16 0a8 8 0 1 0-16 0M21 21l-4.3-4.3" },
        "settings":    { d: "M19.4 15a1.65 1.65 0 0 0 .33 1.82l.06.06a2 2 0 1 1-2.83 2.83l-.06-.06a1.65 1.65 0 0 0-1.82-.33 1.65 1.65 0 0 0-1 1.51V21a2 2 0 0 1-4 0v-.09A1.65 1.65 0 0 0 9 19.4a1.65 1.65 0 0 0-1.82.33l-.06.06a2 2 0 1 1-2.83-2.83l.06-.06a1.65 1.65 0 0 0 .33-1.82 1.65 1.65 0 0 0-1.51-1H3a2 2 0 0 1 0-4h.09A1.65 1.65 0 0 0 4.6 9a1.65 1.65 0 0 0-.33-1.82l-.06-.06a2 2 0 1 1 2.83-2.83l.06.06a1.65 1.65 0 0 0 1.82.33H9a1.65 1.65 0 0 0 1-1.51V3a2 2 0 0 1 4 0v.09a1.65 1.65 0 0 0 1 1.51 1.65 1.65 0 0 0 1.82-.33l.06-.06a2 2 0 1 1 2.83 2.83l-.06.06a1.65 1.65 0 0 0-.33 1.82V9a1.65 1.65 0 0 0 1.51 1H21a2 2 0 0 1 0 4h-.09a1.65 1.65 0 0 0-1.51 1zM15 12a3 3 0 1 0-6 0a3 3 0 1 0 6 0" },
        "play":        { fill: true, d: "M6 3L20 12L6 21Z" },
        "pause":       { fill: true, d: "M6 4h4v16h-4zM14 4h4v16h-4z" },
        "plus":        { d: "M5 12h14M12 5v14" },
        "lock":        { d: "M5 11h14a2 2 0 0 1 2 2v7a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2v-7a2 2 0 0 1 2-2zM7 11V7a5 5 0 0 1 10 0v4" },
        "home":        { d: "M3 10l9-7 9 7v10a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2zM9 22V12h6v10" },
        "baby":        { d: "M9 12h.01M15 12h.01M10 16c.5.3 1.2.5 2 .5s1.5-.2 2-.5M19 6.3a9 9 0 0 1 1.8 3.9 2 2 0 0 1 0 3.6 9 9 0 0 1-17.6 0 2 2 0 0 1 0-3.6A9 9 0 0 1 12 3c2 0 3.5 1.1 3.5 2.5s-.9 2.5-2 2.5c-.8 0-1.5-.4-1.5-1" },
        "delete":      { d: "M20 5H9l-7 7 7 7h11a2 2 0 0 0 2-2V7a2 2 0 0 0-2-2zM18 9l-6 6M12 9l6 6" },
        "minus":       { d: "M5 12h14" },
        "check":       { d: "M20 6L9 17l-5-5" },
        "chevronDown": { d: "M6 9l6 6 6-6" },
        "chevronRight":{ d: "M9 18l6-6-6-6" },
        "chevronLeft": { d: "M15 18l-6-6 6-6" },
        "arrowLeft":   { d: "M12 19l-7-7 7-7M19 12H5" },
        "skipForward": { d: "M5 4L15 12L5 20ZM19 5v14" },
        "rewind10":    { d: "M11 19a8 8 0 1 0-8-8M3 4v4h4" },
        "forward10":   { d: "M13 19a8 8 0 1 1 8-8M21 4v4h-4" },
        "captions":    { d: "M2 5h20v14H2zM7 11.5a1.5 1.5 0 1 0 0 1M14 11.5a1.5 1.5 0 1 0 0 1" },
        "keyboard":    { d: "M2 6h20v12H2zM6 10h0.01M10 10h0.01M14 10h0.01M18 10h0.01M7 14h10" },
        "gauge":       { d: "M12 14l4-4M3.34 19a10 10 0 1 1 17.32 0" },
        "rotateCcw":   { d: "M3 12a9 9 0 1 0 9-9 9.75 9.75 0 0 0-6.74 2.74L3 8M3 3v5h5" },
        "listPlus":    { d: "M11 12H3M16 6H3M16 18H3M18 9v6M21 12h-6" },
        "download":    { d: "M21 15v4a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2v-4M7 10l5 5 5-5M12 15V3" },
        "trash":       { d: "M3 6h18M8 6V4a2 2 0 0 1 2-2h4a2 2 0 0 1 2 2v2M19 6l-1 14a2 2 0 0 1-2 2H8a2 2 0 0 1-2-2L5 6" },
        "pip":         { d: "M21 12V6a2 2 0 0 0-2-2H5a2 2 0 0 0-2 2v10a2 2 0 0 0 2 2h6M12 14h9v6h-9z" },
        "maximize":    { d: "M8 3H5a2 2 0 0 0-2 2v3M16 3h3a2 2 0 0 1 2 2v3M21 16v3a2 2 0 0 1-2 2h-3M8 21H5a2 2 0 0 1-2-2v-3" },
        "close":       { d: "M18 6L6 18M6 6l12 12" },
        // The screensaver's weather and living room (SaverWeather, APK 65).
        "wxSun":       { d: "M8 12a4 4 0 1 0 8 0a4 4 0 1 0-8 0M12 2v2M12 20v2M4.93 4.93l1.41 1.41M17.66 17.66l1.41 1.41M2 12h2M20 12h2M6.34 17.66l-1.41 1.41M19.07 4.93l-1.41 1.41" },
        "wxMoon":      { d: "M12 3a6 6 0 0 0 9 9 9 9 0 1 1-9-9Z" },
        "wxCloud":     { d: "M17.5 19H9a7 7 0 1 1 6.71-9h1.79a4.5 4.5 0 1 1 0 9Z" },
        "wxCloudSun":  { d: "M12 2v2M4.93 4.93l1.41 1.41M20 12h2M19.07 4.93l-1.41 1.41M15.947 12.65a4 4 0 0 0-5.925-4.128M13 22H7a5 5 0 1 1 4.9-6H13a3 3 0 0 1 0 6Z" },
        "wxCloudMoon": { d: "M10.083 9A6.002 6.002 0 0 1 16 4a4.243 4.243 0 0 0 6 6c0 2.22-1.206 4.16-3 5.197M13 22H7a5 5 0 1 1 4.9-6H13a3 3 0 0 1 0 6Z" },
        "wxRain":      { d: "M4 14.899A7 7 0 1 1 15.71 8h1.79a4.5 4.5 0 0 1 2.5 8.242M16 14v6M8 14v6M12 16v6" },
        "wxSnow":      { d: "M4 14.899A7 7 0 1 1 15.71 8h1.79a4.5 4.5 0 0 1 2.5 8.242M8 15h.01M8 19h.01M12 17h.01M12 21h.01M16 15h.01M16 19h.01" },
        "wxStorm":     { d: "M6 16.326A7 7 0 1 1 15.71 8h1.79a4.5 4.5 0 0 1 .5 8.973M13 12l-3 5h4l-3 5" },
        "wxFog":       { d: "M4 14.899A7 7 0 1 1 15.71 8h1.79a4.5 4.5 0 0 1 2.5 8.242M16 17H7M17 21H9" },
        "wxWind":      { d: "M12.8 19.6A2 2 0 1 0 14 16H2M17.5 8a2.5 2.5 0 1 1 2 4H2M9.8 4.4A2 2 0 1 1 11 8H2" },
        "thermometer": { d: "M14 4v10.54a4 4 0 1 1-4 0V4a2 2 0 0 1 4 0Z" },
        "droplet":     { d: "M12 22a7 7 0 0 0 7-7c0-2-1-3.9-3-5.5s-3.5-4-4-6.5c-.5 2.5-2 4.9-4 6.5C6 11.1 5 13 5 15a7 7 0 0 0 7 7z" },
        "star":        { fill: true, d: "M12 2L15.09 8.26L22 9.27L17 14.14L18.18 21.02L12 17.77L5.82 21.02L7 14.14L2 9.27L8.91 8.26Z" },
        "audioLines":  { d: "M2 10v3M6 6v11M10 3v18M14 8v7M18 5v13M22 10v3" },
        "languages":   { d: "M5 8l6 6M4 14l6-6 2-3M2 5h12M7 2h1M22 22l-5-10-5 10M14 18h6" },
        "clock":       { d: "M2 12a10 10 0 1 0 20 0a10 10 0 1 0-20 0M12 6v6l4 2" },
        "volume":      { d: "M11 5L6 9H2v6h4l5 4zM15.5 8.5a5 5 0 0 1 0 7M19 5a9 9 0 0 1 0 14" },
        "eye":         { d: "M2 12s3.5-7 10-7 10 7 10 7-3.5 7-10 7-10-7-10-7ZM15 12a3 3 0 1 0-6 0a3 3 0 1 0 6 0" },
        "cast":        { d: "M2 8V6a2 2 0 0 1 2-2h16a2 2 0 0 1 2 2v12a2 2 0 0 1-2 2h-6M2 12a9 9 0 0 1 8 8M2 16a5 5 0 0 1 4 4M2 20h0.01" },
        "plug":        { d: "M9 2v6M15 2v6M5 8h14v3a7 7 0 0 1-14 0ZM12 18v4" },
        "alert":       { d: "M12 2a10 10 0 1 0 0 20a10 10 0 1 0 0-20M12 8v5M12 16h0.01" },
        "sparkles":    { d: "M12 3l1.9 5.6L19.5 10l-5.6 1.9L12 17.5l-1.9-5.6L4.5 10l5.6-1.4ZM19 4v3M20.5 5.5h-3M5 16v3M6.5 17.5h-3" },
        "mic":         { d: "M12 2a3 3 0 0 0-3 3v7a3 3 0 0 0 6 0V5a3 3 0 0 0-3-3M19 10v2a7 7 0 0 1-14 0v-2M12 19v3" },
        // Music player (MusicPlayerScreen): filled transport, toggles, the queue and a note.
        "trackPrev":   { fill: true, d: "M19 5.5L8.6 12L19 18.5ZM5 5h2.6v14H5Z" },
        "trackNext":   { fill: true, d: "M5 5.5L15.4 12L5 18.5ZM16.4 5H19v14h-2.6Z" },
        "shuffle":     { d: "M2 18h1.4c1.3 0 2.5-.6 3.3-1.7l6.1-8.6c.7-1.1 2-1.7 3.3-1.7H22M18 2l4 4-4 4M2 6h1.9c1.5 0 2.9.9 3.6 2.2M22 18h-5.9c-1.3 0-2.6-.7-3.3-1.8l-.5-.8M18 14l4 4-4 4" },
        "repeat":      { d: "M17 2l4 4-4 4M3 11v-1a4 4 0 0 1 4-4h14M7 22l-4-4 4-4M21 13v1a4 4 0 0 1-4 4H3" },
        "repeatOne":   { d: "M17 2l4 4-4 4M3 11v-1a4 4 0 0 1 4-4h14M7 22l-4-4 4-4M21 13v1a4 4 0 0 1-4 4H3M11 10h1v4" },
        "listMusic":   { d: "M21 15V6M16 15.5a2.5 2.5 0 1 0 5 0a2.5 2.5 0 1 0-5 0M12 12H3M16 6H3M12 18H3" },
        "lyrics":      { d: "M21 15a2 2 0 0 1-2 2H7l-4 4V5a2 2 0 0 1 2-2h14a2 2 0 0 1 2 2zM8 8h8M8 12h6" },
        "music":       { d: "M9 18V5l12-2v13M3 18a3 3 0 1 0 6 0a3 3 0 1 0-6 0M15 16a3 3 0 1 0 6 0a3 3 0 1 0-6 0" },
        // «Клип ↔ Музыка» (the players' swap pill): Lucide's video camera.
        "video":       { d: "M16 13l5.2 3.5a.5.5 0 0 0 .8-.4V7.9a.5.5 0 0 0-.8-.4L16 11M4 6h10a2 2 0 0 1 2 2v8a2 2 0 0 1-2 2H4a2 2 0 0 1-2-2V8a2 2 0 0 1 2-2z" },
        // The album page's ♥ (MusicAlbumScreen): outline = not in «Моё», filled = in it.
        "heart":       { d: "M20.84 4.61a5.5 5.5 0 0 0-7.78 0L12 5.67l-1.06-1.06a5.5 5.5 0 0 0-7.78 7.78l1.06 1.06L12 21.23l7.78-7.78 1.06-1.06a5.5 5.5 0 0 0 0-7.78z" },
        "heartFill":   { fill: true, d: "M20.84 4.61a5.5 5.5 0 0 0-7.78 0L12 5.67l-1.06-1.06a5.5 5.5 0 0 0-7.78 7.78l1.06 1.06L12 21.23l7.78-7.78 1.06-1.06a5.5 5.5 0 0 0 0-7.78z" }
    })
}
