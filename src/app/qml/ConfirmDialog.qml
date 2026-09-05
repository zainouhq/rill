import QtQuick
import Rill

Dialog {
    id: dlg
    property string message: ""
    property int pendingRemove: 0
    signal accepted()
    title: "Are you sure?"
    Text { width: parent.width; text: dlg.message; color: Theme.foreground; font.family: Theme.fontFamily; font.pixelSize: 13; wrapMode: Text.WordWrap }
    Row {
        spacing: 8; anchors.right: parent.right
        ToolButton { glyph: Icons.close; label: "Cancel (Esc)"; onClicked: dlg.close() }
        ToolButton { glyph: Icons.check; label: "Confirm (Enter)"; active: true; onClicked: { dlg.accepted(); dlg.close() } }
    }
    Keys.onReturnPressed: { dlg.accepted(); dlg.close() }
    Keys.onEnterPressed: { dlg.accepted(); dlg.close() }
}
