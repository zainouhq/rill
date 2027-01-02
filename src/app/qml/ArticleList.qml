pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic as Controls
import Rill

Rectangle {
    id: pane
    color: Theme.background
    property bool paneFocused: false
    property bool showLine: false            // Main.paneLine
    property Item headerHost
    readonly property Item firstControl: search.open ? search.inputControl : openSearch
    readonly property bool searchFocused: search.hasFocus
    readonly property int rowHeight: Style.rowHeight
    signal searchRequested()
    // Marking everything in the view as read asks in the header first.
    property alias markAllQuestion: question
    property alias markAllButton: markAll
    signal markAllRequested()
    // The sidebar can hide an entire library in Unread or Starred. A search
    // within that view still has its own recovery action.
    readonly property string emptyKind: {
        if (list.count) return ""
        if (App.articles.loadFailed) return "loadFailed"
        if (App.articles.searchQuery.trim()) return "noMatches"
        if (App.viewMode === 2) return "noStarred"
        // All and Today cannot be finished or empty before the server has sent anything.
        if (App.awaitingFirstSync && (App.viewKind === 3 || App.viewKind === 6)) return App.syncing ? "firstSync" : "notSynced"
        if (App.viewMode === 1) return "caughtUp"
        if (App.accountFilter) return "emptyAccount"
        if (App.viewKind === 2) return "noSaved"
        return "emptyView"
    }
    property bool paneExposed: true
    readonly property bool trackScroll: visible && paneExposed
    onTrackScrollChanged: {
        if (trackScroll) Qt.callLater(list.noteViewport)
        else {
            list.cancelFlick()
            scrollMark.stop()
            App.resetVisibleRows()
        }
    }
    property var currentArticleId: 0
    onCurrentArticleIdChanged: App.articles.setCurrentArticle(currentArticleId)
    // The article the reading pane shows. A view change clears the selection above and leaves this one open.
    property var openArticleId: currentArticleId
    property alias searchOpen: search.open
    property alias searchText: search.text
    property alias viewSwitch: viewSwitch
    readonly property int currentIndex: list.currentIndex
    signal articleActivated(var id)
    signal deleteRequested(var id)
    signal focusRequested()
    readonly property bool menuOpen: articleMenu.opened       // the context menu keeps the keys
    property alias contextMenu: articleMenu

    // Stack mode: drag from the left edge to pop. Main.qml binds x: paneX + dragOffset.
    property bool stackMode: false
    property real dragOffset: 0
    property bool dragging: edgeDrag.active
    signal popRequested()

    function holdPosition(id, offset) {
        pane.scrollAnchor = { id: id, offset: offset, held: true }
        Qt.callLater(list.restoreAnchor)
    }
    // A frame can come before callLater, often on macOS, and would show the rows shifted. Its rows are laid out
    // here but not drawn yet. A reflow restores its own anchor.
    Connections {
        target: pane.Window.window
        enabled: !!pane.scrollAnchor && !!pane.scrollAnchor.held
        function onAfterAnimating() { list.restoreAnchor() }
    }
    function navigationRow(forward) {
        const previousIndex = list.currentIndex
        const row = App.articles.navigationRow(previousIndex, forward !== false)
        if (row >= 0 && row < list.count && row !== previousIndex) holdPosition(currentArticleId, 0)
        return row
    }
    function activate(row) {
        if (row < 0 || row >= list.count) return
        list.currentIndex = row
        const id = App.articles.articleIdAt(row)
        if (id <= 0) return
        // A prepend or a jump to another page should only expose the final selection.
        if (pane.scrollAnchor) holdPosition(id, 0)
        currentArticleId = id
        App.setRead(id, true)
        articleActivated(id)
    }
    // Past either end of a feed or folder comes the next one, first with no article open (App.articles.stop), so
    // nothing in it is read by accident. The next step opens its first or last article.
    property bool steppingView: false
    signal stopped()
    function stepView(forward) {
        if (search.open) return
        steppingView = true
        const opened = App.openAdjacentView(forward)
        steppingView = false
        if (!opened) return
        // Jump directly to the tail before read-on-scroll records a viewport.
        if (!forward) holdPosition(App.articles.articleIdAt(list.count - 1), 0)
        stopped()
    }
    function next() {
        const row = navigationRow() + 1
        App.articles.ensureRow(row)
        if (row >= list.count) stepView(true)
        else activate(row)
    }
    function previous() {
        const row = navigationRow(false)
        const target = row === 0 ? App.articles.fetchNewer() - 1 : row - 1
        if (target < 0) stepView(false)
        else activate(target)
    }
    // Select an article chosen outside the list (rill open), in the view that already shows it. An article on a
    // page the list has not loaded stays unselected until a reset finds it; the article pane shows it anyway.
    function select(id) {
        currentArticleId = id
        list.currentIndex = App.articles.rowForArticle(id)
        if (list.currentIndex >= 0) list.positionViewAtIndex(list.currentIndex, ListView.Contain)
    }
    // The article to select once `id` is gone: the one below it, or above it at the end of the list.
    function neighborOf(id) {
        let row = App.articles.rowForArticle(id), below = row + 1
        if (row < 0) {
            // The open article, on a page the list has not loaded.
            const selected = currentArticleId
            currentArticleId = id
            row = App.articles.navigationRow(-1, false)
            below = row + 1
            if (row < 0 || String(App.articles.articleIdAt(row)) !== String(id)) {
                // Read, and gone from Unread since. Only these views list every saved article, so only here did it
                // have a place. That can be past the loaded rows.
                const had = App.viewMode === 1 && !search.text && (App.viewKind === 2 || (App.viewKind === 3 && !App.accountFilter))
                for (let seen = -1; had && row < 0 && seen !== list.count; row = App.articles.navigationRow(-1, false)) {
                    seen = list.count
                    App.articles.ensureRow(seen)
                }
                if (!had || row < 0) { currentArticleId = selected; return 0 }
                below = row
            }
        }
        App.articles.ensureRow(below)
        if (below < list.count) return App.articles.articleIdAt(below)
        if (row === 0) row = App.articles.fetchNewer()
        return row > 0 ? App.articles.articleIdAt(row - 1) : 0
    }
    // The context menu of the article at `row`, under the pointer (x, y in the row) or, from the keyboard, under the
    // row. It acts on that article whatever is selected when an item is chosen.
    function openMenu(row, item, x, y) {
        if (row < 0 || row >= list.count) return false
        const d = App.articleMenu(App.articles.articleIdAt(row))
        if (!d.id) return false
        articleMenu.articleId = d.id
        articleMenu.feedId = d.feedId
        articleMenu.feedTitle = d.feedTitle
        articleMenu.aboveCount = d.above
        articleMenu.belowCount = d.below
        articleMenu.canGoToFeed = d.canGoToFeed
        articleMenu.canCopySite = d.canCopySite
        articleMenu.canCopyFeed = d.canCopyFeed
        articleMenu.canRefresh = d.canRefresh
        articleMenu.canDelete = d.canDelete
        if (!item) {
            list.positionViewAtIndex(row, ListView.Contain)
            item = list.itemAtIndex(row)
            x = 28; y = item ? item.height : 0
        }
        const at = item ? item.mapToItem(pane, x, y) : Qt.point(28, 0)
        articleMenu.popup(pane, at.x, at.y)
        return true
    }
    // The open article stays open and selected in its feed, on whichever page holds it. Another row's feed opens
    // at its top, as choosing it in the sidebar would.
    function goToFeed(id) {
        const open = String(id) === String(openArticleId)
        if (!App.showArticleFeed(id, open)) return
        // The reset can select the article open before, when this feed lists it too, and scroll there.
        if (!open) return list.positionViewAtBeginning()
        currentArticleId = id
        const row = App.articles.navigationRow(-1)      // loads the article's page when it lies past the first one
        if (row < 0 || String(App.articles.articleIdAt(row)) !== String(id)) return
        list.currentIndex = row
        list.positionViewAtIndex(row, ListView.Contain)
    }
    Keys.onPressed: event => {
        if (!Style.isMenuKey(event) || search.hasFocus) return   // the search field keeps its own keys
        event.accepted = openMenu(list.currentIndex >= 0 ? list.currentIndex : App.articles.rowForArticle(currentArticleId))
    }
    // The stops of Tab in this pane, see Main.tabGroups(). Tab enters a group at its lead, if it has one.
    readonly property var leads: [firstControl, search.closeControl, viewSwitch.current]
    function tabGroups() {
        const marking = markAll.visible ? [markAll] : []
        return [[pane], ...(search.open ? [[firstControl], [...marking, search.closeControl]] : [[...marking, firstControl]]),
                [refreshRetry].filter(button => button.visible).concat(Style.tabStops(empty)), Style.tabStops(viewSwitch)]
    }
    function nextUnread() { const r = App.articles.nextUnreadRow(navigationRow()); if (r >= 0) activate(r) }
    function toggleRead() { if (currentArticleId > 0) App.setRead(currentArticleId, !App.articleDetails(currentArticleId).isRead) }
    function toggleStar() { if (currentArticleId > 0) App.setStarred(currentArticleId, !App.articleDetails(currentArticleId).isStarred) }
    function clearRead() { App.articles.clearRead(); list.currentIndex = App.articles.rowForArticle(pane.currentArticleId) }
    function focusSearch() { search.open = true; search.focusInput() }
    // Closing hands focus back to the pane: a collapsed field that kept it would leave Main's
    // `typing` true, disabling every single-key shortcut while J etc. typed an invisible query.
    function closeSearch() { const had = search.hasFocus; search.text = ""; search.open = false; App.articles.searchQuery = ""; if (had) pane.forceActiveFocus() }

    Connections { target: App; function onViewChanged() { list.currentIndex = -1; pane.currentArticleId = 0; if (search.open) pane.closeSearch() } }
    // A store bulk (e.g. sync applying a batch) resets the model out from under whatever row was
    // selected; re-find the still-open article by id rather than leaving currentIndex stale or
    // snapping back to -1. Such a reset also keeps the scroll position: the first visible article
    // stays put (by id, at the same pixel offset) instead of the list jumping back to the top.
    // A new view, account or search (the model announces those before resetting) starts at the top.
    property bool keepScroll: true
    property var scrollAnchor: null
    // A font or density change can resize the rows several times before the next layout.
    // Keep the first visible story and its offset from before those changes.
    property int previousRowHeight: 0
    onRowHeightChanged: {
        if (previousRowHeight > 0) {
            if (!scrollAnchor) scrollAnchor = viewportAnchor(previousRowHeight)
            Qt.callLater(list.finishReflow)
        }
        previousRowHeight = rowHeight
    }
    function viewportAnchor(extent) {
        const y = list.contentY - list.originY
        if (y <= 0) return null
        const row = Math.floor(y / extent)
        return { id: App.articles.articleIdAt(row), offset: y - row * extent }
    }
    // Saving a link moves no row on screen. Hold the selected one, or without one in view the first,
    // at the place it has now.
    property var saveAnchor: null
    function anchorForSave() {
        const y = list.contentY - list.originY
        if (y < 0) return null
        const selected = list.currentIndex * rowHeight - y
        const row = list.currentIndex >= 0 && selected > -rowHeight && selected < list.height ? list.currentIndex : Math.floor(y / rowHeight)
        return { id: App.articles.articleIdAt(row), offset: y - row * rowHeight, row: row }
    }
    Connections {
        target: App.articles
        function onViewChanged() { pane.keepScroll = false }
        function onSearchQueryChanged() { pane.keepScroll = false }
        // At the first row Qt follows the highlight through the entire insertion.
        // Keep the viewport still so arrivals never pass through read-on-scroll.
        function onRowsAboutToBeInserted(parent, first, last) {
            if (pane.scrollAnchor) return
            const y = list.contentY - list.originY
            // Further down the ListView keeps its place by itself, also while it scrolls. Articles dated in the
            // future stay above a saved link, which can then land among the rows on screen.
            const saved = App.savingLink() && (first > 0 || y < pane.rowHeight) ? pane.anchorForSave() : null
            if (saved) {
                pane.holdPosition(saved.id, saved.offset)
                // Rows the hold moves out of view were not scrolled past.
                App.resetVisibleRows(scrollMark.running ? Math.floor(y / pane.rowHeight) : 0)
            } else if (first === 0 && y >= 0 && y < pane.rowHeight && (y > 0 || list.currentIndex >= 0)) {
                pane.holdPosition(App.articles.articleIdAt(0), y)
            }
        }
        function onRowsAboutToBeRemoved(parent, first, last) {
            if (list.currentIndex >= first && list.currentIndex <= last) list.currentIndex = -1
        }
        function onModelAboutToBeReset() {
            scrollMark.stop()
            pane.saveAnchor = App.savingLink() && !pane.scrollAnchor ? pane.anchorForSave() : null
            if (!pane.scrollAnchor) pane.scrollAnchor = pane.viewportAnchor(pane.rowHeight)
        }
        function onModelReset() {
            Qt.callLater(list.noteViewport)
            if (!pane.keepScroll) pane.scrollAnchor = null
            pane.keepScroll = true
            list.currentIndex = App.articles.rowForArticle(pane.currentArticleId)
            const saved = pane.saveAnchor
            pane.saveAnchor = null
            // Only a link saved again resets the list, by moving to the top. The list follows when it was the row to
            // hold. Otherwise wait until the ListView has scrolled for the reset itself.
            if (saved && App.articles.rowForArticle(saved.id) >= saved.row) pane.holdPosition(saved.id, saved.offset)
            else list.restoreAnchor()
        }
    }

    FocusInset { active: pane.showLine && pane.paneFocused && pane.activeFocus && !Style.focusedRowVisible(list) }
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
    Item {
        id: headerSpace
        anchors { left: parent.left; right: parent.right; top: parent.top }
        height: pane.headerHost ? 0 : Style.toolbarHeight
    }
    Item {
        id: listHeader
        parent: pane.headerHost || headerSpace
        anchors.fill: parent
        visible: !question.covering
        Text {
            objectName: "viewTitle"
            anchors { left: parent.left; leftMargin: 20; right: parent.right; rightMargin: markAll.visible ? 76 : 44; verticalCenter: parent.verticalCenter }
            visible: !search.open
            text: App.sidebar.heldTitle
            textFormat: Text.PlainText
            maximumLineCount: 1
            color: Theme.brightForeground
            font.family: Style.desktop.uiFamily
            font.pixelSize: Style.px(18)
            font.weight: Font.DemiBold
            elide: Text.ElideRight
        }
        ToolButton {
            id: openSearch
            objectName: "openSearch"
            anchors { right: parent.right; rightMargin: 10; verticalCenter: parent.verticalCenter }
            visible: !search.open
            iconSource: Icons.search
            label: "Search (/ or " + KeyMap.label("Ctrl+F") + ")"
            onClicked: pane.searchRequested()
        }
        SearchField {
            id: search
            inTitleBar: !!pane.headerHost
            enabled: open && pane.enabled
            articles: list.model
            anchors.fill: parent
            withAction: App.canMarkAllRead
            onTextChanged: if (open) articles.searchQuery = text
            onDismissed: pane.closeSearch()
        }
        // In the same place beside Search and in the open search field.
        ToolButton {
            id: markAll
            objectName: "markAllRead"
            anchors { right: parent.right; rightMargin: 42; verticalCenter: parent.verticalCenter }
            visible: App.canMarkAllRead && (!search.open || search.actionFits)
            onVisibleChanged: if (!visible && activeFocus) pane.forceActiveFocus()
            iconSource: Icons.checkCircle
            label: "Mark all as read (" + KeyMap.primary.markAll + ")"
            onClicked: pane.markAllRequested()
        }
    }
    MarkAllQuestion {
        id: question
        parent: pane.headerHost || headerSpace
        anchors.fill: parent
        inTitleBar: !!pane.headerHost
    }
    // A pull that starts a sync keeps the list shifted down by the indicator's height until the
    // sync ends, so the spinner is not hidden under the (opaque) first row once the list springs
    // back. Background syncs only show in the footer and never shift the list.
    property bool pullRefreshing: false
    Connections { target: App; function onSyncingChanged() { if (!App.syncing) pane.pullRefreshing = false } }
    PullIndicator {
        id: pull
        z: 1
        anchors { left: parent.left; right: parent.right; top: headerSpace.bottom }
        progress: list.contentY < list.originY ? Math.min(1, (list.originY - list.contentY) / 80) : 0
        spinning: App.syncing && pane.pullRefreshing
        visible: progress > 0 || spinning
    }
    ListView {
        id: list
        anchors { left: parent.left; right: parent.right; top: headerSpace.bottom; bottom: refreshRetry.top; topMargin: pull.spinning ? pull.height : 0 }
        Behavior on anchors.topMargin { NumberAnimation { duration: Style.d(Style.reflow); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeInOutCubic } }
        model: App.articles
        clip: true
        currentIndex: -1
        boundsBehavior: Flickable.DragOverBounds
        highlightMoveDuration: Style.d(Style.selectionMove)
        highlightResizeDuration: 0
        highlight: Rectangle { color: "transparent" }
        // `removeTrans.ViewTransition`: unqualified, the attached property would attach to the
        // PauseAnimation (index always -1). The stagger counts from the first visible row.
        remove: Transition { id: removeTrans
                             SequentialAnimation { PauseAnimation { duration: Style.d(Style.clearStagger) * Math.max(0, Math.min(20, removeTrans.ViewTransition.index - Math.floor((list.contentY - list.originY) / pane.rowHeight))) }
                                                   ParallelAnimation { NumberAnimation { property: "opacity"; to: 0; duration: Style.d(Style.clearRow); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeInOutCubic }
                                                                       NumberAnimation { property: "height"; to: 0; duration: Style.d(Style.clearRow); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeInOutCubic } } } }
        // A held viewport moves with its rows. Animating them too would show them shifted, then sliding back.
        // A list that fits its pane cannot scroll, so its rows still slide.
        displaced: Transition { enabled: !pane.scrollAnchor || list.count * pane.rowHeight <= list.height
                                NumberAnimation { properties: "y"; duration: Style.d(Style.clearRow); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeInOutCubic } }
        delegate: ArticleRow {
            id: articleRow
            width: ListView.view.width
            height: pane.rowHeight
            paneFocused: pane.paneFocused && pane.activeFocus
            selected: ListView.isCurrentItem && model.articleId === pane.currentArticleId
            onActivated: { pane.focusRequested(); pane.activate(index) }
            onReadToggled: App.setRead(model.articleId, !model.isRead)
            onStarToggled: App.setStarred(model.articleId, !model.isStarred)
            onMenuRequested: (x, y) => pane.openMenu(index, articleRow, x, y)
        }
        onDragEnded: if (contentY < originY - 80) { App.refresh(); pane.pullRefreshing = App.syncing }

        function restoreAnchor() {
            const anchor = pane.scrollAnchor
            const row = anchor ? App.articles.rowForArticle(anchor.id) : -1
            // positionViewAtIndex can otherwise use stale delegate positions during a resize.
            // Lay out before releasing the anchor, which keeps the displaced rows from animating.
            if (row >= 0) forceLayout()
            pane.scrollAnchor = null
            if (row < 0) return
            positionViewAtIndex(row, ListView.Beginning)
            // Near the end it stops short of the row, so go by the row's own place. An anchor below the top of the
            // viewport has a negative offset.
            const offset = Math.min(anchor.offset, pane.rowHeight - 1)
            contentY = originY + Math.max(0, Math.min(row * pane.rowHeight + offset, contentHeight - height))
        }

        function finishReflow() {
            const pending = scrollMark.running
            restoreAnchor()
            // Only a scroll that preceded the reflow can have passed any rows.
            if (!pending) scrollMark.stop()
            App.resetVisibleRows(pending ? Math.floor((contentY - originY) / pane.rowHeight) : 0)
            noteViewport()
        }

        // Record visible IDs after layout. A jump, prepend or recycled delegate must not
        // make every row above the viewport eligible for the debounced read batch.
        function noteViewport() {
            if (pane.scrollAnchor || !pane.trackScroll || height <= 0) return
            const y = contentY - originY
            App.articles.setScrollAnchor(y > 0 ? Math.floor(y / pane.rowHeight) : -1)
            App.noteVisibleRows(Math.floor(y / pane.rowHeight), Math.ceil((y + height) / pane.rowHeight))
        }
        function loadNewer() {
            if (contentY - originY < 2 * pane.rowHeight) App.articles.fetchNewer()
        }
        Component.onCompleted: Qt.callLater(noteViewport)
        onCountChanged: Qt.callLater(noteViewport)
        onContentYChanged: {
            Qt.callLater(noteViewport)
            if (pane.trackScroll) scrollMark.restart()
            if (moving && contentY - originY < 2 * pane.rowHeight) Qt.callLater(loadNewer)
        }
        Timer {
            id: scrollMark
            objectName: "scrollMark"
            interval: 500
            onTriggered: {
                App.markScrolledRows(Math.floor((list.contentY - list.originY) / pane.rowHeight))
                list.noteViewport()
            }
        }
    }
    Item {
        anchors.fill: list
        Scrim { shown: question.open; onClicked: question.answered(false) }
    }
    // A failed refresh keeps the previous results and their selection.
    ToolButton {
        id: refreshRetry
        objectName: "retryRefresh"
        anchors { left: parent.left; right: parent.right; bottom: viewSwitch.top }
        visible: list.count > 0 && list.model.loadFailed
        height: visible ? Math.max(32, implicitHeight + 10) : 0
        glyph: "Refresh failed. Retry"
        font.family: Style.desktop.uiFamily
        wrapText: true
        accentText: true
        label: "Retry article refresh"
        Accessible.name: glyph
        unmodifiedKeysOnly: true
        onClicked: list.model.reload()
        // A background reload can also recover while the button has focus.
        onVisibleChanged: if (!visible && activeFocus) pane.forceActiveFocus()
    }
    Controls.Menu {
        id: articleMenu
        objectName: "articleMenu"
        property var articleId: 0
        property var feedId: 0
        property string feedTitle: ""
        property int aboveCount: 0
        property int belowCount: 0
        property bool canGoToFeed: false
        property bool canCopySite: false
        property bool canCopyFeed: false
        property bool canRefresh: false
        property bool canDelete: false
        background: Rectangle { implicitWidth: Style.fit(240); color: Theme.darkBackground; border.width: 1; border.color: Theme.withAlpha(Theme.foreground, Style.borderAlpha) }
        MenuEntry { objectName: "goToFeed"; icon.source: Icons.rss; text: "Go to " + (articleMenu.feedTitle || "feed"); enabled: articleMenu.canGoToFeed; implicitWidth: Style.fit(240)
                    onTriggered: pane.goToFeed(articleMenu.articleId) }
        MenuEntry { objectName: "copySite"; icon.source: Icons.globe; text: "Copy home page address"; enabled: articleMenu.canCopySite
                    onTriggered: App.copyFeedAddress(articleMenu.articleId, "site") }
        MenuEntry { objectName: "copyFeed"; icon.source: Icons.link; text: "Copy feed address"; enabled: articleMenu.canCopyFeed
                    onTriggered: App.copyFeedAddress(articleMenu.articleId, "feed") }
        MenuEntry { objectName: "refreshFeed"; icon.source: Icons.refresh; text: "Refresh feed"; enabled: articleMenu.canRefresh
                    onTriggered: App.openFeedMenuAction(articleMenu.feedId, "refresh") }
        // Counted when the menu opened, in the list as it is shown: the selected article is never one of them.
        MenuEntry { objectName: "markAbove"; icon.source: Icons.check; enabled: articleMenu.aboveCount > 0
                    text: articleMenu.aboveCount > 0 ? "Mark " + articleMenu.aboveCount + " above as read" : "Mark above as read"
                    onTriggered: App.markReadAround(articleMenu.articleId, true) }
        MenuEntry { objectName: "markBelow"; icon.source: Icons.check; enabled: articleMenu.belowCount > 0
                    text: articleMenu.belowCount > 0 ? "Mark " + articleMenu.belowCount + " below as read" : "Mark below as read"
                    onTriggered: App.markReadAround(articleMenu.articleId, false) }
        MenuEntry { objectName: "deleteSaved"; icon.source: Icons.trash; text: "Delete from Read Later…"; visible: articleMenu.canDelete
                    onTriggered: pane.deleteRequested(articleMenu.articleId) }
    }
    component EmptyAction: ToolButton {
        width: parent.width
        wrapText: true
        height: Math.max(34, implicitHeight + 14)
        textColor: active ? Style.activeButtonText(Theme.background) : Style.readable(Theme.foreground, Theme.background)
        // A refresh or a view change can remove the focused action.
        onVisibleChanged: if (!visible && activeFocus) pane.forceActiveFocus()
        onActiveFocusChanged: if (activeFocus) Style.reveal(empty, this)
    }
    Flickable {
        id: empty
        anchors.fill: list
        visible: pane.emptyKind !== ""
        clip: true
        contentHeight: actions.height + 16
        interactive: contentHeight > height
        boundsBehavior: Flickable.StopAtBounds
        onHeightChanged: Qt.callLater(revealFocus)
        onContentHeightChanged: Qt.callLater(revealFocus)
        function revealFocus() {
            if (visible && enabled) Style.reveal(empty, Window.activeFocusItem)
        }
        Column {
            id: actions
            anchors.horizontalCenter: parent.horizontalCenter
            y: Math.max(8, (empty.height - height) / 2)
            width: Math.min(Style.fit(228), empty.width - 32)
            spacing: 8
            Icon {
                anchors.horizontalCenter: parent.horizontalCenter
                size: Style.fit(20)
                source: pane.emptyKind === "noMatches" ? Icons.search
                      : pane.emptyKind === "firstSync" ? Icons.refresh
                      : pane.emptyKind === "loadFailed" || pane.emptyKind === "notSynced" ? Icons.warning : pane.emptyKind === "caughtUp" ? Icons.check
                      : pane.emptyKind === "noStarred" ? Icons.starOutline : Icons.inbox
                color: Style.readable(Theme.accent, pane.color, 3)
            }
            Text {
                width: parent.width
                text: {
                    switch (pane.emptyKind) {
                    case "noMatches": return "No matches"
                    case "noStarred": return "No starred articles"
                    case "firstSync": return "Getting your articles…"
                    case "notSynced": return "Your articles haven’t been downloaded yet"
                    case "caughtUp": return "You’re all caught up"
                    case "emptyAccount": return "No articles in this account"
                    case "noSaved": return "No saved articles"
                    case "loadFailed": return "Couldn’t load articles"
                    default: return "No articles in this view"
                    }
                }
                font.family: Style.desktop.uiFamily
                font.pixelSize: Style.px(14)
                font.weight: Font.DemiBold
                color: Style.readable(Theme.brightForeground, pane.color)
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                bottomPadding: 6
            }
            EmptyAction {
                id: clearSearch
                objectName: "clearSearch"
                visible: pane.emptyKind === "noMatches"
                glyph: "Clear search"
                active: true
                onClicked: { pane.forceActiveFocus(); pane.closeSearch() }
            }
            EmptyAction {
                id: viewAll
                objectName: "viewAll"
                visible: pane.emptyKind === "caughtUp" || pane.emptyKind === "noStarred"
                glyph: "View all"
                label: glyph + " (" + KeyMap.label("Ctrl+3") + ")"
                active: true
                onClicked: { pane.forceActiveFocus(); viewSwitch.selectMode(0) }
            }
            EmptyAction {
                id: allAccounts
                objectName: "allAccounts"
                visible: App.accountFilter !== 0 && (pane.emptyKind === "emptyAccount" || pane.emptyKind === "caughtUp" || pane.emptyKind === "noStarred")
                glyph: "Show all accounts"
                onClicked: { pane.forceActiveFocus(); App.accountFilter = 0 }
            }
            EmptyAction {
                id: retryLoad
                objectName: "retryLoad"
                visible: pane.emptyKind === "loadFailed" || pane.emptyKind === "notSynced"
                glyph: "Retry"
                active: true
                onClicked: pane.emptyKind === "notSynced" ? App.refresh() : App.articles.reload()
            }
        }
    }
    ViewSwitch { id: viewSwitch; anchors { left: parent.left; right: parent.right; bottom: parent.bottom } }
}
