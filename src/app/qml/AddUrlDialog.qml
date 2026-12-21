import QtQuick
import Rill

Dialog {
    id: dlg
    title: "Save to Read Later"
    onOpened: { url.text = ""; error.text = ""; url.focusInput() }
    function submit() {
        const u = url.text.trim()
        if (!dlg.open || !u) return
        let reason = ""; const why = m => reason = m             // App toasts the reason synchronously; show it here too
        App.toast.connect(why); const ok = App.addReadLater(u); App.toast.disconnect(why)
        if (ok === false) error.text = reason || "Could not save this address"   // stays open with the text intact
        else dlg.close()
    }
    TextField { id: url; width: parent.width; placeholder: "https://…"; onAccepted: dlg.submit(); onTextChanged: error.text = "" }
    Text { id: error; width: parent.width; color: Theme.red; font.family: Theme.fontFamily; font.pixelSize: Style.px(11); wrapMode: Text.WordWrap; visible: text !== "" }
    Row {
        spacing: 8; anchors.right: parent.right
        ToolButton { iconSource: Icons.close; label: "Cancel (Esc)"; onClicked: dlg.close() }
        ToolButton { iconSource: Icons.bookmark; label: "Save (Enter)"; active: true; onClicked: dlg.submit() }
    }
}
