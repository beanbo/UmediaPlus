import QtQuick
import App

FocusScope {
    id: preview
    property bool opened: false
    property var requested: ({})
    property var alternative: null
    property string returnPage: "home"
    property int minutes: 0
    property int at: 0
    signal start(var entry, string from)
    signal shown(string from)
    signal closed(string from)
    visible: opened
    z: 790

    function lengthSeconds(entry, card, episode) {
        const previous = ProgressStore.latestForEpisode(entry.id, entry.s || 0, entry.e || 0, Settings.profileName)
        if (!entry.fromStart && previous && previous.durationMs > previous.positionMs && !ProgressStore.isWatched(previous))
            return Math.ceil((previous.durationMs - previous.positionMs) / 1000)
        if (!entry.e) return Number(card.runtimeMin || 0) * 60
        return Catalog.episodeSeconds(entry.id,entry.s||1,entry.e,episode||({}))
    }

    function shortEpisode(entry, secondsLeft) {
        for (const card of Catalog.search("")) {
            if (!card.available || card.type !== "series" || card.mediaKind === "musicCollection") continue
            for (const season of Catalog.knownSeasons(card.id)) {
                for (const ep of Catalog.episodes(card.id, season)) {
                    if (card.id === entry.id && season === entry.s && ep.n === entry.e) continue
                    if (!KidsMode.episodeAllowed(card.id, season, ep.n)) continue
                    const choice = { id: card.id, s: season, e: ep.n, title: card.title }
                    const seconds = lengthSeconds(choice, card, ep)
                    if (seconds > 0 && seconds <= secondsLeft)
                        return Object.assign(choice, { minutes: Math.ceil(seconds / 60) })
                }
            }
        }
        return null
    }

    function playable(entry) {
        if (!entry || !entry.id || KidsMode.blocked || !KidsMode.episodeAllowed(entry.id,entry.s||0,entry.e||0))
            return false
        const card = Catalog.title(entry.id)
        return card && card.id && card.available !== false
    }
    function open(entry, from) {
        if (opened || !playable(entry)) return
        const left = KidsMode.leftSec
        const seconds = lengthSeconds(entry, Catalog.title(entry.id), null)
        if (seconds <= 0 || left <= 0 || seconds <= left) {
            start(entry, from)
            return
        }
        requested = entry
        returnPage = from
        minutes = Math.ceil(seconds / 60)
        alternative = shortEpisode(entry, left)
        at = 0
        opened = true
        DebugRelay.mark("kids-time-preview seconds=" + seconds + " left=" + left + " short=" + !!alternative)
        shown(from)
        forceActiveFocus()
    }
    readonly property var actions: alternative ? ["short","selected","back"] : ["selected","back"]
    Connections {
        target: KidsMode
        function onEpisodeRulesChanged() {
            if (preview.opened)
                preview.alternative = preview.shortEpisode(preview.requested, KidsMode.leftSec)
        }
    }
    function choose(action) {
        const entry = action === "short" ? alternative : requested
        DebugRelay.mark("kids-time-choice action=" + action + " allowed=" + playable(entry)
                        + " season=" + (entry ? entry.s : 0) + " episode=" + (entry ? entry.e : 0))
        opened = false
        if (action === "back" || !playable(entry)) closed(returnPage)
        else start(entry, returnPage)
    }
    function remoteKey(key) {
        if (key === "back") choose("back")
        else if (key === "up" || key === "left") at = Math.max(0, at - 1)
        else if (key === "down" || key === "right") at = Math.min(actions.length - 1, at + 1)
        else if (key === "ok") choose(actions[at])
    }
    Keys.onPressed:(e)=>{
        const keys=[Qt.Key_Up,Qt.Key_Down,Qt.Key_Left,Qt.Key_Right,Qt.Key_Return,Qt.Key_Enter,Qt.Key_Select,Qt.Key_Back,Qt.Key_Escape]
        var i=keys.indexOf(e.key)
        if(i>=0){remoteKey(["up","down","left","right","ok","ok","ok","back","back"][i]);e.accepted=true}
    }
    Rectangle{anchors.fill:parent;color:"#ec0d1320";MouseArea{anchors.fill:parent}}
    Column {
        anchors.centerIn:parent;spacing:20
        Text{text:"Осталось "+Math.ceil(KidsMode.leftSec/60)+" мин · выпуск идёт "+preview.minutes+" мин";color:Theme.text1;font.pixelSize:34}
        Repeater{model:preview.actions
            delegate:Btn{
                required property int index
                required property string modelData
                focused:index===preview.at
                text:modelData==="short" && preview.alternative ? preview.alternative.title+" · серия "+preview.alternative.e+" · "+preview.alternative.minutes+" мин"
                    :modelData==="selected"?"Начать выбранный выпуск":"Назад"
                onClicked:preview.choose(modelData)
            }
        }
    }
}
