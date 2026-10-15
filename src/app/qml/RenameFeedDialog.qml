import QtQuick
import Rill

Dialog {
    id: dlg
    property int feedId: 0
    title: "Rename subscription"
    onOpened: { name.text = feedId > 0 ? App.feedDetails(feedId).title ?? "" : ""; name.focusInput() }
    function submit() {
        const t = name.text.trim()
        if (!dlg.open || !t) return
        App.openFeedMenuAction(feedId, "rename:" + t)
        dlg.close()
    }
    TextField { id: name; width: parent.width; placeholder: "Title"; onAccepted: dlg.submit() }
    Row {
        spacing: 8; anchors.right: parent.right
        ToolButton { glyph: Icons.close; label: "Cancel (Esc)"; onClicked: dlg.close() }
        ToolButton { glyph: Icons.check; label: "Rename (Enter)"; active: true; onClicked: dlg.submit() }
    }
}
