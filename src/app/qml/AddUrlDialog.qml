import QtQuick
import Rill

Dialog {
    id: dlg
    title: "Save to Read Later"
    onOpened: { url.text = ""; url.focusInput() }
    function submit() { const u = url.text.trim(); if (!u) return; App.addReadLater(u); dlg.close() }
    TextField { id: url; width: parent.width; placeholder: "https://…"; onAccepted: dlg.submit() }
    Row {
        spacing: 8; anchors.right: parent.right
        ToolButton { glyph: Icons.close; label: "Cancel (Esc)"; onClicked: dlg.close() }
        ToolButton { glyph: Icons.bookmark; label: "Save (Enter)"; active: true; onClicked: dlg.submit() }
    }
}
