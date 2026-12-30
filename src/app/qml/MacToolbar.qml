import QtQuick
import Rill

// AppKit keeps the window controls. Share their row when the commands fit,
// otherwise place the commands below the system inset.
Rectangle {
    id: bar
    objectName: "macToolbar"
    property var doubleClickAction: () => MacTitleBar.doubleClickAction()
    required property real listLeft
    required property real readerLeft
    required property real sidebarRight      // where the sidebar ends while it covers the list
    required property bool sidebarShown
    required property bool listShown
    required property bool readerShown
    property bool settingsOpen: false
    property alias navigation: navigation
    property alias refreshHost: refresh
    property alias listHost: list
    property alias articleHost: article
    signal sidebarRequested()

    color: Theme.background
    readonly property int windowButtons: 88
    readonly property int navigationWidth: 80
    readonly property bool sharedRow: SafeArea.margins.top <= 36
        && width - SafeArea.margins.left - SafeArea.margins.right >= windowButtons + navigationWidth
           + (readerShown ? Style.desktop.groupedToolbarMin : 0) + (listShown ? 200 : 0)
    readonly property real topInset: sharedRow ? 0 : SafeArea.margins.top
    height: visible ? Math.max(52, Style.toolbarHeight) + topInset : 0

    // Only the blank toolbar: a DragHandler would also take presses that belong to its buttons.
    // AppKit gets the drag once the pointer moves, so that a double-click arrives here.
    MouseArea {
        objectName: "windowDrag"
        property bool moved: false
        property point origin
        anchors.fill: parent
        onPressed: function(mouse) { moved = false; origin = Qt.point(mouse.x, mouse.y) }
        onPositionChanged: function(mouse) {
            if (moved || Math.max(Math.abs(mouse.x - origin.x), Math.abs(mouse.y - origin.y)) < Application.styleHints.startDragDistance) return
            moved = true
            bar.Window.window.startSystemMove()
            // AppKit may not tell when the drag ends. Hiding lets go of the pointer, or the next click is lost.
            visible = false
            visible = true
        }
        onDoubleClicked: {
            // The button is still down while the window changes its size, which leaves `origin` far from the pointer.
            // The next point of movement would drag the enlarged window, and AppKit would no longer shrink it.
            moved = true
            const win = bar.Window.window
            if (win.visibility !== Window.Windowed && win.visibility !== Window.Maximized) return
            const action = bar.doubleClickAction()
            if (action === "Minimize") win.showMinimized()
            else if (action === "Fill" || action === "Maximize") {
                if (action === "Fill" && MacTitleBar.fill(win)) return
                // macOS calls its Zoom preference "Maximize". Qt uses NSWindow.zoom for it.
                if (win.visibility === Window.Maximized) win.showNormal()
                else win.showMaximized()
            }
        }
    }

    Item {
        id: controls
        visible: !bar.settingsOpen
        anchors {
            fill: parent
            leftMargin: bar.SafeArea.margins.left
            topMargin: bar.topInset
            rightMargin: bar.SafeArea.margins.right
        }
        Rectangle {
            id: navigation
            width: bar.listShown || bar.readerShown
                ? Math.max(bar.navigationWidth + (bar.sharedRow ? bar.windowButtons : 0), bar.listLeft - parent.x)
                : Math.min(bar.sidebarRight, parent.width)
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
                : Math.max(bar.readerLeft - parent.x, Math.min(navigation.width + Style.listMin, parent.width - Style.desktop.groupedToolbarMin))
            width: parent.width - x
            height: parent.height
        }
    }
}
