import QtQuick
import QtTest
import Rill

// Sidebar selection across folder toggles and rebuilds, N/P from a hidden feed, the feed context menu.
Item {
    id: root
    width: 300; height: 300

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
            compare(shown, ["Refresh", "Always use Reader View", "Rename…", "Remove subscription"])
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
