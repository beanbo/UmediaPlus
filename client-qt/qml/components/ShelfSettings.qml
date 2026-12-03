import QtQuick
import App

FocusScope {
    id: editor
    property bool opened: false
    property var available: []
    property var pinned: []
    property int index: 0
    signal closed()
    visible: opened; z: 600

    function open(currentRows) {
        var choices = [{key:"_continue",title:"Продолжить просмотр"}, {key:"myfiles",title:"На HDD"}, {key:"_music",title:"Музыка"}]
        for (const r of currentRows.concat(Catalog.homeRows()))
            if (r.key && r.key !== "_disk_status" && !choices.some(function(c){return c.key === r.key}))
                choices.push({key:r.key,title:r.title || r.label || r.key})
        available = choices
        pinned = Watchlist.shelfOrder()
        index = 0; opened = true; forceActiveFocus()
    }
    readonly property var rows: {
        const order = pinned
        return available.slice().sort(function(a,b) {
            const x=order.indexOf(a.key), y=order.indexOf(b.key)
            return (x<0 ? order.length : x) - (y<0 ? order.length : y)
        })
    }
    function change(delta) {
        const row = rows[index]
        if (!row) return
        const order = pinned.slice(), at = order.indexOf(row.key)
        if (at < 0) order.push(row.key)
        else if (!delta) order.splice(at,1)
        else { order.splice(at,1); order.splice(Math.max(0,Math.min(order.length,at+delta)),0,row.key) }
        pinned = order; Watchlist.setShelfOrder(order)
        index = rows.findIndex(function(i){return i.key === row.key})
    }
    function remoteKey(key) {
        if (key === "up") index=Math.max(0,index-1)
        else if (key === "down") index=Math.min(rows.length-1,index+1)
        else if (key === "ok") change(0)
        else if (key === "left" || key === "right") change(key === "left" ? -1 : 1)
        else if (key === "back") { opened=false; closed() }
    }
    Keys.onPressed: (e) => {
        const keys = [Qt.Key_Up,Qt.Key_Down,Qt.Key_Left,Qt.Key_Right,Qt.Key_Return,Qt.Key_Enter,Qt.Key_Select,Qt.Key_Back,Qt.Key_Escape]
        const i=keys.indexOf(e.key)
        if (i>=0) { remoteKey(["up","down","left","right","ok","ok","ok","back","back"][i]); e.accepted=true }
    }
    Rectangle { anchors.fill: parent; color: Theme.bgBase; MouseArea { anchors.fill:parent } }
    Column {
        anchors.fill: parent; anchors.margins: 80; spacing: 18
        Text { text:"Полки главной"; color:Theme.text1; font.family:Theme.font; font.pixelSize:42 }
        Text { text:"ОК — закрепить или убрать · ← → — переместить закреплённую полку"; color:Theme.text2; font.family:Theme.font; font.pixelSize:24 }
        ListView {
            id:list; width:parent.width; height:parent.height-160; clip:true; model:editor.rows; currentIndex:editor.index; spacing:6
            onCurrentIndexChanged: positionViewAtIndex(currentIndex,ListView.Contain)
            delegate: Btn {
                required property int index
                required property var modelData
                width:list.width; height:64; focused:editor.index === index
                text:(editor.pinned.indexOf(modelData.key)>=0 ? "✓  " : "") + modelData.title
                onClicked:{editor.index=index;editor.change(0)}
            }
        }
    }
}
