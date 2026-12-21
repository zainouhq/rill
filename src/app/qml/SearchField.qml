import QtQuick
import Rill

Rectangle {
    id: field
    required property var articles
    property alias text: input.text
    property bool open: false
    property bool inTitleBar: false
    signal dismissed()
    enabled: open
    visible: open || opacity > 0
    opacity: open ? 1 : 0
    clip: true
    color: inTitleBar ? "transparent" : Theme.darkerBackground
    Behavior on opacity { NumberAnimation { duration: Style.d(Style.fade) } }
    readonly property bool hasFocus: input.activeFocus || closeButton.activeFocus
    function focusInput() { input.forceActiveFocus(); input.selectAll() }

    Icon { id: searchIcon; x: 12; anchors.verticalCenter: parent.verticalCenter; source: Icons.search; color: Theme.lightForeground }
    TextInput {
        id: input
        anchors { left: searchIcon.right; right: exact.left; leftMargin: 6; rightMargin: 6; verticalCenter: parent.verticalCenter }
        color: Theme.brightForeground; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(13)
        Accessible.name: "Search"
        selectionColor: Theme.selection; selectedTextColor: Theme.brightForeground
        // Qt briefly clears activeFocus when the same field changes parent.
        persistentSelection: Style.desktop.windows
        clip: true
        enabled: field.open      // a collapsed field must not keep focus or swallow keystrokes
        activeFocusOnTab: true
        Keys.onEscapePressed: field.dismissed()
        Text { anchors.fill: parent; text: "Search"; color: Theme.lightForeground; font: input.font; visible: !input.text && !input.activeFocus }
    }
    TextMetrics { id: metrics; text: "Exact"; font: input.font }
    ToolButton {
        id: exact
        objectName: "exactSearch"
        anchors { right: closeButton.left; rightMargin: 6; verticalCenter: parent.verticalCenter }
        width: metrics.advanceWidth + 16
        height: Math.max(28, metrics.height + 4)
        enabled: field.open
        activeFocusOnTab: false
        glyph: metrics.text
        font: metrics.font
        active: field.articles.exactSearch
        accentText: active && Qt.colorEqual(Theme.accent, Style.activeButtonText(field.inTitleBar ? Theme.background : field.color))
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
