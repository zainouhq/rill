import QtQuick
import Rill

Dialog {
    id: dlg
    property string message: ""
    signal accepted()
    title: "Are you sure?"
    function accept() { if (!dlg.open) return; dlg.accepted(); dlg.close() }   // at most one accepted() per open
    Text { width: parent.width; text: dlg.message; textFormat: Text.PlainText; color: Theme.foreground; font.family: Theme.fontFamily; font.pixelSize: Style.px(13); wrapMode: Text.WordWrap }
    Row {
        spacing: 8; anchors.right: parent.right
        ToolButton { iconSource: Icons.close; label: "Cancel (Esc)"; onClicked: dlg.close() }
        ToolButton { iconSource: Icons.check; label: "Confirm (Enter)"; active: true; onClicked: dlg.accept() }
    }
    Keys.onReturnPressed: dlg.accept()
    Keys.onEnterPressed: dlg.accept()
}
