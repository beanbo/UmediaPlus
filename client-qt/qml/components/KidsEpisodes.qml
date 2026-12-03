import QtQuick
import App

FocusScope {
    id: rules
    property bool opened: false
    property var title: ({})
    property string pin: ""
    property int season: 1
    property int at: 0
    property bool busy: false
    property string status: ""
    property int revision: 0
    property var episodes: []
    signal closed()
    visible: opened; z: 700
    function load() {
        episodes = Catalog.episodes(title.id, season)
        if (opened) Catalog.requestSeries(title.id, season, title.imdbId || "")
    }
    function open(item, parentPin) {
        title=item;pin=parentPin;season=1;at=0;status="";opened=true
        KidsMode.refreshTime();load();forceActiveFocus()
    }
    function toggle() {
        if (busy || !episodes[at]) return
        const n = Number(episodes[at].n)
        busy=true
        KidsMode.setEpisodeRule(title.id,season,n,KidsMode.episodeAllowed(title.id,season,n)?"block":"allow",pin)
    }
    function remoteKey(key) {
        if (key==="back") { opened=false;pin="";closed();return }
        if (busy) return
        if (key==="up" || key==="down") at=Math.max(0,Math.min(episodes.length-1,at+(key==="up"?-1:1)))
        else if (key==="left" || key==="right") {
            const s=Math.max(1,Math.min(Number(title.seasons||1),season+(key==="left"?-1:1)))
            if (s!==season) {season=s;at=0;load()}
        } else if (key==="ok") toggle()
    }
    Keys.onPressed:(e)=>{
        const keys=[Qt.Key_Up,Qt.Key_Down,Qt.Key_Left,Qt.Key_Right,Qt.Key_Return,Qt.Key_Enter,Qt.Key_Select,Qt.Key_Back,Qt.Key_Escape]
        var i=keys.indexOf(e.key)
        if(i>=0){remoteKey(["up","down","left","right","ok","ok","ok","back","back"][i]);e.accepted=true}
    }
    Connections { target: KidsMode
        function onRowChanged() { ++rules.revision }
        function onEpisodeRuleDone(ok,why) { if(rules.opened){rules.busy=false;rules.status=ok?"Сохранено":why;++rules.revision} }
    }
    Connections { target: Catalog
        function onSeriesReady(id,s) { if(rules.opened && id===rules.title.id && s===rules.season) rules.episodes=Catalog.episodes(id,s) }
    }
    Rectangle {anchors.fill:parent;color:Theme.bgBase;MouseArea {anchors.fill:parent}}
    Column {
        anchors.fill:parent;anchors.margins:72;spacing:16
        Text {text:(rules.title.title||"")+" · сезон "+rules.season; color:Theme.text1;font.pixelSize:36}
        Text {text:"← → — сезон · ОК — скрыть или разрешить выпуск   "+rules.status;color:Theme.text2;font.pixelSize:22}
        ListView {
            id:list;width:parent.width;height:parent.height-160;model:rules.episodes;currentIndex:rules.at;clip:true;spacing:6
            onCurrentIndexChanged:positionViewAtIndex(currentIndex,ListView.Contain)
            delegate:Btn {
                required property int index
                required property var modelData
                width:list.width; height:62; focused:index===rules.at
                text:(rules.revision>=0 && KidsMode.episodeAllowed(rules.title.id,rules.season,modelData.n)?"Можно":"Скрыто")
                      +"   ·   "+modelData.n+"   "+(modelData.title||"")
                onClicked:{rules.at=index;rules.toggle()}
            }
        }
    }
}
