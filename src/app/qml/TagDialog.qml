import QtQuick
import Rill

// Renames or deletes a Read Later tag from the sidebar. Renaming it to another tag's name, in any
// case or spacing, asks to merge the two instead. No article is ever deleted.
Dialog {
    id: dlg
    objectName: "tagDialog"
    property var tagId: 0
    property bool removing: false
    property var details: ({})
    property var mergeInto: 0                 // the tag the typed name belongs to, once a rename named it
    property string mergeLabel: ""
    readonly property string items: (details.items || 0) === 1 ? "1 saved article" : (details.items || 0) + " saved articles"
    title: removing ? "Delete tag?" : mergeInto ? "Merge tags?" : "Rename tag"

    function begin(id, remove) {
        const found = App.tagDetails(id)
        if (!found.id) return
        details = found
        tagId = id
        removing = remove
        mergeInto = 0
        mergeLabel = ""
        error.text = ""
        name.text = found.label
        show()
        if (remove) confirm.forceActiveFocus()
        else name.focusInput()
    }
    function submit() {
        if (!open) return
        if (removing) {
            if (App.removeTag(tagId)) close()
            else error.text = "Could not delete the tag."
            return
        }
        if (mergeInto) {
            if (App.mergeTags(tagId, mergeInto)) close()
            else error.text = "Could not merge the tags."
            return
        }
        const result = App.renameTag(tagId, name.text)
        if (result.conflictId) { mergeInto = result.conflictId; mergeLabel = result.conflictLabel; confirm.forceActiveFocus(); return }
        if (result.error) { error.text = result.error; return }
        close()
    }

    TextField {
        id: name
        objectName: "tagName"
        width: parent.width
        visible: !dlg.removing
        placeholder: "Tag name"
        onAccepted: dlg.submit()
        onTextChanged: { error.text = ""; dlg.mergeInto = 0 }
    }
    Text {
        objectName: "tagMessage"
        width: parent.width
        visible: text !== ""
        text: dlg.removing ? "“" + (dlg.details.label || "") + "” comes off " + dlg.items + ". The articles stay in Read Later."
            : dlg.mergeInto ? "A tag named “" + dlg.mergeLabel + "” already exists. Merge “" + (dlg.details.label || "") + "” into it? Its "
                              + dlg.items + " move to “" + dlg.mergeLabel + "”. No article is deleted."
            : ""
        textFormat: Text.PlainText
        color: Theme.foreground; font.family: Theme.fontFamily; font.pixelSize: Style.px(13); wrapMode: Text.WordWrap
    }
    Text {
        id: error
        width: parent.width; visible: text !== ""
        color: Theme.red; font.family: Theme.fontFamily; font.pixelSize: Style.px(11)
        textFormat: Text.PlainText; wrapMode: Text.WordWrap
    }
    Row {
        spacing: 8; anchors.right: parent.right
        ToolButton { glyph: Icons.close; label: "Cancel (Esc)"; onClicked: dlg.close() }
        ToolButton {
            id: confirm
            objectName: "tagConfirm"
            glyph: dlg.removing ? Icons.trash : Icons.check
            label: dlg.removing ? "Delete (Enter)" : dlg.mergeInto ? "Merge (Enter)" : "Rename (Enter)"
            active: true
            onClicked: dlg.submit()
        }
    }
}
