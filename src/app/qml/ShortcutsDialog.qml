import QtQuick
import Rill

// The "?" popup: every key binding, grouped, from KeyMap (Settings → Shortcuts lists the same).
Dialog {
    id: dlg
    title: "Keyboard shortcuts"
    Flickable {
        width: parent.width
        height: Math.min(contentHeight, dlg.height - 140)
        contentHeight: groups.height
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        Column {
            id: groups
            width: parent.width
            spacing: 14
            Repeater {
                model: KeyMap.groups
                Column {
                    required property var modelData
                    width: groups.width
                    spacing: 4
                    Text { text: modelData.title.toUpperCase(); color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: Style.px(11); font.bold: true; bottomPadding: 2 }
                    Repeater {
                        model: modelData.keys
                        Row {
                            required property var modelData
                            spacing: 12
                            Text { objectName: "shortcutKey"; width: Math.round(groups.width * 0.45); wrapMode: Text.Wrap; text: KeyMap.label(modelData[0]); textFormat: Text.PlainText; color: Theme.brightForeground; font.family: Theme.fontFamily; font.pixelSize: Style.px(12) }
                            Text { width: groups.width - Math.round(groups.width * 0.45) - 12; text: modelData[1]; textFormat: Text.PlainText; color: Theme.foreground; font.family: Theme.fontFamily; font.pixelSize: Style.px(12); wrapMode: Text.WordWrap }
                        }
                    }
                }
            }
        }
    }
}
