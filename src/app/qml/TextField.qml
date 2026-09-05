import QtQuick
import Rill

Rectangle {
    id: field
    property alias text: input.text
    property alias echoMode: input.echoMode
    property string placeholder: ""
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
        readOnly: !field.enabled
        color: field.enabled ? Theme.brightForeground : Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: 13
        selectionColor: Theme.selection; selectedTextColor: Theme.brightForeground
        clip: true
        onAccepted: field.accepted()
        Text { anchors.fill: parent; verticalAlignment: Text.AlignVCenter; text: field.placeholder; color: Theme.darkForeground; font: input.font; visible: !input.text }
    }
}
