import QtQuick
import QtTest
import "../../client-qt/qml" as UI

TestCase {
    id: test
    name: "SettingsPaneNavigation"
    when: windowShown
    width: 400
    height: 200
    property string activatedKey: ""
    property int activatedColumn: -1

    Item {
        id: screen
        anchors.fill: parent
        focus: true
        Keys.onPressed: event => { if (nav.handle(event.key)) event.accepted = true }
        UI.SettingsNavigation {
            id: nav
            rows: [
                {key: "source", group: "playback", cells: 1},
                {key: "disabled", group: "playback", cells: 0},
                {key: "sync", group: "sound", cells: 2},
                {key: "last", group: "general", cells: 1},
                {key: "catalog", group: "side", cells: 1},
                {key: "hidden", group: "side", cells: 0},
                {key: "update", group: "side", cells: 1}
            ]
            onActivated: (key, col) => { test.activatedKey = key; test.activatedColumn = col }
        }
    }

    function init() {
        nav.focusSetting("catalog", 0)
        nav.focusSetting("source", 0)
        screen.forceActiveFocus()
    }
    function position(key, col) {
        compare(nav.selected.key, key)
        compare(nav.column, col)
    }
    function test_vertical_stays_in_each_pane() {
        keyClick(Qt.Key_Down); position("sync", 0)
        keyClick(Qt.Key_Down); keyClick(Qt.Key_Down); position("last", 0)
        keyClick(Qt.Key_Left); position("catalog", 0)
        keyClick(Qt.Key_Up); position("catalog", 0)
        keyClick(Qt.Key_Down); keyClick(Qt.Key_Down); position("update", 0)
        keyClick(Qt.Key_Right); position("last", 0)
        keyClick(Qt.Key_Left); position("update", 0)
        keyClick(Qt.Key_Select)
        compare(activatedKey, "update")
    }
    function test_control_with_two_buttons() {
        nav.focusSetting("sync", 0)
        keyClick(Qt.Key_Right); position("sync", 1)
        keyClick(Qt.Key_Return); compare(activatedKey, "sync"); compare(activatedColumn, 1)
        keyClick(Qt.Key_Left); position("sync", 0)
        keyClick(Qt.Key_Left); position("catalog", 0)
        keyClick(Qt.Key_Right); position("sync", 0)
        nav.focusSetting("disabled", 0); position("sync", 0)
        nav.focusSetting("update", 0); position("update", 0)
    }
}
