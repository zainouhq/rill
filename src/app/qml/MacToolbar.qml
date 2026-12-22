import QtQuick
import Rill

// Keep the window decorated. AppKit owns the buttons and the entire draggable
// title strip. ApplicationWindow does not pad its header for safe areas.
Rectangle {
    id: bar
    required property real listLeft
    required property real readerLeft
    required property real sidebarRight      // where the sidebar ends while it covers the list
    required property bool sidebarShown
    required property bool listShown
    required property bool readerShown
    property alias refreshHost: refresh
    property alias listHost: list
    property alias articleHost: article
    signal sidebarRequested()

    color: Theme.background
    height: visible ? Math.max(54, Style.toolbarHeight) + SafeArea.margins.top : 0

    Item {
        id: controls
        anchors {
            fill: parent
            leftMargin: bar.SafeArea.margins.left
            topMargin: bar.SafeArea.margins.top
            rightMargin: bar.SafeArea.margins.right
        }
        Rectangle {
            id: navigation
            width: bar.listShown || bar.readerShown ? Math.max(80, bar.listLeft) : Math.min(bar.sidebarRight, parent.width)
            height: parent.height
            color: bar.sidebarShown ? Style.desktop.sidebarSurface : bar.color
            ToolButton {
                objectName: "toggleSidebar"
                anchors { right: refresh.left; rightMargin: 4; verticalCenter: parent.verticalCenter }
                width: 30; height: 30
                iconSource: Icons.sidebar
                label: (bar.sidebarShown ? "Hide sidebar" : "Show sidebar") + " (" + KeyMap.label("Ctrl+\\") + ")"
                Accessible.role: Accessible.CheckBox
                Accessible.checked: bar.sidebarShown
                Accessible.onToggleAction: Accessible.pressAction()
                onClicked: bar.sidebarRequested()
            }
            Item {
                id: refresh
                anchors { right: parent.right; rightMargin: 8; verticalCenter: parent.verticalCenter }
                width: 30; height: 30
            }
            Rectangle { anchors.right: parent.right; height: parent.height; width: 1; color: Style.divider; visible: bar.listLeft > 0 }
        }
        // The panes place their existing controls here. Keep the same instances
        // as the list query, article and exposed panes change.
        Item {
            id: list
            visible: bar.listShown
            anchors { left: navigation.right; right: article.left }
            height: parent.height
        }
        Item {
            id: article
            visible: bar.readerShown
            // A collapsed sidebar puts the navigation buttons over the list.
            // Let search share the available space with the nine article targets.
            x: !visible ? parent.width : !bar.listShown ? navigation.width
                : Math.max(bar.readerLeft, Math.min(navigation.width + Style.listMin, parent.width - Style.desktop.groupedToolbarMin))
            width: parent.width - x
            height: parent.height
            Rectangle { height: parent.height; width: 1; z: 1; color: Style.divider; visible: bar.listShown }
        }
    }
    Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Style.divider }
}
