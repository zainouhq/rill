import QtQuick
import Rill

Rectangle {
    id: pane
    color: Theme.darkBackground
    property bool paneFocused: false
    property alias currentRow: list.currentIndex
    signal viewSelected(int viewKind, int itemId)

    function selectRow(row) {
        if (row < 0 || row >= list.count) return
        list.currentIndex = row
        const kind = App.sidebar.data(App.sidebar.index(row, 0), Qt.UserRole + 6)   // viewKind
        const id = App.sidebar.data(App.sidebar.index(row, 0), Qt.UserRole + 5)     // itemId
        if (kind < 0) return
        App.selectView(kind, id)
        viewSelected(kind, id)
    }
    function next() { const r = App.sidebar.nextSelectableRow(list.currentIndex, 1); if (r >= 0) selectRow(r) }
    function previous() { const r = App.sidebar.nextSelectableRow(list.currentIndex, -1); if (r >= 0) selectRow(r) }
    function toggleFolder() {
        const kind = App.sidebar.data(App.sidebar.index(list.currentIndex, 0), Qt.UserRole + 1)
        if (kind === "folder") App.sidebar.toggleFolder(App.sidebar.data(App.sidebar.index(list.currentIndex, 0), Qt.UserRole + 5))
    }

    FocusInset { active: pane.paneFocused }
    ListView {
        id: list
        anchors.fill: parent
        anchors.topMargin: 8
        model: App.sidebar
        clip: true
        highlightMoveDuration: Style.d(Style.selectionMove)
        highlightResizeDuration: 0
        highlight: Rectangle { color: Theme.withAlpha(Theme.foreground, Style.fillSelected) }
        delegate: Item {
            required property int index
            required property var model
            width: ListView.view.width
            height: model.kind === "account" ? Style.accountHeaderHeight : Style.sidebarRowHeight
            Rectangle { anchors.fill: parent; color: Theme.withAlpha(Theme.foreground, Style.fillHover); opacity: hover.hovered && model.viewKind >= 0 ? 1 : 0
                        Behavior on opacity { NumberAnimation { duration: Style.d(Style.hover) } } }
            HoverHandler { id: hover }
            Text {
                anchors.verticalCenter: parent.verticalCenter
                x: 12 + model.depth * 14
                width: parent.width - x - 48
                elide: Text.ElideRight
                text: model.kind === "folder" ? (model.expanded ? Icons.folderOpen : Icons.folder) + "  " + model.title
                    : model.kind === "feed" ? (model.hasError ? Icons.warning : Icons.rss) + "  " + model.title
                    : model.title
                color: model.kind === "account" ? Theme.darkForeground
                     : model.hasError ? Theme.red
                     : model.unreadCount > 0 ? Theme.brightForeground : Theme.foreground
                font.family: Theme.fontFamily
                font.pixelSize: model.kind === "account" ? 11 : 13
                font.bold: model.kind === "account"
                font.capitalization: model.kind === "account" ? Font.AllUppercase : Font.MixedCase
            }
            Badge { anchors.right: parent.right; anchors.rightMargin: 10; anchors.verticalCenter: parent.verticalCenter; value: model.unreadCount; visible: model.kind !== "account" }
            TapHandler { enabled: model.viewKind >= 0; onTapped: pane.selectRow(index) }
        }
    }
}
