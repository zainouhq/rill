import QtQuick
import Rill

Item {
    property string label: ""
    property string hint: ""
    property string labelName: ""            // objectName of the label, for tests
    default property alias content: slot.data
    width: parent.width
    height: 40
    Column {
        anchors { left: parent.left; verticalCenter: parent.verticalCenter }
        width: parent.width - slot.width - 16
        Text { objectName: labelName; text: label; textFormat: Text.PlainText; color: Theme.foreground; font.family: Theme.fontFamily; font.pixelSize: 13 }
        Text { visible: hint !== ""; text: hint; textFormat: Text.PlainText; color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: 11; width: parent.width; wrapMode: Text.WordWrap }
    }
    Row { id: slot; anchors { right: parent.right; verticalCenter: parent.verticalCenter } spacing: 8 }
    Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.withAlpha(Theme.foreground, 0.08) }
}
