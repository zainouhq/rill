import QtQuick
import Rill

// The Starred / Unread / All switch under the article list, as in Reeder: it decides what the
// sidebar and every list show. Bound to App.viewMode (0 All, 1 Unread, 2 Starred).
Rectangle {
    id: bar
    property alias starred: starredButton
    property alias unread: unreadButton
    property alias all: allButton
    height: 36
    color: Theme.background
    component ViewButton: ToolButton {
        width: 44
        Accessible.role: Accessible.RadioButton
        Accessible.checked: active
        Accessible.onToggleAction: Accessible.pressAction()
    }
    Rectangle { anchors.top: parent.top; width: parent.width; height: 1; color: Theme.withAlpha(Theme.foreground, Style.borderAlpha) }
    Row {
        anchors.centerIn: parent
        spacing: 4
        ViewButton { id: starredButton; iconSource: Icons.star; label: "Starred (" + KeyMap.label("Ctrl+1") + ")"; active: App.viewMode === 2; onClicked: App.viewMode = 2 }
        ViewButton { id: unreadButton; iconSource: Icons.circle; label: "Unread (" + KeyMap.label("Ctrl+2") + ")"; active: App.viewMode === 1; onClicked: App.viewMode = 1 }
        ViewButton { id: allButton; iconSource: Icons.list; label: "All (" + KeyMap.label("Ctrl+3") + ")"; active: App.viewMode === 0; onClicked: App.viewMode = 0 }
    }
}
