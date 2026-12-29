import QtQuick
import Rill

Rectangle {
    id: pane
    color: Theme.darkerBackground
    property bool paneFocused: false
    property bool showLine: false            // Main.paneLine
    property alias currentRow: list.currentIndex
    function next() { if (list.currentIndex + 1 < list.count) { list.currentIndex++; select() } }
    function previous() { if (list.currentIndex > 0) { list.currentIndex--; select() } }
    signal accountSelected()                 // another one than before
    function select() {
        const id = App.accounts.data(App.accounts.index(list.currentIndex, 0), Qt.UserRole + 1)
        if (id === App.accountFilter) return
        App.accountFilter = id
        accountSelected()
    }
    // Taps and J/K assign currentIndex (dropping its binding), so resync it from the filter whenever either side moves.
    function sync() { list.currentIndex = Math.max(0, App.accounts.rowForAccount(App.accountFilter)) }
    Connections { target: App; function onAccountFilterChanged() { Qt.callLater(pane.sync) } }
    Connections {
        target: App.accounts
        function onModelReset() { Qt.callLater(pane.sync) }
        function onRowsInserted() { Qt.callLater(pane.sync) }
        function onRowsRemoved() { Qt.callLater(pane.sync) }
    }

    FocusInset { active: pane.showLine && pane.paneFocused && pane.activeFocus && !Style.focusedRowVisible(list) }
    Text { x: 12; y: 10; text: "ACCOUNTS"; color: Theme.darkForeground; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(11); font.bold: true }
    ListView {
        id: list
        anchors.fill: parent
        anchors.topMargin: Style.accountHeaderHeight
        model: App.accounts
        clip: true
        currentIndex: Math.max(0, App.accounts.rowForAccount(App.accountFilter))
        delegate: Rectangle {
            id: row
            required property int index
            required property var model
            width: ListView.view.width
            height: Style.sidebarRowHeight
            readonly property bool selected: index === list.currentIndex
            readonly property bool focused: selected && pane.paneFocused && pane.activeFocus
            readonly property color edge: Style.readable(Theme.accent, Qt.tint(pane.color, color), 3)
            radius: Style.desktop.selectionRadius
            border { width: Style.desktop.macOS && focused ? Style.desktop.focusWidth : 0; color: edge }
            color: selected ? Style.rowFill(true, focused, false)
                 : hover.hovered ? Theme.withAlpha(Theme.foreground, Style.fillHover) : "transparent"
            Behavior on color { ColorAnimation { duration: Style.d(Style.hover) } }
            FocusInset { rowEdge: true; active: row.focused; color: row.edge }
            HoverHandler { id: hover }
            Icon {
                id: accountIcon
                anchors.verticalCenter: parent.verticalCenter; x: 12
                source: model.kind === "all" ? Icons.users : model.kind === "readlater" ? Icons.bookmark
                      : model.kind === "local" ? Icons.rss : Icons.globe
                color: row.selected ? Theme.brightForeground : Theme.foreground
            }
            Text {
                anchors { left: accountIcon.right; leftMargin: 6; right: badge.left; rightMargin: 6; verticalCenter: parent.verticalCenter }
                text: model.name
                textFormat: Text.PlainText
                color: accountIcon.color
                font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(13)
                elide: Text.ElideRight
            }
            Badge { id: badge; anchors.right: parent.right; anchors.rightMargin: 10; anchors.verticalCenter: parent.verticalCenter; value: model.unreadCount }
            TapHandler { onTapped: { list.currentIndex = index; pane.select() } }
        }
    }
}
