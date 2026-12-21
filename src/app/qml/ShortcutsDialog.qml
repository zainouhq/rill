import QtQuick
import Rill

Dialog {
    id: dlg
    title: "Keyboard shortcuts"
    Keys.onDownPressed: scrollBy(Math.ceil(Style.desktop.label.height) + 10)
    Keys.onUpPressed: scrollBy(-Math.ceil(Style.desktop.label.height) - 10)

    // The popup and Settings use the same groups, order and platform key names.
    component Groups: Column {
        id: groups
        spacing: 20
        Repeater {
            model: KeyMap.groups
            Column {
                id: group
                required property var modelData
                width: parent.width
                spacing: 8
                Text {
                    objectName: "shortcutGroup"
                    width: parent.width
                    text: group.modelData.title
                    font: Style.desktop.title.font
                    color: Theme.brightForeground
                    wrapMode: Text.Wrap
                }
                Repeater {
                    model: group.modelData.keys
                    Grid {
                        id: binding
                        required property var modelData
                        width: parent.width
                        columns: width < Style.fit(360) ? 1 : 2
                        columnSpacing: 12
                        rowSpacing: 2
                        Text {
                            id: key
                            objectName: "shortcutKey"
                            width: binding.columns === 1 ? binding.width : Math.round(binding.width * 0.41)
                            text: KeyMap.label(binding.modelData[0])
                            textFormat: Text.PlainText
                            wrapMode: Text.Wrap
                            color: Theme.brightForeground
                            font: Style.desktop.label.font
                        }
                        Text {
                            width: binding.columns === 1 ? binding.width : binding.width - key.width - binding.columnSpacing
                            text: binding.modelData[1]
                            textFormat: Text.PlainText
                            wrapMode: Text.Wrap
                            color: Theme.foreground
                            font: Style.desktop.label.font
                        }
                    }
                }
            }
        }
    }

    Groups { width: parent.width }
    Dialog.Action { anchors.right: parent.right; glyph: "Close"; label: "Close (Esc)"; onClicked: dlg.close() }
}
