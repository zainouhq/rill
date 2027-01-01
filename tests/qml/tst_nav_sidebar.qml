import QtQuick
import QtTest
import Rill

// Sidebar selection across folder toggles and rebuilds, N/P from a hidden feed, the feed context menu.
Item {
    id: root
    width: 300; height: 400

    ReaderWindows { id: readers; testCase: tc }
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
        id: tc
        name: "NavSidebar"
        when: windowShown

        function setTechExpanded(on) { const t = rowOf("folder", "Tech"); if (role(t, 11) !== on) App.sidebar.toggleFolder(role(t, 5)); wait(50) }

        // The store and `sb` outlive a test. Start each one, and leave the next file, with the
        // seed's subscriptions and no move or press, even when a test stopped halfway through one.
        function init() { reset() }
        function cleanup() { readers.closeAll() }
        function cleanupTestCase() { reset() }
        function reset() {
            sb.cancelMove()
            mouseRelease(sb, 0, 0)    // always: the press may have been in a window that is gone
            root.width = 300
            root.height = 400
            App.accountFilter = 0
            App.viewMode = 0
            TestSeed.clearReadLater()
            TestSeed.resetSubscriptions()
            setTechExpanded(true)
            App.selectView(3, 0)
        }

        function test_folderIconsAfterCollapse_data() {
            return [{tag: "reduced", reduced: true}, {tag: "reduce during collapse", reduced: false, change: true},
                    {tag: "animated", reduced: false}]
        }
        function test_folderIconsAfterCollapse(data) {
            const motion = Style.reduceMotion
            const fallbackDark = Theme.dark
            const account = TestSeed.addDesktopLibrary()
            const list = listView()
            try {
                verify(account > 0)
                Style.reduceMotion = data.reduced
                App.accountFilter = account
                App.viewMode = 1
                const first = rowOf("folder", "Field journals")
                verify(first >= 0)
                function arrow(index) {
                    tryVerify(() => !!list.itemAtIndex(index))
                    const icon = find(list.itemAtIndex(index), c => c instanceof Icon)
                    verify(icon && icon.visible && icon.ready)
                    compare(icon.source, Icons.chevronRight)
                    return icon
                }
                const folder = arrow(first)
                tryCompare(folder, "rotation", 90)
                verify(!folder.Accessible.ignored)
                compare(folder.Accessible.name, "Collapse Field journals")
                const view = App.viewKind
                mouseClick(folder)
                compare(App.viewKind, view, "Toggling the disclosure must not open the folder")
                tryCompare(list, "count", App.sidebar.rowCount())
                compare(rowOf("folder", "Design"), first + 1)
                if (data.change) {
                    tryVerify(() => list.remove.running)
                    Style.reduceMotion = true
                }
                tryCompare(folder, "rotation", 0)
                compare(folder.Accessible.name, "Expand Field journals")
                // A removed feed must not cover the folder that moved up into its place.
                tryVerify(() => !Array.from(list.contentItem.children).some(
                    c => c instanceof SidebarRow && c.index < 0 && c.visible && c.opacity > 0))
                const next = arrow(first + 1)
                tryCompare(next.parent, "y", folder.parent.y + folder.parent.height)
                compare(next.rotation, 90)
                mouseClick(next)
                tryCompare(next, "rotation", 0)
                compare(rowOf("folder", "Computing"), first + 2)
                next.Accessible.pressAction()
                tryCompare(next, "rotation", 90)
                verify(rowOf("folder", "Computing") > first + 2)
                compare(App.viewKind, view)
                mouseClick(next.parent, 100, next.parent.height / 2)
                compare(App.viewKind, 4)
                compare(App.viewId, next.parent.model.itemId)
            } finally {
                App.accountFilter = 0
                App.viewMode = 0
                App.selectView(3, 0)
                TestSeed.clearDesktopLibrary(account, fallbackDark)
                Style.reduceMotion = motion
                compare(rowOf("folder", "Field journals"), -1)
            }
        }

        function makeWindow(options = {}) {
            const win = readers.create(options.width || 480, options.height || 400, true)
            readers.activate(win)
            return win
        }
        function activeWindow(options) {
            const win = makeWindow(options)
            win.ensureFocusVisible(1)
            waitForPanes(win)
            return win
        }
        // The pointer misses a pane that is still sliding into place.
        function waitForPanes(win) {
            const panes = win.parts.panes
            tryVerify(() => [win.parts.accounts, win.parts.sidebar, win.parts.list, win.parts.view].every(
                (pane, i) => pane.x === panes.paneX(i) && pane.width === panes.paneW(i)))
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
        // Read Later tags (RILL-54): F2 renames, renaming onto another tag's name asks to merge, Delete
        // removes the tag. The articles stay, and the open view follows the tag it joined, then Read Later.
        function test_renameMergeAndDeleteTag() {
            const win = activeWindow()
            const first = TestSeed.saveLink("https://saved.example/rust", "Ownership")
            const second = TestSeed.saveLink("https://saved.example/lang", "Grammars")
            try {
                const rust = App.tagArticle(first, "Rust").id
                const lang = App.tagArticle(second, "Languages").id
                App.tagArticle(second, "Rust")
                tryVerify(() => rowOf("tag", "Rust") > rowOf("smart", "Read Later"))
                compare(rowOf("tag", "Languages"), rowOf("smart", "Read Later") + 1)    // by name, under Read Later
                win.parts.sidebar.selectRow(rowOf("tag", "Rust"))
                compare(App.viewKind, 7)
                win.ensureFocusVisible(1)
                keyClick(Qt.Key_F2)
                const dialog = findChild(win.contentItem, "tagDialog")
                verify(dialog.open)
                const name = findChild(dialog, "tagName")
                verify(name.inputFocused)
                compare(name.text, "Rust")
                name.text = "  rust  "                                   // another spelling of itself: a rename
                keyClick(Qt.Key_Return)
                tryVerify(() => !dialog.open)
                tryVerify(() => rowOf("tag", "rust") >= 0)
                compare(App.viewId, rust)
                keyClick(Qt.Key_F2)
                tryVerify(() => dialog.open)
                name.text = "LANGUAGES"
                keyClick(Qt.Key_Return)
                verify(dialog.open)                                      // another tag's name: asks first
                compare(dialog.title, "Merge tags?")
                verify(findChild(dialog, "tagMessage").text.indexOf("“Languages”") >= 0)
                verify(findChild(dialog, "tagConfirm").activeFocus)
                compare(rowOf("tag", "rust") >= 0, true)
                keyClick(Qt.Key_Return)
                tryVerify(() => !dialog.open && win.parts.sidebar.activeFocus)
                compare(rowOf("tag", "rust"), -1)
                compare(App.viewKind, 7)
                compare(App.viewId, lang)
                compare(win.parts.sidebar.currentRow, rowOf("tag", "Languages"))
                compare(App.tagDetails(lang).items, 2)                   // the article with both is counted once
                keyClick(Qt.Key_Delete)
                tryVerify(() => dialog.open)
                compare(dialog.title, "Delete tag?")
                verify(findChild(dialog, "tagMessage").text.indexOf("2 saved articles") >= 0)
                keyClick(Qt.Key_Escape)                                  // cancel keeps it
                tryVerify(() => !dialog.open)
                verify(rowOf("tag", "Languages") >= 0)
                keyClick(Qt.Key_Delete)
                tryVerify(() => dialog.open)
                keyClick(Qt.Key_Return)
                tryVerify(() => rowOf("tag", "Languages") < 0)
                compare(App.viewKind, 2)
                compare(App.articleDetails(first).title, "Ownership")      // no article deleted
                compare(App.articleDetails(second).title, "Grammars")
                compare(App.tags().length, 0)
            } finally {
                TestSeed.clearReadLater()
            }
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
        function test_addressEditKeepsMoveWhileDialogOpen() {
            const win = activeWindow()
            const folder = App.saveFolder(0, "Work", 0)
            const id = TestSeed.addFeedWithUnread(1)
            try {
                wait(100) // Let the article delegates finish loading before the model changes.
                App.selectView(5, id)
                keyClick(Qt.Key_F2)
                verify(win.modal)
                const address = findChild(win.contentItem, "subscriptionUrl")
                const url = TestSeed.servePage("<rss><channel><title>New</title></channel></rss>")
                address.text = url
                // Commit a move while the editor still shows its original root choice.
                verify(App.sidebar.reorder(rowOf("feed", "Bulk"), rowOf("folder", "Work"), "inside"))
                compare(App.feedDetails(id).folderId, folder)
                keyClick(Qt.Key_Return)
                tryVerify(() => !win.modal)
                compare(App.feedDetails(id).url, url)
                compare(App.feedDetails(id).folderId, folder)

                // Choosing the root explicitly must still move the feed.
                keyClick(Qt.Key_F2)
                verify(win.modal)
                keyClick(Qt.Key_Tab)
                keyClick(Qt.Key_Tab)
                keyClick(Qt.Key_Up)
                keyClick(Qt.Key_Up)
                keyClick(Qt.Key_Return)
                tryVerify(() => !win.modal)
                compare(App.feedDetails(id).folderId, 0)
            } finally {
                App.selectView(3, 0)
                TestSeed.removeFeed(id)
                TestSeed.removeFolder(folder)
            }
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
        function test_removalSaysHowManyRulesGo() {
            const feed = TestSeed.localFeedId("https://beta.example/feed")
            const folder = TestSeed.putInFolder(feed, "Places")
            const local = App.ruleScopes().find(s => s.kind === "account").key.split(":")[1]
            const win = makeWindow({ height: 600 })
            try {
                const rule = scope => compare(App.saveHideRule({ pattern: "nothing", title: true, enabled: true, scope: scope }), "")
                const message = findChild(win.contentItem, "removalMessage")
                const asked = (kind, id) => {
                    App.selectView(kind, id)
                    win.focusPane(1)
                    tryVerify(() => win.parts.sidebar.activeFocus)
                    keyClick(Qt.Key_Delete)
                    verify(win.modal)
                    const text = message.text
                    keyClick(Qt.Key_Escape)
                    tryVerify(() => !win.modal)
                    return text
                }
                rule("")
                compare(asked(4, folder), "Its feeds and subfolders will move up one level.")
                compare(asked(5, feed).indexOf("rule"), -1)
                rule("folder:" + folder)
                compare(asked(4, folder), "Its feeds and subfolders will move up one level. 1 rule that applies only there is removed too.")
                rule("feed:" + feed); rule("feed:" + feed)
                verify(asked(5, feed).endsWith("? 2 rules that apply only there are removed too."), message.text)
                win.parts.settings.removeAccount(Number(local))
                verify(win.modal)
                const question = it => it.open && typeof it.message === "string" ? it.message
                                     : Array.from(it.children).reduce((found, child) => found || question(child), "")
                compare(question(win.contentItem), "Remove this account and its articles from Rill? 3 rules that apply only there are removed too.")
                keyClick(Qt.Key_Escape)
                tryVerify(() => !win.modal)
                compare(App.hideRules.length, 4)
            } finally {
                TestSeed.clearHideRules()
                TestSeed.removeFolder(folder)
                App.selectView(3, 0)
            }
        }
        function test_remoteCategoryEditor() {
            const account = TestSeed.addRemoteAccount(false, true)
            const id = TestSeed.addRemoteCategory(account, "World")
            verify(id > 0)
            const win = makeWindow()
            try {
                App.accountFilter = account
                // The same card edits feeds and categories. A feed's destination
                // must leave the Tab order when the next editor is for a category.
                const feed = role(rowOf("feed", "Remote feed"), 5)
                verify(feed > 0)
                App.selectView(5, feed)
                win.focusPane(1)
                keyClick(Qt.Key_F2)
                tryVerify(() => win.modal)
                const category = findChild(win.contentItem, "subscriptionCategory")
                keyClick(Qt.Key_Tab)
                verify(category.inputFocused)
                keyClick(Qt.Key_Escape)
                verify(!win.modal)
                App.selectView(4, id)
                compare(App.viewId, id)
                win.focusPane(1)
                tryVerify(() => win.parts.sidebar.activeFocus)
                // F2 renames the category; there is no local folder list to pick from.
                keyClick(Qt.Key_F2)
                verify(win.modal)
                const title = findChild(win.contentItem, "subscriptionTitle")
                tryVerify(() => title.inputFocused)
                compare(title.text, "World")
                verify(!findChild(win.contentItem, "subscriptionCategory").visible)
                keyClick(Qt.Key_Tab)
                compare(win.activeFocusItem.label, "Cancel (Esc)")
                keyClick(Qt.Key_Backtab)
                verify(title.inputFocused)
                title.text = " "
                keyClick(Qt.Key_Return)
                verify(win.modal)
                keyClick(Qt.Key_Escape)
                tryVerify(() => !win.modal && win.parts.sidebar.activeFocus)
                // Delete previews where the feeds go.
                keyClick(Qt.Key_Delete)
                verify(win.modal)
                const message = findChild(win.contentItem, "removalMessage")
                verify(message.text.indexOf("Its feed moves to the default category") >= 0)
                verify(message.text.indexOf("No articles are deleted") >= 0)
                keyClick(Qt.Key_Escape)
                tryVerify(() => !win.modal && win.parts.sidebar.activeFocus)
                compare(App.viewId, id)
            } finally {
                App.accountFilter = 0
                App.selectView(3, 0)
                TestSeed.removeAccount(account)
            }
        }
        function test_minifluxCategoryRemovalIsProtected() {
            const account = TestSeed.addRemoteAccount(false, false, "miniflux")
            const full = TestSeed.addRemoteCategory(account, "World")
            const empty = TestSeed.addRemoteCategory(account, "Spare", false)
            const lone = TestSeed.addRemoteAccount(false, false, "miniflux")
            const only = TestSeed.addRemoteCategory(lone, "All", false)
            verify(full > 0 && empty > 0 && only > 0)
            const win = makeWindow()
            try {
                App.accountFilter = account
                App.selectView(4, full)
                win.focusPane(1)
                tryVerify(() => win.parts.sidebar.activeFocus)
                // Miniflux would delete the category's feeds: removal is refused up front.
                keyClick(Qt.Key_Delete)
                verify(win.modal)
                const message = findChild(win.contentItem, "removalMessage")
                verify(message.text.indexOf("Miniflux would delete its feed") >= 0)
                verify(message.text.indexOf("Move or unsubscribe it first") >= 0)
                verify(!findChild(win.contentItem, "removalConfirm").enabled)
                // Enter lands on Cancel, so the category and its feed stay.
                keyClick(Qt.Key_Return)
                tryVerify(() => !win.modal && win.parts.sidebar.activeFocus)
                compare(App.remoteFolderDetails(full).feeds, 1)
                verify(!App.syncing)
                App.selectView(4, empty)
                tryVerify(() => win.parts.sidebar.activeFocus)
                keyClick(Qt.Key_Delete)
                verify(win.modal)
                verify(message.text.indexOf("Delete this empty category") >= 0)
                verify(message.text.indexOf("default category") < 0)
                verify(findChild(win.contentItem, "removalConfirm").enabled)
                keyClick(Qt.Key_Escape)
                tryVerify(() => !win.modal)
                // Miniflux needs at least one category, even an empty one.
                App.accountFilter = lone
                App.selectView(4, only)
                win.focusPane(1)
                tryVerify(() => win.parts.sidebar.activeFocus)
                keyClick(Qt.Key_Delete)
                verify(win.modal)
                verify(message.text.indexOf("at least one category") >= 0)
                verify(!findChild(win.contentItem, "removalConfirm").enabled)
                keyClick(Qt.Key_Escape)
                tryVerify(() => !win.modal)
            } finally {
                App.accountFilter = 0
                App.selectView(3, 0)
                TestSeed.removeAccount(account)
                TestSeed.removeAccount(lone)
            }
        }
        function test_createRenameAndMoveFolder() {
            const win = makeWindow()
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
                const win = makeWindow()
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
        function test_moveSource_data() { return [{tag: "escape", escape: true}, {tag: "reset", reset: true}, {tag: "switch to drag", reset: false}] }
        function test_moveSource(data) {
            const motion = App.settings.reduceMotion
            const lv = listView()
            const tmp = App.saveFolder(0, "A new folder", 0)
            const bulk = TestSeed.addFeedWithUnread(1)
            try {
                App.settings.reduceMotion = true
                root.height = 540
                wait(150)
                const beta = rowOf("feed", "Beta")
                const id = role(beta, 5)
                if (data.escape) sb.forceActiveFocus()
                else if (!data.reset) sb.startMove(beta)
                const before = lv.itemAtIndex(data.reset || data.escape ? beta : rowOf("feed", "Bulk"))
                const from = before.mapToItem(sb, 70, before.height / 2)
                mousePress(sb, from.x, from.y)
                if (data.escape) keyClick(Qt.Key_Escape)
                if (data.reset) TestSeed.removeFolder(tmp)
                wait(100)
                const tech = lv.itemAtIndex(rowOf("folder", "Tech"))
                const to = tech.mapToItem(sb, 70, tech.height / 2)
                mouseMove(sb, from.x, from.y - 22)
                mouseMove(sb, to.x, to.y)
                mouseRelease(sb, to.x, to.y)
                wait(100)
                compare(App.feedDetails(bulk).folderId, 0)
                compare(App.feedDetails(id).folderId, data.reset || data.escape ? 0 : role(rowOf("folder", "Tech"), 5))
            } finally {
                sb.cancelMove()
                if (!data.reset) TestSeed.removeFolder(tmp)
                TestSeed.removeFeed(bulk)
                const beta = role(rowOf("feed", "Beta"), 5)
                if (App.feedDetails(beta).folderId) App.editFeed(beta, "Beta", App.feedDetails(beta).url, 0)
                root.height = 400
                App.settings.reduceMotion = motion
            }
        }
        function test_cancelUntilRelease_data() {
            return [{tag: "tap", tap: true}, {tag: "drag"}, {tag: "reset during drag", reset: true},
                    {tag: "picker", picker: true}, {tag: "reset in picker", picker: true, reset: true}]
        }
        function test_cancelUntilRelease(data) {
            const win = activeWindow({width: 1080, height: 620})
            const sidebar = win.parts.sidebar
            const lv = find(sidebar, c => c.itemAtIndex !== undefined)
            const alpha = role(rowOf("feed", "Alpha"), 5)
            const tech = App.feedDetails(alpha).folderId
            const beta = role(rowOf("feed", "Beta"), 5)
            App.selectView(5, alpha)
            tryCompare(sidebar, "currentRow", rowOf("feed", "Alpha"))
            compare(win.focusedPane, 1)
            if (data.picker) {
                sidebar.startMove(rowOf("feed", "Beta"))
                tryCompare(sidebar, "picking", true)
            }
            tryVerify(() => !!lv.itemAtIndex(rowOf("feed", "Beta")))
            const item = lv.itemAtIndex(rowOf("feed", "Beta"))
            const pt = item.mapToItem(sidebar, 70, item.height / 2)
            mousePress(sidebar, pt.x, pt.y)
            if (!data.tap && !data.picker) {
                mouseMove(sidebar, pt.x, pt.y - 24)
                mouseMove(sidebar, pt.x, pt.y)
                tryCompare(sidebar, "reordering", true)
            }
            const tmp = data.reset ? TestSeed.addFeedWithUnread(1) : 0
            if (!data.reset) keyClick(Qt.Key_Escape)
            if (!data.tap) keyClick(Qt.Key_M, Qt.ControlModifier)
            const cancelled = !sidebar.reordering
            if (data.picker) {
                mouseMove(sidebar, pt.x, pt.y - 24)
                mouseMove(sidebar, pt.x, pt.y)
            }
            mouseRelease(sidebar, pt.x, pt.y)
            if (tmp) TestSeed.removeFeed(tmp)
            verify(cancelled)
            compare(win.focusedPane, 1)
            compare(App.viewId, alpha)
            compare(App.feedDetails(alpha).folderId, tech)
            compare(App.feedDetails(beta).folderId, 0)
            verify(!sidebar.reordering)
            if (data.tap) {
                mouseClick(sidebar, pt.x, pt.y)
                tryCompare(App, "viewId", beta)
                tryCompare(win, "focusedPane", 2)
                return
            }
            keyClick(Qt.Key_M, Qt.ControlModifier)
            tryCompare(sidebar, "picking", true)
            keyClick(Qt.Key_Escape)
        }

        function test_invalidPointerDrop() {
            const remote = TestSeed.addRemoteAccount()
            const child = App.saveFolder(0, "Child", role(rowOf("folder", "Tech"), 5))
            const lv = listView()
            try {
                root.height = 540
                wait(200)
                const tech = rowOf("folder", "Tech")
                for (const target of [rowOf("folder", "Child"), rowOf("account", "Remote")]) {
                    verify(target > tech)
                    const from = lv.itemAtIndex(tech), to = lv.itemAtIndex(target)
                    const a = from.mapToItem(sb, 70, from.height / 2)
                    const b = to.mapToItem(sb, 70, to.height / 2)
                    mousePress(sb, a.x, a.y)
                    mouseMove(sb, a.x, a.y + 22)
                    mouseMove(sb, b.x, b.y)
                    const aimed = sb.targetRow, valid = sb.validDrop
                    mouseRelease(sb, b.x, b.y)
                    compare(aimed, target)
                    verify(!valid)
                    compare(rowOf("folder", "Tech"), tech)
                    compare(App.folderDetails(child).parentId, role(tech, 5))
                }
            } finally {
                TestSeed.removeFolder(child)
                TestSeed.removeAccount(remote)
                root.height = 400
            }
        }

        function test_dropKeepsMovedRowVisible() {
            const lv = listView(), ids = []
            try {
                // Keep manual sibling ranks confined to this fixture.
                const parent = App.saveFolder(0, "Work", 0)
                ids.push(parent)
                for (let i = 10; i < 30; ++i) ids.push(App.saveFolder(0, "Item " + i, parent))
                const ix = App.sidebar.rowForView(4, ids[20])
                lv.positionViewAtEnd()
                tryVerify(() => lv.contentY > 200 && !!lv.itemAtIndex(ix))
                const from = lv.itemAtIndex(ix), to = lv.itemAtIndex(ix - 2)
                const a = from.mapToItem(sb, 75, from.height / 2)
                const b = to.mapToItem(sb, 75, 3)
                mousePress(sb, a.x, a.y)
                mouseMove(sb, a.x, a.y - 23)
                mouseMove(sb, b.x, b.y)
                mouseRelease(sb, b.x, b.y)
                wait(250)
                compare(App.sidebar.rowForView(4, ids[20]), ix - 2)
                compare(sb.currentRow, 0)
                const moved = lv.itemAtIndex(ix - 2)
                verify(moved && moved.y >= lv.contentY && moved.y < lv.contentY + lv.height)
            } finally {
                while (ids.length) TestSeed.removeFolder(ids.pop())
            }
        }

        function test_arrowAfterSmartHover() {
            const lv = listView()
            mouseMove(sb, 50, 180)
            sb.startMove(rowOf("feed", "Beta"))
            try {
                wait(100)
                lv.positionViewAtBeginning()
                const first = lv.itemAtIndex(0)
                const pos = first.mapToItem(sb, 70, first.height / 2)
                mouseMove(sb, pos.x, pos.y)
                keyClick(Qt.Key_Up)
                verify(sb.targetRow > 0)
            } finally { sb.cancelMove() }
        }
        function test_expandThroughConflict_data() {
            return [{tag: "hover", pointer: true}, {tag: "keyboard", pointer: false}]
        }
        function test_expandThroughConflict(data) {
            const news = App.saveFolder(0, "News", 0)
            const parent = App.saveFolder(0, "Parent", 0)
            const duplicate = App.saveFolder(0, "News", parent)
            const child = App.saveFolder(0, "Child", parent)
            try {
                if (!App.sidebar.isCollapsed(parent)) App.sidebar.toggleFolder(parent)
                sb.startMove(App.sidebar.rowForView(4, news))
                verify(sb.reordering)
                const row = App.sidebar.rowForView(4, parent)
                sb.aim(row, "before", false)
                if (data.pointer) sb.aim(row, "inside", true)
                else keyClick(Qt.Key_Right)
                verify(!sb.validDrop)
                tryVerify(() => !App.sidebar.isCollapsed(parent), 1500)
                verify(!sb.validDrop)
                if (!data.pointer) verify(listView().itemAtIndex(row).invalidTarget)
                sb.aim(App.sidebar.rowForView(4, child), "inside", data.pointer)
                verify(sb.validDrop)
                sb.finishMove()
                compare(App.folderDetails(news).parentId, child)
            } finally {
                sb.cancelMove()
                for (const id of [news, duplicate, child, parent]) TestSeed.removeFolder(id)
            }
        }
        function test_keyboardMoveIgnoresStationaryMouse() {
            const win = activeWindow({width: 1080, height: 620})
            const sidebar = win.parts.sidebar
            const lv = find(sidebar, c => c.itemAtIndex !== undefined)
            const beta = rowOf("feed", "Beta")
            App.selectView(5, role(beta, 5))
            tryCompare(sidebar, "currentRow", beta)
            tryVerify(() => !!lv.itemAtIndex(rowOf("folder", "Tech")))
            const tech = lv.itemAtIndex(rowOf("folder", "Tech"))
            const hover = Array.from(sidebar.data).find(c => c instanceof HoverHandler)
            mouseMove(tech, 70, tech.height / 2, 5, Qt.NoButton)
            tryVerify(() => hover.hovered) // Deliver hover before the picker opens.
            keyClick(Qt.Key_M, Qt.ControlModifier)
            tryCompare(sidebar, "picking", true)
            wait(100) // Allow synthetic hover on enabling the mouse area.
            compare(sidebar.targetRow, beta)
            const hint = find(sidebar, c => typeof c.text === "string" && c.text.includes("↑↓ Target"))
            verify(hint && hint.text.includes("Home") && !hint.text.includes("Enter"))
            keyClick(Qt.Key_Up)
            verify(hint.text.includes("Enter"))
            compare(sidebar.targetRow, rowOf("feed", "Alpha"))
            keyClick(Qt.Key_Escape)
        }

        function test_reorderKeys_data() { return test_keyboardManagement_data() }
        function test_reorderKeys(data) {
            const feed = TestSeed.addFeedWithUnread(1)
            const motion = App.settings.reduceMotion
            try {
                verify(TestSeed.setTheme(data.dark, data.size))
                App.settings.reduceMotion = true
                const win = makeWindow()
                const sidebar = win.parts.sidebar
                win.ensureFocusVisible(1)
                wait(100) // allow the initial article delegates to finish loading
                App.selectView(5, feed)
                tryCompare(sidebar, "currentRow", rowOf("feed", "Bulk"))
                keyClick(Qt.Key_M, Qt.ControlModifier)
                tryCompare(sidebar, "reordering", true)
                keyClick(Qt.Key_Up)
                keyPress(Qt.Key_Escape)
                TestSeed.repeatKey(Qt.Key_Escape)
                keyRelease(Qt.Key_Escape)
                compare(win.focusedPane, 1)
                compare(App.viewId, feed)
                verify(!sidebar.reordering)
                verify(rowOf("feed", "Bulk") > rowOf("feed", "Beta"))

                // Move before Beta, then into Tech, then out to the account root.
                keyClick(Qt.Key_M, Qt.ControlModifier)
                keyClick(Qt.Key_Up)
                keyPress(Qt.Key_Return)
                TestSeed.repeatKey(Qt.Key_Return)
                keyRelease(Qt.Key_Return)
                compare(win.focusedPane, 1)
                tryCompare(sidebar, "currentRow", rowOf("feed", "Beta") - 1)
                compare(App.viewId, feed)
                keyClick(Qt.Key_M, Qt.ControlModifier)
                keyClick(Qt.Key_Up)
                keyClick(Qt.Key_Up)
                keyClick(Qt.Key_Right)
                keyClick(Qt.Key_Return)
                compare(App.feedDetails(feed).folderId, role(rowOf("folder", "Tech"), 5))
                compare(App.viewId, feed)
                keyClick(Qt.Key_M, Qt.ControlModifier)
                keyClick(Qt.Key_Home)
                keyClick(Qt.Key_Return)
                tryCompare(sidebar, "currentRow", rowOf("feed", "Beta") + 1)
                compare(role(sidebar.currentRow, 4), 1)
                compare(App.viewId, feed)
                compare(win.focusedPane, 1)
                verify(sidebar.activeFocus)

                // Moving Tech down skips its child Alpha. Move it back up by ID.
                const tech = role(rowOf("folder", "Tech"), 5)
                App.selectView(4, tech)
                keyClick(Qt.Key_M, Qt.ControlModifier)
                keyClick(Qt.Key_Down)
                keyClick(Qt.Key_Return)
                tryCompare(sidebar, "currentRow", rowOf("feed", "Beta") + 1)
                compare(App.viewId, tech)
                compare(rowOf("feed", "Alpha"), sidebar.currentRow + 1)
                keyClick(Qt.Key_M, Qt.ControlModifier)
                keyClick(Qt.Key_Up)
                keyClick(Qt.Key_Return)
                tryCompare(sidebar, "currentRow", rowOf("feed", "Beta") - 2)
                compare(App.viewId, tech)
            } finally {
                App.selectView(3, 0)
                TestSeed.removeFeed(feed)
                App.settings.reduceMotion = motion
                TestSeed.setTheme(true, 12)
            }
        }

        function test_reorderWheel_data() { return [{tag: "drag", drag: true}, {tag: "picker", drag: false}] }
        function test_reorderWheel(data) {
            const ids = [], lv = listView(), motion = Style.reduceMotion
            try {
                Style.reduceMotion = true
                root.height = data.drag ? 312 : 370
                for (let i = 0; i < 10; ++i) ids.push(App.saveFolder(0, "Item " + i, 0))
                const row = rowOf("folder", "Item 4")
                lv.positionViewAtIndex(row - 2, ListView.Beginning)
                tryVerify(() => !!lv.itemAtIndex(row + 2))
                const item = lv.itemAtIndex(row + 2), folder = lv.itemAtIndex(row)
                const from = item.mapToItem(sb, 80, item.height / 2)
                const to = folder.mapToItem(sb, 80, folder.height / 2)
                if (data.drag) {
                    mousePress(sb, from.x, from.y)
                    mouseMove(sb, from.x, from.y - 20)
                } else {
                    sb.startMove(row + 2)
                    mouseMove(sb, to.x - 20, to.y - 15)
                }
                mouseMove(sb, to.x, to.y)
                tryCompare(sb, "validDrop", true)
                compare(sb.targetRow, row)
                const initialY = lv.contentY
                mouseWheel(sb, to.x, to.y, 0, 168)
                tryVerify(() => lv.contentY < initialY && !lv.moving)
                const release = lv.indexAt(to.x, to.y - lv.y + lv.contentY)
                verify(release < row)
                const target = lv.itemAtIndex(release)
                const fraction = (to.y - lv.y + lv.contentY - target.y) / target.height
                const targetId = target.model.itemId
                const indicated = sb.targetRow
                if (data.drag) mouseRelease(sb, to.x, to.y)
                else mouseClick(sb, to.x, to.y)
                tryCompare(sb, "reordering", false)
                compare(indicated, release)
                if (fraction < 0.25 || fraction > 0.75)
                    compare(rowOf("folder", "Item 6"), release + (fraction > 0.75 ? 1 : 0))
                else
                    compare(App.folderDetails(ids[6]).parentId, targetId)
            } finally {
                sb.cancelMove()
                root.height = 400
                while (ids.length) TestSeed.removeFolder(ids.pop())
                Style.reduceMotion = motion
            }
        }

        function test_folderDragAtBreakpoints_data() {
            return [480, 699, 700, 1099, 1100].map(w => ({tag: String(w), w}))
        }
        function test_folderDragAtBreakpoints(data) {
            const motion = App.settings.reduceMotion
            const width = App.settings.sidebarWidth
            const parent = App.saveFolder(0, "Library", 0)
            const target = App.saveFolder(0, "A", parent)
            const source = App.saveFolder(0, "B", parent)
            try {
                App.settings.reduceMotion = true
                App.settings.sidebarWidth = Style.sidebarMin
                verify(TestSeed.setTheme(false, 20))
                const win = activeWindow({width: data.w})
                const pane = win.parts.sidebar
                tryVerify(() => pane.activeFocus)
                App.selectView(4, source)
                const lv = find(pane, c => c.model === App.sidebar)
                const row = App.sidebar.rowForView(4, source)
                tryCompare(pane, "currentRow", row)
                lv.positionViewAtIndex(row, ListView.End)
                const a = lv.itemAtIndex(row)
                const b = lv.itemAtIndex(App.sidebar.rowForView(4, target))
                const from = a.mapToItem(pane, 70, a.height / 2)
                const to = b.mapToItem(pane, 70, b.height / 2)
                verify(to.y >= lv.y && from.y < lv.y + lv.height)
                mousePress(pane, from.x, from.y)
                mouseMove(pane, from.x, from.y - 20)
                mouseMove(pane, to.x, to.y)
                tryCompare(pane, "validDrop", true)
                mouseRelease(pane, to.x, to.y)
                tryVerify(() => App.folderDetails(source).parentId === target)
                tryCompare(pane, "currentRow", App.sidebar.rowForView(4, source))
                compare(App.viewId, source)
                verify(pane.activeFocus && win.visiblePanes().includes(win.focusedPane))
                keyClick(Qt.Key_K)
                compare(App.viewId, target)
            } finally {
                App.selectView(3, 0)
                TestSeed.removeFolder(source)
                TestSeed.removeFolder(target)
                TestSeed.removeFolder(parent)
                App.settings.sidebarWidth = width
                App.settings.reduceMotion = motion
                TestSeed.setTheme(true, 12)
            }
        }

        function test_reorderDrag() {
            const feed = TestSeed.addFeedWithUnread(1)
            const lv = listView()
            const motion = Style.reduceMotion
            try {
                Style.reduceMotion = true
                root.width = Style.sidebarMin
                sb.selectRow(rowOf("feed", "Beta"))
                const selected = App.viewId
                setTechExpanded(false)
                const tech = lv.itemAtIndex(rowOf("folder", "Tech"))
                const bulk = lv.itemAtIndex(rowOf("feed", "Bulk"))
                const start = bulk.mapToItem(sb, 70, bulk.height / 2)
                const end = tech.mapToItem(sb, 70, tech.height / 2)
                mousePress(sb, start.x, start.y)
                mouseMove(sb, start.x, start.y - 20)
                mouseMove(sb, end.x, end.y)
                tryCompare(sb, "reordering", true)
                tryVerify(() => rowOf("feed", "Alpha") >= 0)
                keyClick(Qt.Key_Escape)
                mouseRelease(sb, end.x, end.y)
                tryCompare(sb, "reordering", false)
                compare(role(rowOf("feed", "Bulk"), 4), 1)
                const from = bulk.mapToItem(sb, 70, bulk.height / 2)
                mousePress(sb, from.x, from.y)
                mouseMove(sb, from.x, from.y - 20)
                mouseMove(sb, end.x, end.y)
                tryCompare(sb, "validDrop", true)
                // No intervening motion event before releasing over blank space.
                mouseRelease(sb, end.x, sb.height - 2)
                tryCompare(sb, "reordering", false)
                compare(App.feedDetails(feed).folderId, 0)
                mousePress(sb, from.x, from.y)
                mouseMove(sb, from.x, from.y - 20)
                mouseMove(sb, end.x, end.y)
                mouseRelease(sb, end.x, end.y)
                tryVerify(() => App.feedDetails(feed).folderId === role(rowOf("folder", "Tech"), 5))
                tryCompare(sb, "currentRow", rowOf("feed", "Beta"))
                compare(App.viewId, selected)
            } finally {
                App.selectView(3, 0)
                TestSeed.removeFeed(feed)
                root.width = 300
                Style.reduceMotion = motion
            }
        }

        function test_reorderMenuAndEdges() {
            const feed = TestSeed.addFeedWithUnread(1)
            const lv = listView()
            try {
                sb.selectRow(rowOf("feed", "Alpha"))
                const selected = App.viewId
                tryVerify(() => !!lv.itemAtIndex(rowOf("feed", "Bulk")))
                const bulk = lv.itemAtIndex(rowOf("feed", "Bulk"))
                mouseClick(bulk, 60, bulk.height / 2, Qt.RightButton)
                const menu = find(sb, c => c.editable !== undefined && c.isFeed !== undefined, "data")
                tryVerify(() => menu.opened)
                let action
                for (let i = 0; i < menu.count; ++i)
                    if (menu.itemAt(i).text === "Reorder…") action = menu.itemAt(i)
                verify(!!action)
                tryVerify(() => menu.height > 0 && action.y > 0)
                mouseClick(action)
                tryCompare(sb, "picking", true)
                const tech = lv.itemAtIndex(rowOf("folder", "Tech"))
                mouseClick(tech, 70, 2)
                tryVerify(() => rowOf("feed", "Bulk") === rowOf("folder", "Tech") - 1)
                compare(App.viewId, selected)

                root.height = 198
                lv.positionViewAtIndex(rowOf("feed", "Bulk"), ListView.Beginning)
                tryVerify(() => lv.contentY > lv.originY)
                const row = lv.itemAtIndex(rowOf("feed", "Bulk"))
                const p = row.mapToItem(sb, 70, row.height / 2)
                mousePress(sb, p.x, p.y)
                mouseMove(sb, p.x, p.y + 24)
                mouseMove(sb, p.x, lv.y + lv.height - 2)
                tryCompare(sb, "reordering", true)
                tryVerify(() => lv.atYEnd)
                mouseMove(sb, p.x, lv.y + 2)
                tryVerify(() => lv.atYBeginning)
                mouseRelease(sb, p.x, lv.y + 2)
                tryCompare(sb, "reordering", false)
                compare(rowOf("feed", "Bulk"), rowOf("folder", "Tech") - 1)
                compare(App.viewId, selected)
            } finally {
                sb.cancelMove()
                root.height = 400
                App.selectView(3, 0)
                TestSeed.removeFeed(feed)
            }
        }

        function test_todayFollowsTheTopRow_data() {
            return [{tag: "dark12", dark: true, size: 12}, {tag: "light20", dark: false, size: 20}]
        }
        function test_todayFollowsTheTopRow(data) {
            try {
                verify(TestSeed.setTheme(data.dark, data.size))
                const win = activeWindow()
                const sidebar = win.parts.sidebar
                tryVerify(() => sidebar.activeFocus)
                wait(100) // let the article list finish incubating rows before changing its model
                compare(App.viewKind, 3)
                keyClick(Qt.Key_Down)
                compare(App.viewKind, 6); compare(sidebar.currentRow, rowOf("smart", "Today"))
                verify(sidebar.activeFocus)
                compare(App.articles.count, 0)                       // the seeded articles are from 2025
                const lv = find(sidebar, c => c.contentY !== undefined && c.currentIndex !== undefined)
                const label = find(lv.itemAtIndex(sidebar.currentRow), c => c.text === "Today" && c.truncated !== undefined)
                verify(label && label.visible && !label.truncated)
                keyClick(Qt.Key_Down); compare(App.viewKind, 2)
                keyClick(Qt.Key_Up); compare(App.viewKind, 6)
                verify(sidebar.activeFocus)
            } finally {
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
        function test_openHiddenFeed() {
            const win = activeWindow({width: 1100, height: 500})
            win.focusPane(2)
            const heading = findChild(win.parts.list, "viewTitle")
            const id = role(rowOf("feed", "Alpha"), 5)
            setTechExpanded(false)
            try {
                App.selectView(5, id)
                compare(App.viewId, id)
                compare(sb.currentRow, -1)
                compare(heading.text, "Alpha")
                verify(App.renameFeed(id, "Updated Alpha"))
                tryCompare(heading, "text", "Updated Alpha")
                verify(App.renameFeed(id, "Alpha\nTwo\nThree\nFour"))
                tryCompare(heading, "text", "Alpha\nTwo\nThree\nFour")
                compare(heading.lineCount, 1)
                verify(heading.paintedHeight <= heading.parent.height)
                compare(sb.currentRow, -1)
                keyClick(Qt.Key_P)
                compare(heading.text, "Tech")
                verify(!role(sb.currentRow, 11))
            } finally {
                App.renameFeed(id, "Alpha")
            }
        }
        function test_nextPreviousFromFeedHiddenInCollapsedFolder() {
            const alphaId = role(rowOf("feed", "Alpha"), 5), techId = role(rowOf("folder", "Tech"), 5)
            if (App.feedDetails(alphaId).folderId === undefined) skip("needs App.feedDetails().folderId")
            sb.selectRow(rowOf("feed", "Alpha")); setTechExpanded(false)
            compare(sb.currentRow, -1)
            compare(App.sidebar.heldTitle, "Alpha")
            sb.next()                                                // continues after the folder, not from the top
            compare(sb.currentRow, rowOf("folder", "Tech") + 1)
            compare(App.sidebar.heldTitle, role(sb.currentRow, 2))
            setTechExpanded(true); sb.selectRow(rowOf("feed", "Alpha")); setTechExpanded(false)
            sb.previous()                                            // lands on the folder hiding it
            compare(App.viewKind, 4); compare(App.viewId, techId)
            compare(App.sidebar.heldTitle, "Tech")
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
                compare(App.sidebar.heldTitle, "Tech")
                App.selectView(4, middle)
                compare(App.sidebar.heldTitle, "Middle")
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
        // RILL-138: one frame at another scroll position is enough to see, so look at every frame.
        function test_rowsNeverJumpWhenOthersLeaveOrArrive_data() {
            // top: where the feed `at` is before the change, unless the list is scrolled to its end.
            return [{tag: "middle", at: 2, top: 90, leave: 2, open: 3}, {tag: "middle, reduced motion", at: 2, top: 90, leave: 2, open: 3, reduced: true},
                    {tag: "open one above", at: 3, top: 90, leave: 3, open: 2}, {tag: "end", leave: 9, open: 8},
                    {tag: "end, reduced motion", leave: 9, open: 8, reduced: true},
                    {tag: "end, open one out of view", leave: 9, open: 3, reveals: true},
                    {tag: "end, fold a folder", fold: "Culture"}, {tag: "another mode", at: 7, top: 90, leave: 0, mode: 0}, {tag: "another mode, end", leave: 9, mode: 0},
                    {tag: "another order", at: 7, top: 90, order: true}, {tag: "another order, end", order: true},
                    {tag: "open feed moves out of view", order: true, from: 1, to: 3}, {tag: "the one before the open feed moves", order: true, from: 0, to: 1, view: 1},
                    {tag: "open feed moves far", order: true, from: 1, to: 5}, {tag: "open feed moves up", order: true, from: 4, to: 1},
                    {tag: "open feed moves far, reduced motion", order: true, from: 1, to: 5, reduced: true},
                    {tag: "open feed is removed", at: 7, top: 90, leave: 7, removed: true}, {tag: "open feed is removed, end", leave: 11, removed: true},
                    {tag: "open feed is removed out of view", leave: 1, removed: true},
                    {tag: "another mode drops the open feed", at: 7, top: 90, leave: 7, start: 0, mode: 1},
                    {tag: "another mode drops the open feed, end", leave: 9, start: 0, mode: 1},
                    {tag: "last of its folder", at: 1, top: 90, leave: 1, open: 3, folder: true},
                    {tag: "off screen above", at: 7, top: 90, leave: 0, open: 7},
                    {tag: "new feed above", at: 7, top: 90, sync: true}, {tag: "new feed above, end", sync: true},
                    {tag: "new feed above, reduced motion", at: 7, top: 90, sync: true, reduced: true}]
        }
        function test_rowsNeverJumpWhenOthersLeaveOrArrive(data) {
            const motion = Style.reduceMotion, fallbackDark = Theme.dark, account = TestSeed.addDesktopLibrary(), lv = listView()
            const win = lv.Window.window, frames = []
            const places = () => {
                const at = {}
                Array.from(lv.contentItem.children).forEach(c => {
                    if (c instanceof SidebarRow && c.visible && c.index >= 0 && c.y + c.height > lv.contentY && c.y < lv.contentY + lv.height)
                        at[c.model.kind + " " + c.model.title] = c.y - lv.contentY
                })
                return at
            }
            const look = () => frames.push(places())
            const read = id => { App.selectView(5, id); App.setRead(App.articles.articleIdAt(0), true) }
            try {
                verify(account > 0)
                root.height = 300
                App.viewMode = 1
                const feeds = []
                for (let i = 0; i < App.sidebar.rowCount(); ++i)
                    if (role(i, 1) === "feed" && role(i, 10) === account) feeds.push(role(i, 5))
                compare(feeds.length, 12)
                if (data.folder) { read(feeds[0]); read(feeds[2]) }   // leaves one in the first folder
                if (data.leave !== undefined) read(feeds[data.leave])
                if (data.start !== undefined) App.viewMode = data.start
                if (data.from !== undefined) App.selectView(5, feeds[data.view ?? data.from])
                wait(300)
                Style.reduceMotion = !!data.reduced
                lv.positionViewAtEnd()
                if (data.top) {
                    lv.positionViewAtIndex(App.sidebar.rowForView(5, feeds[data.at]), ListView.Beginning)
                    lv.contentY -= data.top
                }
                wait(50)
                const before = App.sidebar.rowCount(), first = places()
                const still = data.reduced || data.mode !== undefined
                const moved = data.order ? "feed " + role(App.sidebar.rowForView(5, feeds[data.from ?? 8]), 2) : ""
                win.afterAnimating.connect(look)
                if (data.sync) TestSeed.addFeedWithUnread(1)
                else if (data.removed) TestSeed.removeFeed(feeds[data.leave])
                else if (data.mode !== undefined) App.viewMode = data.mode
                else if (data.fold) App.sidebar.toggleFolder(role(rowOf("folder", data.fold), 5))
                else if (data.order) verify(App.sidebar.reorder(App.sidebar.rowForView(5, feeds[data.from ?? 8]), App.sidebar.rowForView(5, feeds[data.to ?? 6]), data.to ? "after" : "before"))
                else sb.selectRow(App.sidebar.rowForView(5, feeds[data.open]))
                if (data.mode === undefined) compare(App.sidebar.rowCount(), before + (data.sync ? 1 : data.order ? 0 : data.fold ? -3 : data.folder ? -2 : -1))
                look()                                              // whatever is put right later, a frame can come before it
                win.update()
                wait(400)
                win.afterAnimating.disconnect(look)
                if (data.removed || data.start !== undefined) compare(App.viewKind, 3)
                verify(frames.length > (still || data.leave === undefined || data.removed ? 0 : 1), frames.length + " frames")
                const last = places()
                let followed = 0
                for (const row in first) {
                    if (!(row in last) || row === moved) continue
                    ++followed
                    const low = Math.min(first[row], last[row]) - 1, high = Math.max(first[row], last[row]) + 1
                    if (data.from !== undefined) compare(last[row], first[row])   // all of it happens out of view
                    frames.forEach((at, i) => verify(row in at && (still ? at[row] === last[row] : at[row] >= low && at[row] <= high),
                                                     row + " at " + at[row] + " in frame " + i + ", from " + first[row] + " to " + last[row]))
                }
                verify(followed > 2, followed + " rows")
                // Settled: no gap, overlap or half faded row.
                let y = undefined
                for (let i = 0; i < lv.count; ++i) {
                    const item = lv.itemAtIndex(i)
                    if (!item) { y = undefined; continue }
                    if (y !== undefined) compare(item.y, y)
                    compare(item.opacity, 1)
                    y = item.y + item.height
                }
                verify(lv.contentY >= lv.originY - 1 && lv.contentY <= lv.originY + lv.contentHeight - lv.height + 1)
                compare(sb.currentRow, App.sidebar.rowForView(App.viewKind, App.viewId))
            } finally {
                win.afterAnimating.disconnect(look)
                App.viewMode = 0
                App.selectView(3, 0)
                TestSeed.clearDesktopLibrary(account, fallbackDark)
                Style.reduceMotion = motion
                root.height = 400
            }
        }
        function unreadLibrary(account) {
            const feeds = []
            for (let i = 0; i < App.sidebar.rowCount(); ++i) if (role(i, 1) === "feed" && role(i, 10) === account) feeds.push(role(i, 5))
            return feeds
        }
        // The list slides to its new end while the keys already lead up, out of view.
        function test_quickKeysKeepTheOpenFeedInView_data() {
            return [{tag: "3 keys, 33 ms", keys: 3, ms: 33}, {tag: "3 keys, 90 ms", keys: 3, ms: 90},
                    {tag: "5 keys, 33 ms", keys: 5, ms: 33}, {tag: "5 keys, 90 ms", keys: 5, ms: 90}]
        }
        function test_quickKeysKeepTheOpenFeedInView(data) {
            const lv = listView(), fallbackDark = Theme.dark, account = TestSeed.addDesktopLibrary()
            try {
                root.height = 300
                App.viewMode = 1
                const feeds = unreadLibrary(account)
                App.selectView(5, feeds[8]); App.setRead(App.articles.articleIdAt(0), true)
                wait(300); lv.positionViewAtEnd(); wait(50)
                for (let i = 0; i < data.keys; ++i) { sb.previous(); wait(data.ms) }
                wait(400)
                const row = lv.itemAtIndex(sb.currentRow)
                verify(row && row.selected && sb.currentItem === row)
                verify(row.y >= lv.contentY - 1 && row.y + row.height <= lv.contentY + lv.height + 1, row.y + " in " + lv.contentY + " + " + lv.height)
            } finally {
                App.viewMode = 0
                TestSeed.clearDesktopLibrary(account, fallbackDark)
                root.height = 400
            }
        }
        function test_wheelStopsTheSlide() {
            const lv = listView(), fallbackDark = Theme.dark, account = TestSeed.addDesktopLibrary()
            try {
                root.height = 300
                App.viewMode = 1
                const feeds = unreadLibrary(account)
                App.selectView(5, feeds[9]); App.setRead(App.articles.articleIdAt(0), true)
                wait(300); lv.positionViewAtEnd(); wait(50)
                sb.selectRow(App.sidebar.rowForView(5, feeds[8]))
                wait(50)
                const leaving = Array.from(lv.contentItem.children).filter(c => c instanceof SidebarRow && c.index < 0 && c.visible)
                compare(leaving.length, 1)
                verify(!leaving[0].enabled)                         // the row under it gets the click
                // The first turn may only bring the list back to its end.
                const up = () => lv.contentY < lv.originY + lv.contentHeight - lv.height - 20
                for (let i = 0; i < 20 && !up(); ++i) { mouseWheel(lv, 50, 50, 0, 120); wait(20) }
                verify(up())
                wait(400)
                verify(up(), "pulled back to the end")
            } finally {
                App.viewMode = 0
                TestSeed.clearDesktopLibrary(account, fallbackDark)
                root.height = 400
            }
        }
        function test_quickChangesSettle() {
            const lv = listView(), added = []
            App.viewMode = 1
            try {
                added.push(TestSeed.addFeedWithUnread(1)); wait(50)
                verify(lv.itemAtIndex(rowOf("feed", "Bulk")).opacity < 1)
                added.push(TestSeed.addFeedAround(1, 1, 1)); wait(50)
                TestSeed.removeFeed(added[1]); wait(50)
                added.push(TestSeed.addFeedAround(1, 1, 1))
                sb.selectRow(rowOf("feed", "Bulk")); wait(500)
                let y = lv.itemAtIndex(0).y
                for (let i = 0; i < lv.count; ++i) {
                    const item = lv.itemAtIndex(i)
                    compare(item.opacity, 1); compare(item.y, y)
                    y += item.height
                }
                compare(sb.currentRow, rowOf("feed", "Bulk"))
            } finally { added.forEach(id => TestSeed.removeFeed(id)); App.viewMode = 0 }
        }
        // Rows still fading in below the view when others leave must not stay invisible.
        function test_rowsOutOfViewAppear() {
            const lv = listView(), fallbackDark = Theme.dark
            root.height = 300
            App.viewMode = 1
            const account = TestSeed.addDesktopLibrary()
            try {
                const feeds = []
                for (let i = 0; i < App.sidebar.rowCount(); ++i) if (role(i, 1) === "feed" && role(i, 10) === account) feeds.push(role(i, 5))
                lv.forceLayout()
                feeds.slice(0, 4).forEach(id => { App.selectView(5, id); App.setRead(App.articles.articleIdAt(0), true); lv.forceLayout() })
                App.selectView(3, 0)
                wait(500)
                let seen = 0
                Array.from(lv.contentItem.children).forEach(c => { if (c instanceof SidebarRow && c.index >= 0) { ++seen; compare(c.opacity, 1, c.model.title) } })
                verify(seen > 10, seen + " rows")
            } finally {
                App.viewMode = 0
                TestSeed.clearDesktopLibrary(account, fallbackDark)
                root.height = 400
            }
        }
        function test_scrollSurvivesRebuild() {
            root.height = 188; wait(50)                               // short enough for the seeded rows to scroll
            const lv = listView()
            verify(lv.contentHeight > lv.height + 60)
            lv.contentY = lv.originY + 60; wait(50)
            const row = lv.itemAt(10, lv.contentY), y = row.y - lv.contentY
            const id = TestSeed.addFeedWithUnread(1)                 // structural change: the model rebuilds (store-level, no sync run)
            wait(50); fuzzyCompare(row.y - lv.contentY, y, 1)
            TestSeed.removeFeed(id)
            wait(50); fuzzyCompare(row.y - lv.contentY, y, 1)
            compare(sb.currentRow, rowOf("smart", "All Articles"))
            root.height = 400
        }
        function test_localFeedMenu() {
            const lv = listView(), row = lv.itemAtIndex(rowOf("feed", "Beta"))
            mouseClick(row, 40, row.height / 2, Qt.RightButton)
            const menu = find(sb, c => c.editable !== undefined && c.isFeed !== undefined, "data")
            tryVerify(() => menu.opened)
            verify(menu.editable); compare(menu.error, "")
            const shown = []
            for (let i = 0; i < menu.count; ++i) if (menu.itemAt(i).visible) shown.push(menu.itemAt(i).text)
            compare(shown, ["Refresh", "Default: Feed", "Default: Reader", "Default: Website", "Notify about new articles", "Edit subscription…", "Reorder…", "New folder…", "Remove subscription…"])
            verify(menu.itemAt(2).checkable && menu.itemAt(2).checked)
            compare(menu.itemAt(2).icon.source, Icons.check)
            verify(!menu.itemAt(4).checked)
            const feed = menu.feedId
            try {
                tryVerify(() => menu.itemAt(4).y > menu.itemAt(3).y)
                mouseClick(menu.itemAt(4))
                compare(App.feedDetails(feed).readingMode, "website")
                tryVerify(() => !menu.opened)
                // Alpha still uses Feed, the value the menu last read from Beta before the click.
                verify(sb.openMenu(rowOf("feed", "Alpha"), true))
                tryVerify(() => menu.opened)
                compare(App.feedDetails(menu.feedId).readingMode, "feed")
                verify(menu.itemAt(2).checked && !menu.itemAt(4).checked)
                compare(menu.itemAt(2).icon.source, Icons.check)
                menu.close()
                tryVerify(() => !menu.opened)
                const beta = listView().itemAtIndex(rowOf("feed", "Beta"))
                mouseClick(beta, 40, beta.height / 2, Qt.RightButton)
                tryVerify(() => menu.opened)
                compare(menu.itemAt(4).text, "Default: Website")
                verify(menu.itemAt(4).checkable && menu.itemAt(4).checked)
                compare(menu.itemAt(4).icon.source, Icons.check)
                verify(!menu.itemAt(2).checked)
                compare(menu.itemAt(2).icon.source.toString(), "")
                mouseClick(menu.itemAt(4))
                tryVerify(() => !menu.opened)
                const current = listView().itemAtIndex(rowOf("feed", "Beta"))
                mouseClick(current, 40, current.height / 2, Qt.RightButton)
                tryVerify(() => menu.opened)
                verify(menu.itemAt(4).checked)
            } finally {
                menu.close()
                App.openFeedMenuAction(feed, "reading:feed")
            }
        }
        // RILL-40: Shift+F10 opens the selected row's menu, and a folder's menu refreshes the folder.
        function test_folderMenuFromKeyboard() {
            sb.selectRow(rowOf("folder", "Tech"))
            sb.forceActiveFocus()
            keyClick(Qt.Key_F10, Qt.ShiftModifier)
            const menu = find(sb, c => c.editable !== undefined && c.isFeed !== undefined, "data")
            tryVerify(() => menu.opened)
            verify(menu.isFolder)
            compare(menu.feedId, role(rowOf("folder", "Tech"), 5))
            const shown = []
            for (let i = 0; i < menu.count; ++i) if (menu.itemAt(i).visible) shown.push(menu.itemAt(i).text)
            compare(shown[0], "Refresh folder")
            verify(!menu.itemAt(1).enabled)                 // the harness has no local provider: nothing could refresh
            menu.close()
            tryVerify(() => !menu.opened)
        }
        // The choice is a rule, so Settings and the menu show the same.
        function test_menuAnnouncesAFeedOrAFolder_data() { return [{ tag: "feed", kind: "feed", name: "Beta" }, { tag: "folder", kind: "folder", name: "Tech" }] }
        function test_menuAnnouncesAFeedOrAFolder(data) {
            const menu = find(sb, c => c.editable !== undefined && c.isFeed !== undefined, "data")
            const item = () => { for (let i = 0; i < menu.count; ++i) if (menu.itemAt(i).text === "Notify about new articles") return menu.itemAt(i) }
            const open = () => { verify(sb.openMenu(rowOf(data.kind, data.name), true)); tryVerify(() => menu.opened && item().y > menu.itemAt(1).y) }
            try {
                open()
                verify(item().visible && item().checkable && !item().checked)
                compare(item().icon.source.toString(), "")
                mouseClick(item())
                tryVerify(() => !menu.opened)
                compare(App.hideRules.length, 1)
                const rule = App.hideRules[0]
                compare(rule.scope, data.kind + ":" + role(rowOf(data.kind, data.name), 5))
                verify(rule.acts && rule.notify && rule.enabled && rule.pattern === "")
                open()
                verify(item().checked)
                compare(item().icon.source, Icons.check)
                menu.close()
                tryVerify(() => !menu.opened)
                compare(App.setHideRuleEnabled(rule.id, false), "")       // as Settings does
                open()
                verify(!item().checked)
                mouseClick(item())
                tryVerify(() => !menu.opened)
                verify(App.hideRules.length === 1 && App.hideRules[0].enabled)
                open()
                mouseClick(item())
                tryVerify(() => !menu.opened)
                verify(App.hideRules.length === 1 && !App.hideRules[0].enabled)
            } finally {
                menu.close()
                TestSeed.clearHideRules()
            }
        }
        function test_failingFeedMenu() {
            // The harness can't fail a feed, so set what onMenuRequested reads from feedDetails() (spec §17).
            const menu = find(sb, c => c.editable !== undefined && c.isFeed !== undefined, "data")
            menu.isFeed = true; menu.editable = false; menu.readingMode = "feed"
            menu.error = "HTTP 503 Service Unavailable while fetching https://a-very-long-host-name.example/feed.xml"
            menu.popup(10, 10); tryVerify(() => menu.opened)
            const shown = []
            for (let i = 0; i < menu.count; ++i) if (menu.itemAt(i).visible) shown.push(menu.itemAt(i))
            compare(shown.map(it => it.text), [menu.error, "Retry now", "Default: Feed", "Default: Reader", "Default: Website", "Notify about new articles"])   // no Rename/Remove when not editable
            compare(shown[0].icon.source, Icons.warning)
            compare(shown[2].icon.source, Icons.check)
            verify(!shown[0].enabled); verify(shown[0].contentItem.truncated)                      // shown, elided, not clickable
            verify(menu.width <= 260, "menu grew to " + menu.width)
            menu.close(); menu.error = ""
        }
    }
}
