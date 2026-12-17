import QtQuick
import QtTest
import Rill

// Sidebar selection across folder toggles and rebuilds, N/P from a hidden feed, the feed context menu.
Item {
    id: root
    width: 300; height: 300

    Component { id: windowComponent; Main { width: 480; height: 400 } }
    Sidebar { id: sb; anchors.fill: parent }

    // SidebarModel roles: 1 kind, 2 title, 5 itemId, 6 viewKind, 11 expanded.
    function role(r, n) { return App.sidebar.data(App.sidebar.index(r, 0), Qt.UserRole + n) }
    function rowOf(kind, title) { for (let i = 0; i < App.sidebar.rowCount(); ++i) if (role(i, 1) === kind && role(i, 2) === title) return i; return -1 }
    function find(it, pred, prop) {
        if (pred(it)) return it
        const ch = it[prop || "children"] || []
        for (let i = 0; i < ch.length; ++i) { const r = find(ch[i], pred, prop); if (r) return r }
        return null
    }
    function listView() { return find(sb, c => c.contentY !== undefined && c.currentIndex !== undefined) }

    TestCase {
        name: "NavSidebar"
        when: windowShown

        function setTechExpanded(on) { const t = rowOf("folder", "Tech"); if (role(t, 11) !== on) App.sidebar.toggleFolder(role(t, 5)); wait(50) }

        function init() { App.accountFilter = 0; App.viewMode = 0; setTechExpanded(true); App.selectView(3, 0) }
        function cleanup() { setTechExpanded(true); App.selectView(3, 0) }

        function activeWindow(options) {
            const win = createTemporaryObject(windowComponent, root, options || {})
            win.requestActivate()
            tryVerify(() => win.active)
            win.ensureFocusVisible(1)
            return win
        }
        function test_createInFilteredMode_data() {
            return [{tag: "unread", mode: 1}, {tag: "starred", mode: 2},
                    {tag: "collapsed desktop", mode: 1, collapsed: true}]
        }
        function test_createInFilteredMode(data) {
            App.viewMode = data.mode
            const previous = App.settings.sidebarCollapsed
            if (data.collapsed) App.settings.sidebarCollapsed = true
            const win = activeWindow(data.collapsed ? { width: 1280, height: 800 } : {})
            if (data.collapsed) { compare(win.mode, 3); verify(win.sidebarCollapsed) }
            const name = "Empty " + data.tag
            try {
                keyClick(Qt.Key_N, Qt.ControlModifier | Qt.ShiftModifier)
                const title = findChild(win.contentItem, "subscriptionTitle")
                title.text = name
                keyClick(Qt.Key_Return)
                tryVerify(() => !win.modal && win.parts.sidebar.activeFocus)
                compare(App.viewKind, 4)
                verify(rowOf("folder", name) >= 0)
                compare(win.parts.sidebar.currentRow, rowOf("folder", name))
                keyClick(Qt.Key_F2)
                verify(win.modal)
                compare(title.text, name)
                keyClick(Qt.Key_Escape)
            } finally {
                App.settings.sidebarCollapsed = previous
                App.viewMode = 0
                const row = rowOf("folder", name)
                if (row >= 0) TestSeed.removeFolder(role(row, 5))
            }
        }
        function test_cancelNewFolderKeepsHiddenFeed() {
            const win = activeWindow()
            const id = role(rowOf("feed", "Alpha"), 5)
            App.selectView(5, id)
            setTechExpanded(false)
            tryCompare(win.parts.sidebar, "currentRow", -1)
            keyClick(Qt.Key_N, Qt.ControlModifier | Qt.ShiftModifier)
            verify(win.modal)
            keyClick(Qt.Key_Escape)
            tryVerify(() => !win.modal && win.parts.sidebar.activeFocus)
            wait(50)
            compare(App.viewKind, 5)
            compare(App.viewId, id)
        }
        function test_forwardedSubscriptionWaitsForEditor() {
            const win = activeWindow()
            App.selectView(5, role(rowOf("feed", "Alpha"), 5))
            keyClick(Qt.Key_F2)
            const title = findChild(win.contentItem, "subscriptionTitle")
            verify(title.inputFocused)
            const before = TestSeed.userAgents().length
            App.handleInstanceMessage("subscribe " + TestSeed.servePage("<html>No feed</html>"))
            verify(title.inputFocused)
            compare(TestSeed.userAgents().length, before)
            keyClick(Qt.Key_Escape)
            tryVerify(() => TestSeed.userAgents().length > before)
            verify(win.modal)
            keyClick(Qt.Key_Escape)
            tryVerify(() => !win.modal && win.parts.sidebar.activeFocus)
        }
        function test_largeFeedId() {
            const win = activeWindow()
            verify(TestSeed.seedLargeFeedId())
            const row = rowOf("feed", "Large ID")
            verify(row >= 0)
            win.parts.sidebar.selectRow(row)
            win.ensureFocusVisible(1)
            keyClick(Qt.Key_F2)
            verify(win.modal)
            const title = findChild(win.contentItem, "subscriptionTitle")
            compare(title.text, "Large ID")
            title.text = "Renamed large ID"
            keyClick(Qt.Key_Return)
            tryVerify(() => rowOf("feed", "Renamed large ID") >= 0)
            keyClick(Qt.Key_Delete)
            verify(win.modal)
            keyClick(Qt.Key_Return)
            tryVerify(() => rowOf("feed", "Renamed large ID") < 0)
        }
        function test_confirmOnlyOriginalDescendantArticles() {
            const win = activeWindow()
            const parent = App.saveFolder(0, "Parent", 0)
            const child = App.saveFolder(0, "Child", parent)
            const id = TestSeed.addFeedWithUnread(51)
            try {
                App.editFeed(id, "Bulk", App.feedDetails(id).url, child)
                App.selectView(4, parent)
                win.markAllRead()
                verify(win.confirmDialog.open)
                verify(win.confirmDialog.message.includes("51"))
                TestSeed.addFeedWithUnread(52)
                App.editFeed(id, "Bulk", App.feedDetails(id).url, child)
                compare(App.unreadCountInView(4, parent), 52)
                win.confirmDialog.accept()
                compare(App.unreadCountInView(4, parent), 1)
                compare(App.articleDetails(App.articles.articleIdAt(0)).isRead, false)
            } finally {
                App.selectView(3, 0)
                TestSeed.removeFeed(id)
                TestSeed.removeFolder(child)
                TestSeed.removeFolder(parent)
            }
        }
        function test_createRenameAndMoveFolder() {
            const win = createTemporaryObject(windowComponent, root)
            verify(win)
            win.requestActivate()
            tryVerify(() => win.active)
            let id = 0
            try {
                keyClick(Qt.Key_N, Qt.ControlModifier | Qt.ShiftModifier)
                verify(win.modal)
                const title = findChild(win.contentItem, "subscriptionTitle")
                verify(title.inputFocused)
                title.text = "Tech"
                keyClick(Qt.Key_Return)
                verify(win.modal)
                title.text = "New"
                keyClick(Qt.Key_Return)
                tryVerify(() => !win.modal && win.parts.sidebar.activeFocus)
                compare(App.viewKind, 4)
                id = App.viewId
                compare(App.folderDetails(id).title, "New")
                keyClick(Qt.Key_F2)
                verify(win.modal)
                title.text = "Renamed"
                keyClick(Qt.Key_Tab)
                keyClick(Qt.Key_Down)
                keyClick(Qt.Key_Return)
                tryVerify(() => !win.modal && win.parts.sidebar.activeFocus)
                compare(App.folderDetails(id).title, "Renamed")
                compare(App.folderDetails(id).parentId, role(rowOf("folder", "Tech"), 5))
                compare(win.parts.sidebar.currentRow, rowOf("folder", "Renamed"))
            } finally {
                App.selectView(3, 0)
                if (id) TestSeed.removeFolder(id)
            }
        }
        function test_keyboardManagement_data() {
            return [{tag: "dark12", dark: true, size: 12}, {tag: "light20", dark: false, size: 20},
                    {tag: "dark20", dark: true, size: 20}, {tag: "light12", dark: false, size: 12}]
        }
        function test_keyboardManagement(data) {
            const middle = TestSeed.wrapFolder(role(rowOf("folder", "Tech"), 5), "Middle")
            const top = TestSeed.wrapFolder(middle, "Top")
            const feed = TestSeed.addFeedWithUnread(2)
            const motion = App.settings.reduceMotion
            try {
                verify(TestSeed.setTheme(data.dark, data.size))
                App.settings.reduceMotion = true
                const win = createTemporaryObject(windowComponent, root)
                verify(win)
                win.requestActivate()
                tryVerify(() => win.active)
                const sidebar = win.parts.sidebar
                win.ensureFocusVisible(1)
                wait(100) // let the article list finish incubating rows before changing its model
                App.selectView(5, feed)
                App.setStarred(App.articles.articleIdAt(0), true)
                keyClick(Qt.Key_Delete)
                verify(win.modal, "Delete must ask before removing a subscription")
                const prompt = findChild(win.contentItem, "removalMessage")
                verify(prompt.text.includes("2 articles") && prompt.text.includes("1 starred"))
                keyClick(Qt.Key_Escape)
                verify(!win.modal)
                compare(App.feedDetails(feed).title, "Bulk")
                tryVerify(() => sidebar.activeFocus)
                keyClick(Qt.Key_F2)
                verify(win.modal)
                const title = findChild(win.contentItem, "subscriptionTitle")
                verify(title.inputFocused)
                title.text = "Moved"
                keyClick(Qt.Key_Tab)
                const address = findChild(win.contentItem, "subscriptionUrl")
                verify(address.inputFocused)
                address.text = App.feedDetails(role(rowOf("feed", "Alpha"), 5)).url
                keyClick(Qt.Key_Return)
                verify(win.modal)
                compare(App.feedDetails(feed).title, "Bulk")
                address.text = App.feedDetails(feed).url
                keyClick(Qt.Key_Tab)
                keyClick(Qt.Key_Down)
                keyClick(Qt.Key_Down)
                keyClick(Qt.Key_Return)
                tryVerify(() => !win.modal)
                compare(App.feedDetails(feed).folderId, middle)
                compare(App.feedDetails(feed).title, "Moved")
                App.selectView(4, middle)
                const before = role(rowOf("folder", "Middle"), 3)
                verify(before >= 2)
                keyClick(Qt.Key_Delete)
                verify(win.modal)
                keyClick(Qt.Key_Return)
                tryVerify(() => !win.modal && sidebar.activeFocus && sidebar.currentRow >= 0)
                compare(role(sidebar.currentRow, 6), App.viewKind)
                compare(rowOf("folder", "Middle"), -1)
                compare(role(rowOf("folder", "Tech"), 4), 2)
                compare(role(rowOf("folder", "Top"), 3), before)
                compare(App.feedDetails(feed).folderId, top)
                wait(100) // let the article list finish incubating rows before changing its model
                App.selectView(5, feed)
                keyClick(Qt.Key_Delete)
                verify(win.modal)
                verify(App.renameFeed(feed, "Renamed during removal"))
                keyClick(Qt.Key_Return)
                verify(win.modal)
                const identity = findChild(win.contentItem, "removalIdentity")
                verify(identity.text.includes("Renamed during removal"))
                verify(identity.text.includes(App.feedDetails(feed).url))
                App.setStarred(App.articles.articleIdAt(1), true)
                keyClick(Qt.Key_Return)
                verify(win.modal && prompt.text.includes("2 starred"))
                TestSeed.repeatKey(Qt.Key_Return)
                TestSeed.repeatKey(Qt.Key_Enter)
                verify(win.modal && prompt.text.includes("2 starred"))
                keyClick(Qt.Key_Return)
                tryVerify(() => !win.modal && sidebar.activeFocus && sidebar.currentRow >= 0)
                compare(rowOf("feed", "Renamed during removal"), -1)
                compare(role(rowOf("folder", "Top"), 3), before - 2)
            } finally {
                App.selectView(3, 0)
                TestSeed.removeFeed(feed)
                TestSeed.removeFolder(middle)
                TestSeed.removeFolder(top)
                App.settings.reduceMotion = motion
                TestSeed.setTheme(true, 12)
            }
        }
        function test_selectionSurvivesFolderToggle() {
            sb.selectRow(rowOf("feed", "Beta"))
            setTechExpanded(false)
            compare(sb.currentRow, rowOf("feed", "Beta"))
            setTechExpanded(true)
            compare(sb.currentRow, rowOf("feed", "Beta"))           // used to drift one row down
            wait(100); compare(sb.currentRow, rowOf("feed", "Beta"))
        }
        function test_nextPreviousFromFeedHiddenInCollapsedFolder() {
            const alphaId = role(rowOf("feed", "Alpha"), 5), techId = role(rowOf("folder", "Tech"), 5)
            if (App.feedDetails(alphaId).folderId === undefined) skip("needs App.feedDetails().folderId")
            sb.selectRow(rowOf("feed", "Alpha")); setTechExpanded(false)
            compare(sb.currentRow, -1)
            sb.next()                                                // continues after the folder, not from the top
            compare(sb.currentRow, rowOf("folder", "Tech") + 1)
            setTechExpanded(true); sb.selectRow(rowOf("feed", "Alpha")); setTechExpanded(false)
            sb.previous()                                            // lands on the folder hiding it
            compare(App.viewKind, 4); compare(App.viewId, techId)
        }
        function test_nestedNavigation_data() {
            return [{tag: "dark", dark: true, size: 12}, {tag: "light", dark: false, size: 20}]
        }
        function test_nestedNavigation(data) {
            const middle = TestSeed.wrapFolder(role(rowOf("folder", "Tech"), 5), "Middle")
            const top = TestSeed.wrapFolder(middle, "Top")
            const motion = Style.reduceMotion
            try {
                verify(top > 0 && middle > 0)
                verify(TestSeed.setTheme(data.dark, data.size))
                Style.reduceMotion = true
                root.width = Style.sidebarMin
                sb.forceActiveFocus()
                sb.selectRow(rowOf("feed", "Alpha"))
                compare(role(sb.currentRow, 4), 4)
                App.sidebar.toggleFolder(middle)
                App.sidebar.toggleFolder(top)
                tryCompare(sb, "currentRow", -1)
                sb.next()
                compare(sb.currentRow, rowOf("feed", "Beta"))
                App.sidebar.toggleFolder(top)
                compare(rowOf("folder", "Tech"), -1)
                App.sidebar.toggleFolder(middle)
                sb.selectRow(rowOf("folder", "Tech"))
                App.sidebar.toggleFolder(top)
                tryCompare(sb, "currentRow", -1)
                sb.previous()
                compare(App.viewKind, 4)
                compare(App.viewId, top)
                verify(sb.activeFocus)
            } finally {
                App.selectView(3, 0)
                TestSeed.removeFolder(top)
                TestSeed.removeFolder(middle)
                root.width = 300
                Style.reduceMotion = motion
                TestSeed.setTheme(true, 12)
            }
        }
        function test_selectionFollowsRowsHiddenOnLeavingAReadDownFeed() {
            TestSeed.resetArticles(); App.viewMode = 1                 // Unread
            try {
                sb.selectRow(rowOf("feed", "Alpha"))
                const ids = []
                for (let i = 0; i < App.articles.rowCount(); ++i) ids.push(App.articles.articleIdAt(i))
                verify(ids.length > 0)
                ids.forEach(id => App.setRead(id, true))
                wait(50)
                verify(rowOf("feed", "Alpha") >= 0)                    // read down while open: stays, still selected
                compare(sb.currentRow, rowOf("feed", "Alpha"))
                const betaBefore = rowOf("feed", "Beta")
                sb.selectRow(betaBefore)                               // leaving it drops Alpha and Tech above Beta
                wait(50)
                compare(rowOf("feed", "Alpha"), -1); compare(rowOf("folder", "Tech"), -1)
                verify(rowOf("feed", "Beta") < betaBefore)
                compare(sb.currentRow, rowOf("feed", "Beta"))
                compare(App.viewKind, 5); compare(App.viewId, role(rowOf("feed", "Beta"), 5))
            } finally {
                TestSeed.resetArticles(); App.viewMode = 0
            }
        }
        function test_scrollSurvivesRebuild() {
            root.height = 90; wait(50)                               // short enough for the seeded rows to scroll
            const lv = listView()
            verify(lv.contentHeight > lv.height + 60)
            lv.contentY = 60; wait(50)
            const id = TestSeed.addFeedWithUnread(1)                 // structural change: the model rebuilds (store-level, no sync run)
            wait(50); fuzzyCompare(lv.contentY, 60, 1)
            TestSeed.removeFeed(id)
            wait(50); fuzzyCompare(lv.contentY, 60, 1)
            compare(sb.currentRow, rowOf("smart", "All Articles"))
            root.height = 300
        }
        function test_localFeedMenu() {
            const lv = listView(), row = lv.itemAtIndex(rowOf("feed", "Beta"))
            mouseClick(row, 40, row.height / 2, Qt.RightButton)
            const menu = find(sb, c => c.editable !== undefined && c.isFeed !== undefined, "data")
            tryVerify(() => menu.opened)
            verify(menu.editable); compare(menu.error, "")
            const shown = []
            for (let i = 0; i < menu.count; ++i) if (menu.itemAt(i).visible) shown.push(menu.itemAt(i).text)
            compare(shown, ["Refresh", "Always use Reader View", "Edit subscription…", "New folder…", "Remove subscription…"])
            menu.close()
        }
        function test_failingFeedMenu() {
            // The harness can't fail a feed, so set what onMenuRequested reads from feedDetails() (spec §17).
            const menu = find(sb, c => c.editable !== undefined && c.isFeed !== undefined, "data")
            menu.isFeed = true; menu.editable = false; menu.readerOn = false
            menu.error = "HTTP 503 Service Unavailable while fetching https://a-very-long-host-name.example/feed.xml"
            menu.popup(10, 10); tryVerify(() => menu.opened)
            const shown = []
            for (let i = 0; i < menu.count; ++i) if (menu.itemAt(i).visible) shown.push(menu.itemAt(i))
            compare(shown.map(it => it.text), [menu.error, "Retry now", "Always use Reader View"])   // no Rename/Remove when not editable
            verify(!shown[0].enabled); verify(shown[0].contentItem.truncated)                      // shown, elided, not clickable
            verify(menu.width <= 260, "menu grew to " + menu.width)
            menu.close(); menu.error = ""
        }
    }
}
