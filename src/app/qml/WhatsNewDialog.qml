import QtQuick
import Rill

// The changes in one or more versions, newest first.
Dialog {
    id: dlg
    property var changes: []                 // as in App.whatsNew
    title: "What's new"
    preferredWidth: 680
    function begin(list) { changes = list; show() }
    function openLink(link) { App.openInBrowser(App.whatsNew.address(link), false) }
    // Qt paints the links of Markdown dark blue in every theme, except where they are HTML.
    readonly property color linkColor: Style.readable(Theme.accent, Theme.darkBackground)
    function coloredLinks(markdown) {
        return markdown.replace(/\[([^\]]+)\]\(((?:[^()\s]|\([^()\s]*\))+)\)/g, `<a href="$2" style="color: ${linkColor}">$1</a>`)
    }
    readonly property real line: Math.ceil(Style.desktop.label.height) + 10
    Keys.onDownPressed: scrollBy(line)
    Keys.onUpPressed: scrollBy(-line)

    Repeater {
        model: dlg.changes
        Column {
            id: section
            required property var modelData
            required property int index
            width: parent.width
            spacing: 6
            topPadding: index ? 14 : 0
            Text {
                objectName: "changesVersion"
                width: parent.width
                text: "Rill " + section.modelData.version
                textFormat: Text.PlainText
                font: Style.desktop.title.font
                color: Theme.brightForeground
            }
            Rectangle { width: parent.width; height: 1; color: Style.divider }
            Text {
                id: text
                objectName: "changesText"
                width: parent.width
                text: dlg.coloredLinks(section.modelData.text)
                textFormat: Text.MarkdownText
                wrapMode: Text.Wrap
                font: Style.desktop.label.font
                color: dlg.bodyColor
                onLinkActivated: link => dlg.openLink(link)
                HoverHandler { cursorShape: text.hoveredLink ? Qt.PointingHandCursor : Qt.ArrowCursor }
            }
        }
    }
    buttons: [
        // Its links can be chosen with the keys there.
        Dialog.Action { objectName: "changesInBrowser"; glyph: "Open in browser"; label: glyph; onClicked: dlg.openLink("CHANGELOG.md") },
        Dialog.Action { glyph: "Close"; label: "Close (Esc)"; onClicked: dlg.close() }
    ]
}
