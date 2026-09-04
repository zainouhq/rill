import QtQuick
import Rill

Rectangle {
    id: pane
    color: Theme.background
    property bool paneFocused: false
    property int currentArticleId: 0
    signal articleActivated(int id)

    function activate(row) {
        if (row < 0 || row >= list.count) return
        list.currentIndex = row
        const id = App.articles.articleIdAt(row)
        if (id <= 0) return
        currentArticleId = id
        App.setRead(id, true)
        articleActivated(id)
    }
    function next() { activate(list.currentIndex + 1) }
    function previous() { activate(list.currentIndex - 1) }
    function toggleRead() { if (currentArticleId > 0) App.setRead(currentArticleId, !App.articleDetails(currentArticleId).isRead) }
    function toggleStar() { if (currentArticleId > 0) App.setStarred(currentArticleId, !App.articleDetails(currentArticleId).isStarred) }

    Connections { target: App; function onViewChanged() { list.currentIndex = -1; pane.currentArticleId = 0 } }

    FocusInset { active: pane.paneFocused }
    ListView {
        id: list
        anchors.fill: parent
        model: App.articles
        clip: true
        currentIndex: -1
        highlightMoveDuration: Style.d(Style.selectionMove)
        highlightResizeDuration: 0
        highlight: Rectangle { color: Theme.withAlpha(Theme.foreground, Style.fillSelected) }
        delegate: Item {
            required property int index
            required property var model
            width: ListView.view.width
            height: Style.rowHeight
            Rectangle { anchors.fill: parent; color: Theme.withAlpha(Theme.foreground, Style.fillHover); opacity: hover.hovered ? 1 : 0
                        Behavior on opacity { NumberAnimation { duration: Style.d(Style.hover) } } }
            HoverHandler { id: hover }
            Rectangle {
                width: 8; height: 8; x: 12; y: 16
                color: Theme.accent
                opacity: model.isRead ? 0 : 1
                scale: model.isRead ? 0.4 : 1
                Behavior on opacity { NumberAnimation { duration: Style.d(Style.dot); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.almostLinear } }
                Behavior on scale { NumberAnimation { duration: Style.d(Style.dot); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.almostLinear } }
            }
            Column {
                x: 28; y: 10; width: parent.width - 44; spacing: 3
                Row {
                    width: parent.width; spacing: 6
                    Text { text: model.feedTitle; color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: 11; elide: Text.ElideRight; width: parent.width - stamp.width - 6 }
                    Text { id: stamp; text: Style.relativeTime(model.publishedAt); color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: 11 }
                }
                Text { width: parent.width; text: model.title; color: model.isRead ? Theme.foreground : Theme.brightForeground; font.family: Theme.fontFamily; font.pixelSize: 13; wrapMode: Text.WordWrap; maximumLineCount: 2; elide: Text.ElideRight }
                Text { width: parent.width; text: model.summary; color: Theme.lightForeground; font.family: Theme.fontFamily; font.pixelSize: 11; elide: Text.ElideRight }
            }
            Text { anchors.right: parent.right; anchors.rightMargin: 10; y: 12; text: Icons.star; color: Theme.yellow; font.family: Theme.fontFamily; font.pixelSize: 11
                   opacity: model.isStarred ? 1 : 0; Behavior on opacity { NumberAnimation { duration: Style.d(Style.dot) } } }
            Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.withAlpha(Theme.foreground, 0.08) }
            TapHandler { onTapped: pane.activate(index) }
        }
    }
}
