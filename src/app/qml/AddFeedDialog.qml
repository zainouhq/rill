import QtQuick
import Rill

Dialog {
    id: dlg
    title: "Add subscription"
    onOpened: { url.text = ""; name.text = ""; error.text = ""; url.focusInput() }
    function submit() {
        const u = url.text.trim()
        if (!dlg.open || !u) return
        // App.addFeed normalises the address (feed://, missing scheme) and refuses duplicates.
        if (App.addFeed(u, name.text.trim())) { App.toast("Subscribed"); dlg.close() }
        else error.text = "Already subscribed or invalid URL"
    }
    TextField { id: url; width: parent.width; placeholder: "Feed URL"; onAccepted: dlg.submit(); onTextChanged: error.text = "" }
    TextField { id: name; width: parent.width; placeholder: "Title (optional)"; onAccepted: dlg.submit() }
    Text { id: error; width: parent.width; color: Theme.red; font.family: Theme.fontFamily; font.pixelSize: Style.px(11); wrapMode: Text.WordWrap; visible: text !== "" }
    Row {
        spacing: 8; anchors.right: parent.right
        ToolButton { glyph: Icons.close; label: "Cancel (Esc)"; onClicked: dlg.close() }
        ToolButton { glyph: Icons.plus; label: "Add (Enter)"; active: true; onClicked: dlg.submit() }
    }
}
