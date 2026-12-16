import QtQuick
import Rill

Rectangle {
    id: field
    property alias text: input.text
    property bool open: false
    signal dismissed()
    height: open ? 36 : 0
    clip: true
    color: Theme.darkerBackground
    Behavior on height { NumberAnimation { duration: Style.d(Style.fade); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint } }
    readonly property bool hasFocus: input.activeFocus
    function focusInput() { input.forceActiveFocus(); input.selectAll() }

    Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.withAlpha(Theme.foreground, Style.borderAlpha) }
    Text { x: 12; anchors.verticalCenter: parent.verticalCenter; text: Icons.search; color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: Style.px(12) }
    TextInput {
        id: input
        anchors { left: parent.left; right: parent.right; leftMargin: 32; rightMargin: 12; verticalCenter: parent.verticalCenter }
        color: Theme.brightForeground; font.family: Theme.fontFamily; font.pixelSize: Style.px(13)
        selectionColor: Theme.selection; selectedTextColor: Theme.brightForeground
        clip: true
        enabled: field.open      // a collapsed field must not keep focus or swallow keystrokes
        Keys.onEscapePressed: field.dismissed()
        Text { anchors.fill: parent; text: "Search"; color: Theme.darkForeground; font: input.font; visible: !input.text && !input.activeFocus }
    }
}
