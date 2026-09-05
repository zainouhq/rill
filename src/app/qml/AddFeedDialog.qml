import QtQuick
import Rill

Dialog {
    id: dlg
    title: "Add subscription"
    onOpened: { url.text = ""; name.text = ""; url.focusInput() }
    function submit() {
        const u = url.text.trim()
        if (!u) return
        if (App.addFeed(u, name.text.trim())) { App.toast("Subscribed"); dlg.close() }
        else App.toast("Already subscribed or invalid URL")
    }
    TextField { id: url; width: parent.width; placeholder: "Feed URL"; onAccepted: dlg.submit() }
    TextField { id: name; width: parent.width; placeholder: "Title (optional)"; onAccepted: dlg.submit() }
    Row {
        spacing: 8; anchors.right: parent.right
        ToolButton { glyph: Icons.close; label: "Cancel (Esc)"; onClicked: dlg.close() }
        ToolButton { glyph: Icons.plus; label: "Add (Enter)"; active: true; onClicked: dlg.submit() }
    }
}
