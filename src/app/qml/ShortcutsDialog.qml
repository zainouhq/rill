import QtQuick
import Rill

Dialog {
    id: dlg
    title: "Keyboard shortcuts"
    preferredWidth: 1100
    Keys.onDownPressed: scrollBy(Math.ceil(Style.desktop.label.height) + 10)
    Keys.onUpPressed: scrollBy(-Math.ceil(Style.desktop.label.height) - 10)

    component Label: Text {
        property color surface: Theme.darkBackground
        textFormat: Text.PlainText
        font: Style.desktop.label.font
        color: Style.readable(Theme.foreground, surface)
    }

    // "Ctrl+1 / Ctrl+2" or "/ or Ctrl+F" as key caps with the separators between them.
    component KeyCaps: Row {
        id: caps
        property string text
        property color surface: Theme.darkBackground
        spacing: 5
        Repeater {
            model: caps.text.split(/ (\/|or) /)      // keeps the separators, at the odd places
            Rectangle {
                id: cap
                required property int index
                required property string modelData
                readonly property bool isKey: index % 2 === 0
                height: Math.ceil(Style.desktop.label.height) + 6
                width: isKey ? Math.max(height, Math.ceil(face.implicitWidth) + 12) : face.implicitWidth
                radius: Math.min(5, Style.desktop.selectionRadius)
                color: isKey ? Theme.withAlpha(Theme.foreground, 0.08) : "transparent"
                border.width: isKey ? 1 : 0
                border.color: Theme.withAlpha(Theme.foreground, Style.borderAlpha)
                Label {
                    id: face
                    anchors.centerIn: parent
                    text: cap.modelData
                    color: Style.readable(cap.isKey ? Theme.brightForeground : Theme.darkForeground,
                                          Qt.tint(caps.surface, cap.color))
                }
            }
        }
    }

    // The popup and Settings use the same groups, order and platform key names.
    // Consecutive groups fill each column, so reading down and across keeps their order.
    component Groups: Row {
        id: groups
        property color surface: Theme.darkBackground      // what the groups are drawn on
        readonly property int columnCount: Math.max(1, Math.min(3, Math.floor((width + spacing) / (Style.fit(290) + spacing))))
        spacing: 40
        Repeater {
            model: groups.columnCount
            Column {
                id: column
                required property int index
                readonly property real share: KeyMap.groups.length / groups.columnCount
                width: Math.floor((groups.width - (groups.columnCount - 1) * groups.spacing) / groups.columnCount)
                spacing: 24
                Repeater {
                    model: KeyMap.groups.slice(Math.round(column.index * column.share), Math.round((column.index + 1) * column.share))
                    Column {
                        id: group
                        required property var modelData
                        width: parent.width
                        spacing: 6
                        Text {
                            objectName: "shortcutGroup"
                            width: parent.width
                            text: group.modelData.title
                            font: Style.desktop.title.font
                            color: Theme.brightForeground
                            wrapMode: Text.Wrap
                        }
                        Rectangle { width: parent.width; height: 1; color: Style.divider }
                        Repeater {
                            model: group.modelData.keys
                            Item {
                                id: binding
                                objectName: "shortcutRow"
                                required property var modelData
                                // Long keys at large type go under their description instead of squeezing it.
                                readonly property bool stacked: width - keys.width - 16 < Style.fit(96)
                                width: parent.width
                                height: stacked ? action.height + 4 + keys.height : Math.max(keys.height, action.y + action.height)
                                Accessible.role: Accessible.StaticText
                                Accessible.name: keys.text + ": " + action.text
                                Label {
                                    id: action
                                    surface: groups.surface
                                    objectName: "shortcutAction"
                                    y: binding.stacked ? 0 : 3        // on the caps' baseline
                                    width: binding.stacked ? binding.width : binding.width - keys.width - 16
                                    text: binding.modelData[1]
                                    wrapMode: Text.Wrap
                                }
                                KeyCaps {
                                    id: keys
                                    surface: groups.surface
                                    objectName: "shortcutKey"
                                    x: binding.stacked ? 0 : binding.width - width
                                    y: binding.stacked ? action.height + 4 : 0
                                    text: KeyMap.label(binding.modelData[0])
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    Groups { width: parent.width; topPadding: 6 }
    buttons: Dialog.Action { glyph: "Close"; label: "Close (Esc)"; onClicked: dlg.close() }
}
