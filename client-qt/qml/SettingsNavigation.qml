import QtQuick

// Each visual pane remembers its own row and the selected control within that row.
QtObject {
    id: nav
    required property var rows
    readonly property var preferences: rows.filter(row => row.group !== "side")
    readonly property var actions: rows.filter(row => row.group === "side")
    property bool inActions: false
    readonly property var selected: inActions ? actions[actionPad.r] : preferences[preferencePad.r]
    readonly property int column: inActions ? actionPad.c : preferencePad.c
    signal activated(string key, int column)
    signal back()
    signal preferenceMoved(var row)

    readonly property Dpad preferencePad: Dpad {
        rowsFn: () => nav.preferences.map(row => row.cells)
        onActivated: (r, c) => nav.activated(nav.preferences[r].key, c)
        onRChanged: nav.preferenceMoved(nav.preferences[r])
        onBack: nav.back()
    }
    readonly property Dpad actionPad: Dpad {
        rowsFn: () => nav.actions.map(row => row.cells)
        onActivated: (r, c) => nav.activated(nav.actions[r].key, c)
        onBack: nav.back()
    }

    function focusSetting(key, col) {
        const pref = preferences.findIndex(row => row.key === key && row.cells > 0)
        if (pref >= 0) {
            inActions = false
            preferencePad.set(pref, col)
            return
        }
        const action = actions.findIndex(row => row.key === key && row.cells > 0)
        if (action >= 0) {
            inActions = true
            actionPad.set(action, col)
        }
    }

    function handle(key) {
        if (!inActions && key === Qt.Key_Left && preferencePad.c === 0) {
            inActions = true
            return true
        }
        if (inActions && key === Qt.Key_Right && actionPad.c + 1 >= selected.cells) {
            inActions = false
            return true
        }
        return inActions ? actionPad.handle(key) : preferencePad.handle(key)
    }
}
