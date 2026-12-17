import QtQuick
import QtQuick.Controls.Basic as Controls
import Rill

Rectangle {
    id: pane
    color: Theme.darkBackground
    property bool paneFocused: false
    property alias currentRow: list.currentIndex
    readonly property bool menuOpen: feedMenu.opened             // the context menu keeps the arrow keys
    signal viewSelected(int viewKind, var itemId)
    signal manageRequested(int kind, var itemId, bool removing, var parentId)

    function manageCurrent(removing) {
        if (list.currentIndex >= 0 && (App.viewKind === 4 || App.viewKind === 5))
            manageRequested(App.viewKind, App.viewId, removing, 0)
    }
    function revealSelection() {
        syncSelection()
        const hidden = hiddenParentRow()
        if (hidden >= 0) App.selectView(4, roleAt(hidden, Qt.UserRole + 5))
        if (list.currentIndex >= 0) list.positionViewAtIndex(list.currentIndex, ListView.Contain)
    }

    function roleAt(row, role) { return App.sidebar.data(App.sidebar.index(row, 0), role) }
    function selectRow(row) {
        if (row < 0 || row >= list.count) return
        list.currentIndex = row
        const kind = roleAt(row, Qt.UserRole + 6), id = roleAt(row, Qt.UserRole + 5)
        if (kind < 0) return
        App.selectView(kind, id)
        viewSelected(kind, id)
    }
    // N continues after the collapsed ancestor hiding a feed or folder. P lands on it.
    function hiddenParentRow() {
        return list.currentIndex < 0 ? App.sidebar.hiddenParentRow(App.viewKind, App.viewId) : -1
    }
    function next() { const h = hiddenParentRow(), r = App.sidebar.nextSelectableRow(h >= 0 ? h : list.currentIndex, 1); if (r >= 0) selectRow(r) }
    function previous() { const h = hiddenParentRow(), r = h >= 0 ? h : App.sidebar.nextSelectableRow(list.currentIndex, -1); if (r >= 0) selectRow(r) }
    function toggleFolder() { if (roleAt(list.currentIndex, Qt.UserRole + 1) === "folder") App.sidebar.toggleFolder(roleAt(list.currentIndex, Qt.UserRole + 5)) }
    // Assigning always (not only when it differs) makes ListView apply its pending row changes first.
    function syncSelection() { list.currentIndex = App.sidebar.rowForView(App.viewKind, App.viewId) }   // -1 when hidden in a collapsed folder
    // A reset (every sync rebuilds the sidebar) would otherwise scroll it back to the top.
    property real _savedY: -1                   // >= 0 while a restore is pending, so back-to-back resets keep the first position
    function afterReset() {
        syncSelection(); list.forceLayout()
        if (_savedY < 0) return
        list.contentY = Math.max(list.originY, Math.min(_savedY, list.originY + list.contentHeight - list.height)); _savedY = -1
    }

    Connections { target: App; function onViewChanged() { pane.syncSelection() } }
    // Model change handlers are connected before ListView's own, so defer: syncing now would be shifted again by the view.
    Connections {
        target: App.sidebar
        function onModelAboutToBeReset() { if (pane._savedY < 0) pane._savedY = list.contentY }
        function onModelReset() { Qt.callLater(pane.afterReset) }
        function onRowsRemoved() { Qt.callLater(pane.syncSelection) }     // folder collapse can remove the currently-selected feed's row
        function onRowsInserted() { Qt.callLater(pane.syncSelection) }    // folder expand restores it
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
            onMenuRequested: function(x, y) {
                const isFeed = model.kind === "feed", d = isFeed ? App.feedDetails(model.itemId) : App.folderDetails(model.itemId)
                feedMenu.isFolder = model.kind === "folder"
                feedMenu.feedId = model.itemId; feedMenu.isFeed = isFeed; feedMenu.readerOn = d.alwaysReaderView === true; feedMenu.error = d.lastError ?? ""
                feedMenu.editable = isFeed ? d.editable === true : !!d.id
                feedMenu.popup()
            }
        }
    }
    component StyledItem: Controls.MenuItem {
        id: mi
        height: visible ? implicitHeight : 0
        property color textColor: highlighted ? Theme.brightForeground : Theme.foreground
        contentItem: Text { text: mi.text; textFormat: Text.PlainText; color: mi.textColor; font.family: Theme.fontFamily; font.pixelSize: Style.px(12); verticalAlignment: Text.AlignVCenter; leftPadding: 10; elide: Text.ElideRight }
        background: Rectangle { implicitHeight: 28; color: Theme.foreground; opacity: mi.highlighted ? Style.fillHover : 0 }
    }
    Controls.Menu {
        id: feedMenu
        property var feedId: 0
        property bool isFeed: false
        property bool isFolder: false
        property bool readerOn: false
        property bool editable: false
        property string error: ""
        background: Rectangle { implicitWidth: 220; color: Theme.darkBackground; border.width: 1; border.color: Theme.withAlpha(Theme.foreground, Style.borderAlpha) }
        StyledItem { text: feedMenu.error; visible: feedMenu.isFeed && feedMenu.error !== ""; enabled: false; implicitWidth: 220; textColor: Theme.red }
        StyledItem { text: feedMenu.error !== "" ? "Retry now" : "Refresh"; visible: feedMenu.isFeed; onTriggered: App.openFeedMenuAction(feedMenu.feedId, "refresh") }
        StyledItem { text: feedMenu.readerOn ? "Stop using Reader View" : "Always use Reader View"; visible: feedMenu.isFeed
                     onTriggered: App.openFeedMenuAction(feedMenu.feedId, feedMenu.readerOn ? "reader:off" : "reader:on") }
        StyledItem {
            text: feedMenu.isFeed ? "Edit subscription…" : "Edit folder…"
            visible: feedMenu.editable
            onTriggered: pane.manageRequested(feedMenu.isFeed ? 5 : 4, feedMenu.feedId, false, 0)
        }
        StyledItem {
            text: feedMenu.isFolder ? "New subfolder…" : "New folder…"
            visible: feedMenu.editable || (!feedMenu.isFeed && !feedMenu.isFolder)
            onTriggered: pane.manageRequested(4, 0, false, feedMenu.isFolder ? feedMenu.feedId : 0)
        }
        StyledItem {
            text: feedMenu.isFeed ? "Remove subscription…" : "Remove folder…"
            visible: feedMenu.editable
            onTriggered: {
                if (feedMenu.isFeed) App.openFeedMenuAction(feedMenu.feedId, "remove")
                else pane.manageRequested(4, feedMenu.feedId, true, 0)
            }
        }
        StyledItem { text: "Collapse / expand"; visible: feedMenu.isFolder; onTriggered: App.sidebar.toggleFolder(feedMenu.feedId) }
    }
}
