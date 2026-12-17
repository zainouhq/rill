import QtQuick
import Rill

Rectangle {
    id: field
    property alias text: input.text
    property alias echoMode: input.echoMode
    property string placeholder: ""
    readonly property bool inputFocused: input.activeFocus
    signal accepted()
    height: 32
    color: Theme.darkerBackground
    border.width: 1
    border.color: input.activeFocus ? Theme.accent : Theme.withAlpha(Theme.foreground, Style.borderAlpha)
    Behavior on border.color { ColorAnimation { duration: Style.d(Style.hover) } }
    function focusInput() { input.forceActiveFocus() }
    TextInput {
        id: input
        anchors { fill: parent; leftMargin: 8; rightMargin: 8 }
        verticalAlignment: TextInput.AlignVCenter
        activeFocusOnTab: true
        readOnly: !field.enabled
        color: field.enabled ? Theme.brightForeground : Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: Style.px(13)
        Behavior on color { ColorAnimation { duration: Style.d(Style.hover) } }
        selectionColor: Theme.selection; selectedTextColor: Theme.brightForeground
        clip: true
        onAccepted: field.accepted()
        Keys.onPressed: event => {
            if (event.isAutoRepeat && (event.key === Qt.Key_Return || event.key === Qt.Key_Enter))
                event.accepted = true
        }
        Keys.onTabPressed: e => e.accepted = Style.tabStep(field, e.modifiers & Qt.ShiftModifier ? -1 : 1)
        Keys.onBacktabPressed: e => e.accepted = Style.tabStep(field, -1)
        Text { anchors.fill: parent; verticalAlignment: Text.AlignVCenter; text: field.placeholder; color: Theme.darkForeground; font: input.font; visible: !input.text }
    }
}
