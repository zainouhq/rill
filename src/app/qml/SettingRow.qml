import QtQuick
import Rill

Item {
    id: row
    property string label: ""
    property string hint: ""
    property color surface: Theme.background
    property string labelName: ""            // objectName of the label, for tests
    default property alias content: slot.data
    width: parent.width
    readonly property bool stacked: slot.width > 0 && (width < 340 || width - slot.width < Style.fit(194))
    implicitHeight: stacked ? labels.height + slot.height + 16 : Math.max(40, labels.height + 8, slot.height + 8)
    height: implicitHeight
    Column {
        id: labels
        y: row.stacked ? 4 : (parent.height - height) / 2
        width: row.stacked ? parent.width : parent.width - slot.width - 16
        Text { objectName: row.labelName; visible: text !== ""; width: parent.width; wrapMode: Text.Wrap; text: row.label; textFormat: Text.PlainText; color: Style.readable(Theme.foreground, row.surface); font: Style.desktop.title.font }
        Text { visible: row.hint !== ""; text: row.hint; textFormat: Text.PlainText; color: Style.readable(Theme.darkForeground, row.surface); font: Style.desktop.metadata.font; width: parent.width; wrapMode: Text.Wrap }
    }
    Row {
        id: slot
        anchors.right: parent.right
        y: row.stacked ? labels.height + 10 : (parent.height - height) / 2
        spacing: 8
    }
    Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.withAlpha(Theme.foreground, 0.08) }
}
