import QtQuick
import Rill

Rectangle {
    id: field
    required property var articles
    property alias text: input.text
    property alias inputControl: input
    property alias closeControl: closeButton
    property bool open: false
    property bool inTitleBar: false
    signal dismissed()
    // Room left of Close for a button of the list, as long as the query keeps enough of it.
    property bool withAction: false
    readonly property int actionSpace: withAction && actionFits ? 32 : 0
    readonly property bool actionFits: input.x + 6 + 60 + exact.width + 6 + 32 + closeButton.width + 8 <= width
    enabled: open
    visible: open || opacity > 0
    opacity: open ? 1 : 0
    clip: true
    readonly property color surface: inTitleBar ? Theme.background : color
    color: inTitleBar ? "transparent" : Theme.darkerBackground
    Behavior on opacity { NumberAnimation { duration: Style.d(Style.fade) } }
    readonly property bool hasFocus: input.activeFocus || closeButton.activeFocus
    function focusInput() { input.forceActiveFocus(); input.selectAll() }

    Icon {
        id: searchIcon
        x: field.width < Style.listMin ? 6 : 12
        anchors.verticalCenter: parent.verticalCenter
        source: Icons.search
        color: Style.readable(Theme.lightForeground, field.surface, 3)
    }
    TextInput {
        id: input
        anchors { left: searchIcon.right; right: exact.left; leftMargin: 6; rightMargin: 6; verticalCenter: parent.verticalCenter }
        color: Theme.brightForeground; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(13)
        Accessible.name: "Search"
        selectionColor: Theme.selection; selectedTextColor: Theme.brightForeground
        clip: true
        enabled: field.open      // a collapsed field must not keep focus or swallow keystrokes
        activeFocusOnTab: true
        Keys.onEscapePressed: event => { if (!event.isAutoRepeat) field.dismissed() }
        Text { anchors.fill: parent; text: "Search"; color: Style.readable(Theme.lightForeground, field.surface); font: input.font; visible: !input.text && !input.activeFocus }
    }
    ToolButton {
        id: exact
        objectName: "exactSearch"
        anchors { right: closeButton.left; rightMargin: 6 + field.actionSpace; verticalCenter: parent.verticalCenter }
        width: Math.ceil(caption.implicitWidth) + 16
        height: Math.max(28, Math.ceil(caption.implicitHeight) + 4)
        enabled: field.open
        activeFocusOnTab: false
        font: input.font
        active: field.articles.exactSearch
        Text {
            id: caption
            anchors.centerIn: parent
            text: "Exact"
            font: exact.font
            color: exact.active ? Style.activeButtonText(field.surface) : Style.readable(Theme.foreground, field.surface)
            Accessible.ignored: true
        }
        label: "Match whole words only (" + KeyMap.label("Ctrl+E") + ")"
        Accessible.role: Accessible.CheckBox
        Accessible.checked: active
        Accessible.onToggleAction: Accessible.pressAction()
        onClicked: {
            field.articles.exactSearch = !active
            input.forceActiveFocus()
        }
    }
    ToolButton {
        id: closeButton
        objectName: "closeSearch"
        anchors { right: parent.right; rightMargin: 8; verticalCenter: parent.verticalCenter }
        iconSource: Icons.close
        label: "Close search (Esc)"
        onClicked: field.dismissed()
    }
    Shortcut {
        sequence: "Ctrl+E"
        enabled: field.open && input.activeFocus
        autoRepeat: false
        onActivated: exact.clicked()
    }
}
