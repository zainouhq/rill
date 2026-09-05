import QtQuick
import QtQuick.Controls.Basic as Controls
import Rill

Rectangle {
    id: pane
    color: Theme.darkBackground
    property bool paneFocused: false
    property alias currentRow: list.currentIndex
    signal viewSelected(int viewKind, int itemId)
    signal renameRequested(int feedId)

    function roleAt(row, role) { return App.sidebar.data(App.sidebar.index(row, 0), role) }
    function selectRow(row) {
        if (row < 0 || row >= list.count) return
        list.currentIndex = row
        const kind = roleAt(row, Qt.UserRole + 6), id = roleAt(row, Qt.UserRole + 5)
        if (kind < 0) return
        App.selectView(kind, id)
        viewSelected(kind, id)
    }
    function next() { const r = App.sidebar.nextSelectableRow(list.currentIndex, 1); if (r >= 0) selectRow(r) }
    function previous() { const r = App.sidebar.nextSelectableRow(list.currentIndex, -1); if (r >= 0) selectRow(r) }
    function toggleFolder() { if (roleAt(list.currentIndex, Qt.UserRole + 1) === "folder") App.sidebar.toggleFolder(roleAt(list.currentIndex, Qt.UserRole + 5)) }
    function syncSelection() {
        const r = App.sidebar.rowForView(App.viewKind, App.viewId)
        if (r !== list.currentIndex) list.currentIndex = r    // -1 when the current view's row is hidden inside a collapsed folder
    }

    Connections { target: App; function onViewChanged() { pane.syncSelection() } }
    Connections {
        target: App.sidebar
        function onModelReset() { pane.syncSelection() }
        function onRowsRemoved() { pane.syncSelection() }     // folder collapse can remove the currently-selected feed's row
        function onRowsInserted() { pane.syncSelection() }    // folder expand restores it
    }

    FocusInset { active: pane.paneFocused }
    ListView {
        id: list
        anchors.fill: parent
        anchors.topMargin: 8
        model: App.sidebar
        clip: true
        currentIndex: -1
        highlightMoveDuration: Style.d(Style.selectionMove)
        highlightResizeDuration: 0
        highlight: Rectangle { color: Theme.withAlpha(Theme.foreground, Style.fillSelected) }
        add: Transition { NumberAnimation { properties: "opacity"; from: 0; to: 1; duration: Style.d(Style.folder); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.almostLinear } }
        remove: Transition { NumberAnimation { properties: "opacity"; to: 0; duration: Style.d(Style.fade) } }
        displaced: Transition { NumberAnimation { properties: "y"; duration: Style.d(Style.folder); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeInOutCubic } }
        delegate: SidebarRow {
            width: ListView.view.width
            selected: false
            onActivated: pane.selectRow(index)
            onToggled: App.sidebar.toggleFolder(model.itemId)
            onMenuRequested: function(x, y) { menu.feedId = model.itemId; menu.isFeed = model.kind === "feed"; menu.readerOn = model.kind === "feed" && App.feedDetails(model.itemId).alwaysReaderView; menu.popup() }
        }
    }
    component StyledItem: Controls.MenuItem {
        id: mi
        height: visible ? implicitHeight : 0
        contentItem: Text { text: mi.text; color: mi.highlighted ? Theme.brightForeground : Theme.foreground; font.family: Theme.fontFamily; font.pixelSize: 12; verticalAlignment: Text.AlignVCenter; leftPadding: 10 }
        background: Rectangle { implicitHeight: 28; color: Theme.foreground; opacity: mi.highlighted ? Style.fillHover : 0 }
    }
    Controls.Menu {
        id: menu
        property int feedId: 0
        property bool isFeed: false
        property bool readerOn: false
        background: Rectangle { implicitWidth: 220; color: Theme.darkBackground; border.width: 1; border.color: Theme.withAlpha(Theme.foreground, Style.borderAlpha) }
        StyledItem { text: "Refresh"; visible: menu.isFeed; onTriggered: App.openFeedMenuAction(menu.feedId, "refresh") }
        StyledItem { text: menu.readerOn ? "Stop using Reader View" : "Always use Reader View"; visible: menu.isFeed
                     onTriggered: App.openFeedMenuAction(menu.feedId, menu.readerOn ? "reader:off" : "reader:on") }
        StyledItem { text: "Rename…"; visible: menu.isFeed; onTriggered: pane.renameRequested(menu.feedId) }
        StyledItem { text: "Remove subscription"; visible: menu.isFeed; onTriggered: App.openFeedMenuAction(menu.feedId, "remove") }
        StyledItem { text: "Collapse / expand"; visible: !menu.isFeed; onTriggered: App.sidebar.toggleFolder(menu.feedId) }
    }
}
