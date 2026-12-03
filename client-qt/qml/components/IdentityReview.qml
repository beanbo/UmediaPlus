import QtQuick
import App

FocusScope {
    id: review
    property bool opened: false
    property var titles: []
    property int index: 0
    property int choice: -1
    property bool busy: false
    property string message: ""
    signal closed()
    visible: opened; z: 600
    readonly property var title: titles[index] || ({})
    readonly property var candidates: title.identityCandidates || []
    function open() {
        titles = Catalog.search("").filter(function(t){return !t.imdbId && t.identityCandidates !== undefined})
        index=0; choice=-1; message=""; opened=true; forceActiveFocus()
    }
    function save(id) {
        if (busy || !title.id || !/^tt[0-9]+$/.test(id)) return
        busy=true; Catalog.confirmIdentity(title.id,id)
    }
    Connections {
        target: Catalog
        function onIdentitySaved(id,ok,error) {
            if (!review.opened || review.title.id !== id) return
            review.busy=false; review.message=ok ? "Привязка сохранена" : error
            if (ok) {
                review.titles=review.titles.filter(function(t){return t.id !== id})
                review.index=Math.max(0,Math.min(review.index,review.titles.length-1))
                review.choice=-1; manual.text=""
            }
        }
    }
    function remoteKey(key) {
        if(key==="back"){ opened=false; closed(); return }
        if (busy || !titles.length) return
        if(key==="left" || key==="right"){index=Math.max(0,Math.min(titles.length-1,index+(key==="left"?-1:1)));choice=-1;manual.text=""}
        else if(key==="up") choice=Math.max(-1,choice-1)
        else if(key==="down") choice=Math.min(candidates.length,choice+1)
        else if(key==="ok") {
            if(choice<0) choice=0
            else if(choice===candidates.length){manual.forceActiveFocus();Qt.inputMethod.show()}
            else save(candidates[choice].imdbId)
        }
    }
    Keys.onPressed:(e)=>{
        const keys=[Qt.Key_Up,Qt.Key_Down,Qt.Key_Left,Qt.Key_Right,Qt.Key_Return,Qt.Key_Enter,Qt.Key_Select,Qt.Key_Back,Qt.Key_Escape]
        var i=keys.indexOf(e.key)
        if(i>=0){remoteKey(["up","down","left","right","ok","ok","ok","back","back"][i]);e.accepted=true}
    }
    Rectangle{anchors.fill:parent;color:Theme.bgBase;MouseArea{anchors.fill:parent}}
    Column {
        anchors.fill:parent; anchors.margins:80; spacing:12
        Text{text:"Сопоставление сериалов";color:Theme.text1;font.family:Theme.font;font.pixelSize:42}
        Text{text:review.titles.length ? (review.index+1)+" / "+review.titles.length+"   ·   "+review.title.title+" ("+review.title.year+")" : "Все доступные совпадения разобраны";color:Theme.text1;font.family:Theme.font;font.pixelSize:32}
        Text{text:review.title.origTitle || "";visible:!!text;color:Theme.text2;font.pixelSize:24}
        Text {
            width: parent.width
            visible: text.length > 0
            text: review.title.identityReviewNote || ""
            wrapMode: Text.WordWrap
            color: Theme.text2
            font.family: Theme.font
            font.pixelSize: Theme.readingSize(22)
        }
        Text{text:"← → — сериал · ↑ ↓ — вариант · ОК — подтвердить";visible:!!review.titles.length;color:Theme.text2;font.pixelSize:22}
        Repeater {
            model:review.candidates
            delegate:Btn {
                required property int index
                required property var modelData
                height:58; width:parent.width; focused:review.choice===index
                text:modelData.original+" · "+modelData.year+" · "+modelData.type+" · "+modelData.imdbId
                onClicked:{review.choice=index;review.save(modelData.imdbId)}
            }
        }
        TextInput {
            id:manual;visible:!!review.titles.length;width:500;height:45;color:Theme.text1;font.pixelSize:24
            Accessible.name:"Ввести IMDb ID"
            Text { visible:!manual.text;text:"Ввести IMDb ID";color:review.choice===review.candidates.length?Theme.accent:Theme.text3;font:manual.font }
            onAccepted:{review.save(text.trim());Qt.inputMethod.hide();review.forceActiveFocus()}
        }
        Text{text:review.busy?"Сохраняем…":review.message;color:Theme.text2;font.pixelSize:22}
    }
}
