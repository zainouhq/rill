import QtQuick
import Rill

Rectangle {
    id: field
    required property var articles
    property alias text: input.text
    property bool open: false
    signal dismissed()
    height: open ? Math.max(36, exact.height + 6) : 0
    clip: true
    color: Theme.darkerBackground
    Behavior on height { NumberAnimation { duration: Style.d(Style.fade); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint } }
    readonly property bool hasFocus: input.activeFocus
    function focusInput() { input.forceActiveFocus(); input.selectAll() }

    Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.withAlpha(Theme.foreground, Style.borderAlpha) }
    Text { x: 12; anchors.verticalCenter: parent.verticalCenter; text: Icons.search; color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: Style.px(12) }
    TextInput {
        id: input
        anchors { left: parent.left; right: exact.left; leftMargin: 32; rightMargin: 6; verticalCenter: parent.verticalCenter }
        color: Theme.brightForeground; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(13)
        selectionColor: Theme.selection; selectedTextColor: Theme.brightForeground
        clip: true
        enabled: field.open      // a collapsed field must not keep focus or swallow keystrokes
        Keys.onEscapePressed: field.dismissed()
        Text { anchors.fill: parent; text: "Search"; color: Theme.darkForeground; font: input.font; visible: !input.text && !input.activeFocus }
    }
    TextMetrics { id: metrics; text: "Exact"; font: input.font }
    ToolButton {
        id: exact
        objectName: "exactSearch"
        anchors { right: parent.right; rightMargin: 6; verticalCenter: parent.verticalCenter }
        width: metrics.advanceWidth + 16
        height: Math.max(28, metrics.height + 4)
        enabled: field.open
        activeFocusOnTab: false
        glyph: metrics.text
        font: metrics.font
        active: field.articles.exactSearch
        label: "Match whole words only (" + KeyMap.label("Ctrl+E") + ")"
        Accessible.role: Accessible.CheckBox
        Accessible.name: label
        Accessible.checked: active
        Accessible.onPressAction: clicked()
        onClicked: {
            field.articles.exactSearch = !active
            input.forceActiveFocus()
        }
    }
    Shortcut {
        sequence: "Ctrl+E"
        enabled: field.open && input.activeFocus
        autoRepeat: false
        onActivated: exact.clicked()
    }
}
