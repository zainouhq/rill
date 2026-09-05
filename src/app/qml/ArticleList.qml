import QtQuick
import Rill

Rectangle {
    id: pane
    color: Theme.background
    property bool paneFocused: false
    property int currentArticleId: 0
    property alias searchOpen: search.open
    property alias searchText: search.text
    signal articleActivated(int id)

    // Stack mode: drag from the left edge to pop. Main.qml binds x: paneX + dragOffset.
    property bool stackMode: false
    property real dragOffset: 0
    property bool dragging: edgeDrag.active
    signal popRequested()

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
    function nextUnread() { const r = App.articles.nextUnreadRow(list.currentIndex); if (r >= 0) activate(r) }
    function toggleRead() { if (currentArticleId > 0) App.setRead(currentArticleId, !App.articleDetails(currentArticleId).isRead) }
    function toggleStar() { if (currentArticleId > 0) App.setStarred(currentArticleId, !App.articleDetails(currentArticleId).isStarred) }
    function clearRead() { App.articles.clearRead(); list.currentIndex = App.articles.rowForArticle(pane.currentArticleId) }
    function focusSearch() { search.open = true; search.focusInput() }
    function closeSearch() { search.text = ""; search.open = false; App.articles.searchQuery = "" }

    Connections { target: App; function onViewChanged() { list.currentIndex = -1; pane.currentArticleId = 0; if (search.open) pane.closeSearch() } }
    // A store bulk (e.g. sync applying a batch) resets the model out from under whatever row was
    // selected; re-find the still-open article by id rather than leaving currentIndex stale or
    // snapping back to -1.
    Connections { target: App.articles; function onModelReset() { list.currentIndex = App.articles.rowForArticle(pane.currentArticleId) } }

    FocusInset { active: pane.paneFocused }
    Item {
        anchors { left: parent.left; top: parent.top; bottom: parent.bottom }
        width: 24
        z: 20
        enabled: pane.stackMode
        // In stack mode the left 24 px is the reserved back-swipe zone (iOS/Reeder convention);
        // grabPermissions keeps ArticleRow's own swipe DragHandler from stealing this grab.
        DragHandler {
            id: edgeDrag
            target: null
            grabPermissions: PointerHandler.TakeOverForbidden
            xAxis.enabled: true; yAxis.enabled: false
            onTranslationChanged: if (active) pane.dragOffset = Math.max(0, translation.x)
            onActiveChanged: if (!active) { const pop = pane.dragOffset > 80; pane.dragOffset = 0; if (pop) pane.popRequested() }
        }
    }
    SearchField {
        id: search
        anchors { left: parent.left; right: parent.right; top: parent.top }
        onTextChanged: App.articles.searchQuery = text
        onDismissed: pane.closeSearch()
    }
    PullIndicator {
        id: pull
        anchors { left: parent.left; right: parent.right; top: search.bottom }
        progress: list.contentY < 0 ? Math.min(1, -list.contentY / 80) : 0
        spinning: App.syncing
        visible: progress > 0 || spinning
    }
    ListView {
        id: list
        anchors { left: parent.left; right: parent.right; top: search.bottom; bottom: parent.bottom }
        model: App.articles
        clip: true
        currentIndex: -1
        boundsBehavior: Flickable.DragOverBounds
        highlightMoveDuration: Style.d(Style.selectionMove)
        highlightResizeDuration: 0
        highlight: Rectangle { color: "transparent" }
        remove: Transition { SequentialAnimation { PauseAnimation { duration: Style.d(Style.clearStagger) * Math.min(20, ViewTransition.index) }
                                                   ParallelAnimation { NumberAnimation { property: "opacity"; to: 0; duration: Style.d(Style.clearRow); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeInOutCubic }
                                                                       NumberAnimation { property: "height"; to: 0; duration: Style.d(Style.clearRow); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeInOutCubic } } } }
        displaced: Transition { NumberAnimation { properties: "y"; duration: Style.d(Style.clearRow); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeInOutCubic } }
        delegate: ArticleRow {
            width: ListView.view.width
            selected: ListView.isCurrentItem
            onActivated: pane.activate(index)
            onReadToggled: App.setRead(model.articleId, !model.isRead)
            onStarToggled: App.setStarred(model.articleId, !model.isStarred)
        }
        onDragEnded: if (contentY < -80) App.refresh()

        // Mark as read on scroll: rows fully above the viewport, computed from fixed row
        // height (delegates for scrolled-past rows are recycled, so itemAtIndex(i) would
        // return null for exactly the rows this needs to inspect), debounced.
        onContentYChanged: scrollMark.restart()
        Timer {
            id: scrollMark
            interval: 500
            onTriggered: {
                const passed = Math.max(0, Math.min(list.count, Math.floor((list.contentY - list.originY) / Style.rowHeight)))
                for (let i = 0; i < passed; ++i) {
                    if (!App.articles.isReadAt(i) && App.markReadOnScroll(App.articles.accountIdAt(i))) App.setRead(App.articles.articleIdAt(i), true)
                }
            }
        }
    }
    Text {
        anchors.centerIn: parent
        visible: list.count === 0
        text: search.open && search.text ? "No matches" : "Nothing here"
        color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: 13
    }
}
