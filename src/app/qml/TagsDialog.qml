import QtQuick
import Rill

// The open saved article's tags. Each change saves at once: a tag's button removes it; Enter adds
// the typed name, or the suggestion picked with Up/Down. A name no tag has yet creates the tag, and
// another spelling or case of an existing name adds that tag.
Dialog {
    id: dlg
    objectName: "tagsDialog"
    property var articleId: 0
    property string articleTitle: ""
    property var current: []                 // [{id, label}] on the article
    property var known: []                   // [{id, label, items}] every tag
    property int picked: -1                  // index into suggestions, -1 for the typed name
    readonly property var suggestions: {
        const typed = field.text.trim().toLowerCase()
        const on = current.map(t => String(t.id))
        return known.filter(t => on.indexOf(String(t.id)) < 0 && (!typed || t.label.toLowerCase().indexOf(typed) >= 0)).slice(0, 6)
    }
    title: "Tags"

    function begin(id) {
        const details = App.articleDetails(id)
        if (details.saved !== true) { App.toast("Tags are for Read Later. Save this article with L, then tag the saved copy there."); return }
        articleId = id
        articleTitle = details.title || ""
        error.text = ""
        field.text = ""
        picked = -1
        refresh()
        show()
        field.focusInput()
    }
    function refresh() {
        current = App.articleTags(articleId)
        known = App.tags()
    }
    function add() {
        if (!open) return
        const label = picked >= 0 && picked < suggestions.length ? suggestions[picked].label : field.text
        if (!label.trim()) return
        const result = App.tagArticle(articleId, label)
        if (result.error) { error.text = result.error; return }
        field.text = ""
        picked = -1
        refresh()
    }
    function remove(tag) {
        if (!open) return
        const failure = App.untagArticle(articleId, tag.id)
        if (failure) { error.text = failure; return }
        refresh()
        field.focusInput()
    }
    function pick(step) {
        const n = suggestions.length
        if (!n) return
        picked = picked < 0 ? (step > 0 ? 0 : n - 1) : picked + step
        if (picked >= n || picked < -1) picked = -1
    }
    // Renamed, merged or removed elsewhere while the editor is open.
    Connections { target: App; function onArticleDetailsChanged() { if (dlg.open) dlg.refresh() } }

    Text {
        width: parent.width
        visible: dlg.articleTitle !== ""
        text: dlg.articleTitle
        textFormat: Text.PlainText
        elide: Text.ElideRight
        color: Theme.foreground; font.family: Theme.fontFamily; font.pixelSize: Style.px(12)
    }
    Flow {
        width: parent.width
        spacing: 6
        Text {
            visible: dlg.current.length === 0
            text: "No tags yet."
            color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: Style.px(12)
        }
        Repeater {
            model: dlg.current
            delegate: Rectangle {
                id: chip
                objectName: "tagChip"
                required property var modelData
                readonly property string label: modelData.label
                width: Math.min(chipText.implicitWidth + remove.width + 14, parent.width)
                height: Style.fit(28)
                color: Theme.lighterBackground
                border.width: 1; border.color: Theme.withAlpha(Theme.foreground, Style.borderAlpha)
                Text {
                    id: chipText
                    anchors { left: parent.left; leftMargin: 8; verticalCenter: parent.verticalCenter }
                    width: Math.min(implicitWidth, chip.width - remove.width - 14)
                    elide: Text.ElideRight
                    text: chip.modelData.label
                    textFormat: Text.PlainText
                    color: Theme.brightForeground; font.family: Theme.fontFamily; font.pixelSize: Style.px(12)
                }
                ToolButton {
                    id: remove
                    objectName: "removeTag"
                    anchors { right: parent.right; verticalCenter: parent.verticalCenter }
                    height: parent.height
                    glyph: Icons.close
                    label: "Remove “" + chip.modelData.label + "”"
                    Accessible.name: label
                    onClicked: dlg.remove(chip.modelData)
                }
            }
        }
    }
    TextField {
        id: field
        objectName: "tagInput"
        width: parent.width
        placeholder: "Add a tag…"
        onAccepted: dlg.add()
        onTextChanged: { error.text = ""; dlg.picked = -1 }
        Keys.onDownPressed: dlg.pick(1)
        Keys.onUpPressed: dlg.pick(-1)
    }
    Column {
        width: parent.width
        visible: dlg.suggestions.length > 0
        Repeater {
            model: dlg.suggestions
            delegate: Rectangle {
                id: suggestion
                objectName: "tagSuggestion"
                required property int index
                required property var modelData
                width: parent.width
                height: Style.fit(26)
                color: index === dlg.picked ? Theme.selection : hover.hovered ? Theme.lighterBackground : "transparent"
                Text {
                    anchors { left: parent.left; right: count.left; leftMargin: 8; rightMargin: 8; verticalCenter: parent.verticalCenter }
                    text: suggestion.modelData.label
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    color: Theme.brightForeground; font.family: Theme.fontFamily; font.pixelSize: Style.px(12)
                }
                Text {
                    id: count
                    anchors { right: parent.right; rightMargin: 8; verticalCenter: parent.verticalCenter }
                    text: suggestion.modelData.items
                    color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: Style.px(11)
                }
                HoverHandler { id: hover }
                TapHandler { onTapped: { dlg.picked = suggestion.index; dlg.add(); field.focusInput() } }
            }
        }
    }
    Text {
        id: error
        objectName: "tagError"
        width: parent.width; visible: text !== ""
        color: Theme.red; font.family: Theme.fontFamily; font.pixelSize: Style.px(11)
        textFormat: Text.PlainText; wrapMode: Text.WordWrap
    }
    Row {
        spacing: 8; anchors.right: parent.right
        ToolButton { glyph: Icons.check; label: "Done (Esc)"; onClicked: dlg.close() }
        ToolButton { glyph: Icons.plus; label: "Add (Enter)"; active: true; enabled: field.text.trim() !== "" || dlg.picked >= 0; onClicked: dlg.add() }
    }
}
