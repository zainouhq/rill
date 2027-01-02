import QtQuick
import QtTest
import QtWebEngine
import QtQuick.Dialogs as Native
import QtQuick.Controls.Basic as Controls
import Rill

TestCase {
    id: tc
    name: "Main"
    when: windowShown
    width: 200; height: 200

    ReaderWindows { id: readers; testCase: tc }
    ListFrames { id: frames; testCase: tc }

    function makeWin(w, shown) {
        const win = readers.create(w, 700, shown)
        win.accountsVisible = false
        win.sidebarCollapsed = false
        win.overlayOpen = false
        win.currentArticleId = 0
        win.focusedPane = 2
        return win
    }
    function activate(win) { readers.activate(win) }
    function focusVisible(win) { return win.visiblePanes().indexOf(win.focusedPane) >= 0 }
    function rowCenter(win, index) {
        const rows = win.parts.list.children.find(c => c.model === App.articles)
        return rows.mapToItem(win.contentItem, 0, (index + 0.5) * Style.rowHeight).y
    }

    // QtQuickTest runs test functions in alphabetical order, not declaration order, and App
    // is a singleton shared by the whole run: restore the All view, the seed's read/starred
    // state and the default pane widths before every test so App.articles.articleIdAt(0)
    // always returns a real seeded row, regardless of what an earlier test left behind.
    property int bulkFeed: 0
    function cleanup() {
        if (bulkFeed > 0) { App.selectView(3, 0); TestSeed.removeFeed(bulkFeed); bulkFeed = 0 }
        App.settings.sidebarCollapsed = false
        frames.stop()
        paneFrames.stop()
        TestSeed.clearReadLater()
        readers.closeAll()
    }
    function init() {
        TestSeed.resetArticles()
        App.settings.accountsWidth = 180; App.settings.sidebarWidth = 240; App.settings.listWidth = 320
        App.viewMode = 0; App.selectView(3, 0); tryCompare(App.articles, "count", 5)
    }

    // The player in full screen has the whole screen and the keys, whichever way it ends.
    function test_videoFullScreen_data() {
        return [{tag: "windowed", width: 1280, before: Window.Windowed}, {tag: "maximized", width: 1280, before: Window.Maximized},
                {tag: "narrow", width: 500, before: Window.Windowed}, {tag: "already full screen", width: 1280, before: Window.FullScreen}]
    }
    function test_videoFullScreen(data) {
        const id = TestSeed.addArticle("Video", "<p>Description</p>", "https://youtu.be/aaaaaaaaaaa")
        const win = makeWin(data.width, true), view = win.parts.view
        view.playerOrigin = ""                 // the article's own page asks here, as no player answers
        const settle = () => { if (Qt.platform.pluginName === "cocoa") wait(1500) }     // the Mac's animation takes no requests
        const setWindow = visibility => { win.visibility = visibility; settle() }
        try {
            activate(win)
            setWindow(data.before)
            win.showArticle(id)
            readers.waitForDocument(view)
            const web = view.scrollTarget(), focused = win.focusedPane, content = win.header.parent
            const js = code => { let r; web.runJavaScript(code, WebEngineScript.ApplicationWorld, v => { r = v }); tryVerify(() => r !== undefined); return r }
            const enter = () => {
                mouseClick(web, 40, web.height - 5)                  // Chromium wants a press first
                tryVerify(() => js("navigator.userActivation.isActive"))
                js("document.querySelector('iframe').requestFullscreen(); 1")
                tryVerify(() => view.fullScreen)
                tryCompare(win, "visibility", Window.FullScreen)
                tryVerify(() => web.width === win.width && web.height === content.height)
                tryVerify(() => js("document.fullscreenElement !== null"))
                settle()
                compare(web.mapToItem(content, 0, 0), Qt.point(0, 0))
                verify(web.activeFocus)
            }
            const left = visibility => {
                settle()
                tryVerify(() => !view.fullScreen)
                tryCompare(win, "visibility", visibility)
                tryVerify(() => js("document.fullscreenElement === null"))
                tryVerify(() => web.height < content.height)
                compare(win.currentArticleId, id)
                readers.waitForDocument(view)
            }
            enter()
            // They belong to the player: none may turn to another article or act behind it.
            for (const key of [Qt.Key_J, Qt.Key_Space, Qt.Key_Left, Qt.Key_Right, Qt.Key_M, Qt.Key_S, Qt.Key_Question]) keyClick(key)
            compare(win.currentArticleId, id)
            compare(App.articleDetails(id).isStarred, false)
            verify(!win.modal && view.fullScreen)
            win.parts.list.forceActiveFocus()                       // as Tab does past the player's last button
            tryVerify(() => web.activeFocus)
            for (const key of [Qt.Key_Backtab, Qt.Key_Tab]) {
                for (let i = 0; i < 3; ++i) { keyClick(key, key === Qt.Key_Backtab ? Qt.ShiftModifier : Qt.NoModifier); wait(50) }
                tryVerify(() => web.activeFocus)
                compare(win.focusedPane, focused)
            }
            keyClick(Qt.Key_Escape)
            left(data.before)
            compare(win.focusedPane, focused)
            verify(win.keysEnabled)

            enter()
            js("document.exitFullscreen(); 1")                      // the player's own button
            left(data.before)

            enter()
            keyClick(Qt.Key_N, Qt.ControlModifier)                  // a dialog has to be seen, and typed into
            left(data.before)
            verify(win.modal && win.typing)
            keyClick(Qt.Key_Escape)
            // The closing backdrop still takes clicks until its fade ends.
            tryVerify(() => { mouseClick(web, 40, web.height - 5); return web.activeFocus })

            // The page can ask just before the dialog shows.
            mouseClick(web, 40, web.height - 5)
            tryVerify(() => js("navigator.userActivation.isActive"))
            web.runJavaScript("document.querySelector('iframe').requestFullscreen(); 1", WebEngineScript.ApplicationWorld)
            keyClick(Qt.Key_N, Qt.ControlModifier)
            wait(500)
            verify(!view.fullScreen && win.modal && win.typing)
            compare(win.visibility, data.before)
            keyClick(Qt.Key_Escape)
            tryVerify(() => { mouseClick(web, 40, web.height - 5); return web.activeFocus })

            enter()
            win.visibility = Window.Windowed                        // the desktop ends it
            left(Window.Windowed)

            // A Mac still on its way in reports full screen after it was asked to leave.
            setWindow(data.before)
            win.animatesFullScreen = true
            enter()
            view.leaveFullScreen()
            win.visibility = Window.FullScreen
            left(data.before)

            // The person can change the window in the meantime.
            const other = data.before === Window.Maximized ? Window.Windowed : Window.Maximized
            enter()
            view.leaveFullScreen()
            left(data.before)
            setWindow(other)
            enter()
            view.leaveFullScreen()
            left(other)
            if (data.before === Window.FullScreen) wait(2100)       // until then it counts as the Mac's late report
            setWindow(data.before)

            enter()
            win.openArticle(App.articles.articleIdAt(0))
            tryVerify(() => !view.fullScreen)
            tryCompare(win, "visibility", data.before)
        } finally {
            win.currentArticleId = 0
            TestSeed.removeFeed(App.articleDetails(id).feedId)
        }
    }

    // RILL-108: no key that acts on the open article moves the list, in any frame.
    function test_articleKeysKeepListStill_data() {
        return [{tag: "top", row: 0, y: 0}, {tag: "middle", row: 21, y: 20.3}, {tag: "top-page-first", row: 0, y: 0, pageFirst: true},
                {tag: "top-early-frame", row: 0, y: 0, early: true}, {tag: "top-page-first-early-frame", row: 0, y: 0, pageFirst: true, early: true},
                {tag: "top-reduced", row: 0, y: 0, still: true}, {tag: "middle-reduced", row: 21, y: 20.3, still: true}]
    }
    function test_articleKeysKeepListStill(data) {
        const motion = App.settings.reduceMotion
        // A key click also runs Qt.callLater, so this frame has to come while the article is being added.
        const early = () => frames.nextFrameNow()
        try {
            App.settings.reduceMotion = !!data.still
            bulkFeed = TestSeed.addFeedWithUnread(40)
            const win = makeWin(1400, true)
            activate(win)
            compare(Style.reduceMotion, !!data.still)
            const list = win.parts.list
            const rows = list.children.find(c => c.model === App.articles)
            list.activate(data.row)
            const id = win.currentArticleId
            rows.forceLayout()
            rows.contentY = rows.originY + Math.round(data.y * Style.rowHeight)
            verify(list.activeFocus)
            const saveKey = () => { keyClick(Qt.Key_L); compare(App.articles.count, count + 1) }
            const savePage = () => {
                keyClick(Qt.Key_L, Qt.ControlModifier)
                tryVerify(() => win.typing)
                for (const c of "example.test/p") keyClick(c)
                keyClick(Qt.Key_Return)
                tryVerify(() => !win.modal)
                compare(App.articles.count, count + 1)
            }
            let count = 0
            if (data.early) App.articles.countChanged.connect(early)
            const saves = data.pageFirst ? [savePage, saveKey] : [saveKey, savePage]
            for (const act of [() => keyClick(Qt.Key_S), () => keyClick(Qt.Key_M)].concat(saves)) {
                count = App.articles.count
                const before = frames.start(rows)
                act()
                frames.waitForFrames(10)
                frames.verifyStill(before)
                frames.stop()
                compare(win.currentArticleId, id)
                compare(win.focusedPane, 2)
                tryVerify(() => list.activeFocus)
            }
            verify(App.articleDetails(id).isStarred && !App.articleDetails(id).isRead)
        } finally {
            if (data.early) App.articles.countChanged.disconnect(early)
            App.settings.reduceMotion = motion
        }
    }

    // Stepped into a feed or folder: it is named with its count, and no article is open.
    function verifyStop(win, count) {
        const { list, view } = win.parts
        compare(win.currentArticleId, 0)
        compare(list.currentIndex, -1)
        const stop = findChild(view, "viewStop")
        verify(stop.visible)
        tryVerify(() => { const x = stop.mapToItem(win.contentItem, 0, 0).x; return x >= 0 && x + stop.width <= win.width })
        verify(!findChild(view, "articlePrompt").visible)
        compare(findChild(view, "viewStopTitle").text, App.sidebar.heldTitle)
        compare(findChild(view, "viewStopCount").text, count)
    }
    // Another feed, folder or account chosen by hand closes the article, and the pane names what was chosen.
    function test_choosingAnotherViewClosesTheArticle_data() {
        return [
            {tag: "N", width: 1400, pane: 3, key: Qt.Key_N},
            {tag: "J in the sidebar", width: 1400, pane: 1, key: Qt.Key_J},
            {tag: "J in the overlay", width: 900, pane: 1, key: Qt.Key_J},
            {tag: "J in the stack", width: 500, pane: 1, key: Qt.Key_J},
            {tag: "click", width: 1400, pane: 2, key: 0},
            {tag: "account", width: 1400, pane: 0, key: Qt.Key_J},
            {tag: "empty view", width: 1400, pane: 3, key: Qt.Key_N, empty: true},
        ]
    }
    function test_choosingAnotherViewClosesTheArticle(data) {
        const win = makeWin(data.width, true)
        activate(win)
        const { list, sidebar, view } = win.parts
        const feed = TestSeed.localFeedId("https://alpha.example/feed"), other = TestSeed.localFeedId("https://beta.example/feed")
        try {
            if (data.pane && !data.empty) App.selectView(5, feed)
            list.activate(0)
            verify(win.currentArticleId > 0 && view.info.id)
            const unread = App.unreadCountInView(3, 0)
            const before = [App.viewKind, App.viewId, App.accountFilter].join()
            if (data.pane === 0) win.toggleAccounts(); else win.ensureFocusVisible(data.pane)
            compare(win.focusedPane, data.pane)
            if (data.key) keyClick(data.key)
            else {
                const rows = sidebar.children.find(c => c.model === App.sidebar)
                const row = rows.itemAtIndex(App.sidebar.nextSelectableRow(sidebar.currentRow, 1))
                mouseClick(row, row.width / 2, row.height / 2)
            }
            verify([App.viewKind, App.viewId, App.accountFilter].join() !== before)
            compare(win.currentArticleId, 0)
            verify(!view.info.id)
            compare(list.currentIndex, -1)
            compare(App.unreadCountInView(3, 0), unread)
            const name = findChild(view, "viewStop")
            verify(!findChild(view, "articlePrompt").visible)
            if (data.empty) {
                compare(App.articles.count, 0)
                verify(!name.visible)                           // the list says that it is empty
                return
            }
            if (data.pane) compare([App.viewKind, App.viewId], [5, other])
            verify(name.visible)
            compare(findChild(view, "viewStopTitle").text, data.pane ? "Beta" : "All Articles")
            compare(findChild(view, "viewStopCount").text, App.unreadCountInView(App.viewKind, App.viewId) + " unread articles")
            // Down goes on from the article pane too, which has nothing to scroll now.
            if (data.pane === 3) {
                compare(win.focusedPane, 3)
                keyClick(Qt.Key_Down)
                compare(win.currentArticleId, App.articles.articleIdAt(0))
                verify(!name.visible)
            }
        } finally {
            App.accountFilter = 0
        }
    }
    // The feed or account that is already open is no other one, so the article stays.
    function test_choosingTheOpenViewKeepsTheArticle() {
        const win = makeWin(1400, true)
        activate(win)
        const { accounts, list, sidebar, view } = win.parts
        App.selectView(5, TestSeed.localFeedId("https://alpha.example/feed"))
        list.activate(0)
        const open = win.currentArticleId
        accounts.select()
        compare(win.currentArticleId, open)
        compare(list.currentArticleId, open)
        const rows = sidebar.children.find(c => c.model === App.sidebar)
        for (const kind of [5, 3]) {                            // the feed, then All Articles
            if (kind === 3) { App.selectView(3, 0); list.activate(0) }
            const shown = win.currentArticleId
            const row = rows.itemAtIndex(sidebar.currentRow)
            mouseClick(row, row.width / 2, row.height / 2)
            compare(App.viewKind, kind)
            compare(win.currentArticleId, shown)
            verify(view.info.id)
        }
    }
    function test_spaceWithoutAnArticle() {
        const win = makeWin(1400, true)
        activate(win)
        verify(findChild(win.parts.view, "viewStop").visible)
        keyClick(Qt.Key_Space)
        compare(win.currentArticleId, App.articles.articleIdAt(0))
    }
    function test_folderBoundary_data() {
        return [{tag: "wide", width: 1400, key: Qt.Key_J}, {tag: "stack", width: 500, key: Qt.Key_Down}]
    }
    function test_folderBoundary(data) {
        const win = makeWin(data.width, true)
        activate(win)
        const { list, sidebar, view } = win.parts
        const games = TestSeed.putInFolder(TestSeed.localFeedId("https://alpha.example/feed"), "Games")
        const news = TestSeed.putInFolder(TestSeed.localFeedId("https://beta.example/feed"), "News")
        try {
            App.viewMode = 1
            App.selectView(4, games)
            compare(App.viewId, games)
            win.ensureFocusVisible(2)
            const step = key => { keyClick(key); return view.info.title }
            while (list.currentIndex < App.articles.count - 1) step(Qt.Key_J)
            compare(view.info.title, "Alpha two")
            const unread = App.unreadCountInView(4, news)
            verify(unread > 1)
            // From the list, where a narrow window hides the article pane. The key is still held down.
            if (data.tag === "stack") { keyClick(Qt.Key_Left); compare(win.focusedPane, 2) }
            keyPress(data.key)
            for (let n = 0; n < 5; ++n) verify(TestSeed.repeatKey(data.key))
            compare([App.viewKind, App.viewId], [4, news])
            compare(sidebar.currentRow, App.sidebar.rowForView(4, news))
            verifyStop(win, unread + " unread articles")
            compare(App.unreadCountInView(4, news), unread)
            keyRelease(data.key)
            compare(step(data.key), App.articleDetails(App.articles.articleIdAt(0)).title)
            compare(App.unreadCountInView(4, news), unread - 1)
            // Everything in Games is read, so there is nothing to go back to.
            step(Qt.Key_K)
            compare(App.viewId, news)
            verify(win.currentArticleId)
            App.viewMode = 0
            App.selectView(4, news)
            list.activate(0)
            step(Qt.Key_K)
            compare(App.viewId, games)
            verifyStop(win, "No unread articles")
            step(Qt.Key_K)
            compare(view.info.title, "Alpha three")             // read, so not in Unread
            // A click in the list, another mode or a view chosen by hand ends the stop.
            for (const leave of [() => list.activate(0), () => { App.viewMode = 1 }, () => App.selectView(4, news), () => { list.focusSearch(); list.searchText = "a" }]) {
                App.viewMode = 0
                App.selectView(4, games)
                list.activate(App.articles.count - 1)
                list.next()
                verify(view.atStop)
                leave()
                verify(!view.atStop)
                list.closeSearch()
            }
        } finally {
            App.viewMode = 0
            App.selectView(3, 0)
            TestSeed.resetSubscriptions()
        }
    }

    // A feed that opens its articles as web pages closes the page at the stop and gives the keys back.
    function test_feedBoundaryWebsite() {
        const win = makeWin(1400, true)
        activate(win)
        const { list, view } = win.parts
        view.browserLoads = false
        const alpha = TestSeed.localFeedId("https://alpha.example/feed")
        const beta = TestSeed.localFeedId("https://beta.example/feed")
        App.openFeedMenuAction(beta, "reading:website")
        try {
            App.selectView(5, alpha)
            win.focusPane(2)
            list.activate(App.articles.count - 1)
            keyClick(Qt.Key_J)
            compare(App.viewId, beta)
            verifyStop(win, "2 unread articles")
            verify(!win.browserOpen)
            keyClick(Qt.Key_J)
            compare(view.info.title, "Beta one")
            verify(win.browserOpen)
            keyClick(Qt.Key_K)
            compare(App.viewId, alpha)
            verifyStop(win, App.unreadCountInView(5, alpha) + " unread article" + (App.unreadCountInView(5, alpha) === 1 ? "" : "s"))
            verify(!win.browserOpen)
            compare(win.focusedPane, 2)
            keyClick(Qt.Key_K)
            compare(view.info.title, "Alpha three")
        } finally {
            App.openFeedMenuAction(beta, "reading:feed")
        }
    }

    // Articles unstarred during the stop are neither opened nor marked read by the jump past them.
    function test_feedBoundaryStarred() {
        const account = App.articles.accountIdAt(0)
        const marking = App.markReadOnScroll(account)
        const win = makeWin(1400, true)
        activate(win)
        const { list, view } = win.parts
        bulkFeed = TestSeed.addFeedWithUnread(60)
        const beta = TestSeed.localFeedId("https://beta.example/feed")
        App.selectView(5, beta)
        const single = App.articles.articleIdAt(0)
        const starred = App.articleDetails(single).isStarred
        try {
            App.setMarkReadOnScroll(account, true)
            App.selectView(5, bulkFeed)
            const ids = []
            for (let row = 0; row < 60; ++row) ids.push(App.articles.articleIdAt(row))
            for (const id of ids.concat(single)) App.setStarred(id, true)
            App.viewMode = 2
            App.selectView(5, beta)
            win.focusPane(2)
            list.next()
            for (let n = 0; n < 5 && App.viewId !== bulkFeed; ++n) keyClick(Qt.Key_J)
            verifyStop(win, "60 starred articles")
            wait(750)
            for (const id of ids.slice(0, 40)) App.setStarred(id, false)
            compare(findChild(view, "viewStopCount").text, "20 starred articles")
            keyClick(Qt.Key_J)
            compare(win.currentArticleId, ids[40])
            wait(750)
            compare(ids.filter(id => App.articleDetails(id).isRead), [ids[40]])
        } finally {
            App.viewMode = 0
            App.setMarkReadOnScroll(account, marking)
            App.setStarred(single, starred)
        }
    }
    function test_feedBoundary_data() {
        return [{tag: "standard", compact: false}, {tag: "compact", compact: true}]
    }
    function test_feedBoundary(data) {
        const compact = App.settings.compactList
        App.settings.compactList = data.compact
        const account = App.articles.accountIdAt(0)
        const marking = App.markReadOnScroll(account)
        const win = makeWin(1400, true)
        activate(win)
        const { list, sidebar, view } = win.parts
        bulkFeed = TestSeed.addFeedWithUnread(450)
        const single = TestSeed.addArticle("Only", "<p>Body</p>", "https://fixture.example/only")
        const feed = App.articleDetails(single).feedId
        try {
            App.setMarkReadOnScroll(account, true)
            App.selectView(5, feed)
            win.focusPane(2)
            list.next()
            compare(win.currentArticleId, single)
            keyClick(Qt.Key_Up)
            compare(App.viewId, bulkFeed)
            compare(sidebar.currentRow, App.sidebar.rowForView(5, bulkFeed))
            verifyStop(win, "450 unread articles")
            wait(750)
            const rows = list.children.find(item => item.model === App.articles)
            rows.positionViewAtIndex(100, ListView.Beginning)      // K jumps back down from here
            wait(750)
            compare(App.unreadCountInView(5, bulkFeed), 450)
            keyClick(Qt.Key_Up)
            compare(view.info.title, "Bulk 0")
            compare(list.currentIndex, App.articles.count - 1)
            verify(list.activeFocus)
            verify(App.articles.isReadAt(list.currentIndex))
            verify(!App.articles.isReadAt(list.currentIndex - 1))
            wait(750)
            compare(App.unreadCountInView(5, bulkFeed), 449)
            App.setMarkReadOnScroll(account, false)
            rows.positionViewAtBeginning()
            rows.positionViewAtEnd()
            wait(50)
            compare(App.viewId, bulkFeed)
            compare(view.info.title, "Bulk 0")
            keyClick(Qt.Key_Down)
            compare(App.viewId, feed)
            verifyStop(win, "No unread articles")
            // Turning around at the stop goes back.
            keyClick(Qt.Key_Up)
            compare(App.viewId, bulkFeed)
            verifyStop(win, "449 unread articles")
            // Space finds nothing after the last article, and does not answer late in the next feed.
            App.setRead(single, false)
            keyClick(Qt.Key_Space)
            keyClick(Qt.Key_Down)
            compare(App.viewId, feed)
            wait(300)
            verifyStop(win, "1 unread article")
            keyClick(Qt.Key_Space)
            compare(win.currentArticleId, single)
            keyClick(Qt.Key_Up)
            keyClick(Qt.Key_Down)
            verifyStop(win, "No unread articles")
            keyClick(Qt.Key_Down)
            compare(win.currentArticleId, single)
            list.next()
            compare(win.currentArticleId, single)
            verify(win.openBrowser())
            keyClick(Qt.Key_Up)
            compare(win.currentArticleId, single)
            keyClick(Qt.Key_K)
            verifyStop(win, "449 unread articles")
            verify(win.browserOpen && !view.browser)          // no page, and no sound, until the next article
            // A search ends the stop, and the web page with it.
            keyClick(Qt.Key_Slash)
            keyClick(Qt.Key_B)
            tryVerify(() => !win.browserOpen)
            verify(findChild(view, "articlePrompt").visible && !findChild(view, "viewStop").visible)
            verify(sidebar.enabled)
            list.closeSearch()
            App.selectView(5, feed)
            win.focusPane(2)
            list.next()
            verify(win.openBrowser())
            keyClick(Qt.Key_K)
            verifyStop(win, "449 unread articles")
            verify(win.browserOpen && !view.browser)
            keyClick(Qt.Key_K)
            compare(view.info.title, "Bulk 0")
            verify(win.browserOpen && view.browser)
            compare(win.focusedPane, 3)
            keyClick(Qt.Key_K)
            compare(view.info.title, "Bulk 1")
            win.closeBrowser()
            keyClick(Qt.Key_J)
            compare(view.info.title, "Bulk 0")
            // Cross a real page in each direction without changing feeds.
            list.activate(0)
            list.previous()
            compare(view.info.title, "Bulk 200")
            App.selectView(5, bulkFeed)
            list.activate(199)
            list.next()
            compare(view.info.title, "Bulk 249")
            App.selectView(5, feed)
            list.next()
            list.previous()
            App.selectView(5, feed)
            verify(!view.atStop)
            list.next()
            wait(550)
            compare(win.currentArticleId, single)
            compare(App.viewId, feed)
        } finally {
            App.setMarkReadOnScroll(account, marking)
            App.settings.compactList = compact
            App.selectView(3, 0)
            TestSeed.removeFeed(feed)
        }
    }

    function test_feedBoundaryAccount() {
        const win = makeWin(1400, false)
        const list = win.parts.list
        const account = TestSeed.addRemoteAccount(false, true)
        try {
            const feed = TestSeed.addFeedWithUnread(1, account)
            App.selectView(5, feed)
            list.next()
            compare(App.viewId, feed)
            verify(win.currentArticleId)
            list.previous()
            compare(App.viewId, feed)
            list.next()
            compare(App.viewId, feed)
        } finally {
            App.selectView(3, 0)
            TestSeed.removeAccount(account)
        }
    }

    function test_feedBoundaryFilters() {
        const win = makeWin(1400, true)
        activate(win)
        const { list, view } = win.parts
        const alpha = TestSeed.localFeedId("https://alpha.example/feed")
        const beta = TestSeed.localFeedId("https://beta.example/feed")
        bulkFeed = TestSeed.addFeedWithUnread(0)
        const single = TestSeed.addArticle("Only", "<p>Body</p>", "https://fixture.example/only")
        const feed = App.articleDetails(single).feedId
        try {
            App.selectView(5, alpha)
            list.activate(0)
            list.previous()
            compare(view.info.title, "Alpha one")
            list.activate(2)
            list.next()
            verifyStop(win, "2 unread articles")
            list.next()
            compare(view.info.title, "Beta one")
            list.next()
            compare(view.info.title, "Beta two")
            list.next()
            verifyStop(win, "1 unread article")
            list.next()
            compare(win.currentArticleId, single)
            list.previous()
            list.previous()
            compare(App.viewId, beta)
            list.focusSearch()
            list.searchText = "Beta"
            list.activate(1)
            list.next()
            compare(App.viewId, beta)
            compare(list.searchText, "Beta")
            list.closeSearch()
            TestSeed.resetArticles()
            App.viewMode = 1
            App.selectView(5, beta)
            list.activate(0)
            list.previous()
            compare(App.viewMode, 1)
            verifyStop(win, "2 unread articles")
            list.previous()
            compare(view.info.title, "Alpha two")
            verify(!App.articles.isReadAt(0))
            App.setStarred(win.currentArticleId, true)
            App.setStarred(single, true)
            App.viewMode = 2
            App.selectView(5, feed)
            list.next()
            list.previous()
            compare(App.viewMode, 2)
            verifyStop(win, "1 starred article")
            list.previous()
            compare(view.info.title, "Alpha two")
            list.next()
            list.next()
            compare(win.currentArticleId, single)
        } finally {
            App.selectView(3, 0)
            TestSeed.removeFeed(feed)
        }
    }

    function test_desktopReadingRoundTrip() {
        const motion = App.settings.reduceMotion
        const compact = App.settings.compactList
        App.settings.reduceMotion = true
        App.settings.compactList = false
        const title = "A river in the high meadows"
        const { feed, page } = TestSeed.desktopFeed()
        try {
            verify(feed && page, "The local test feed could not start")
            const win = makeWin(1280, true)
            activate(win)
            const { list, view, settings } = win.parts
            keyClick(Qt.Key_N, Qt.ControlModifier)
            tryVerify(() => win.typing && win.activeFocusItem.Accessible.name === "Website or feed URL")
            win.activeFocusItem.text = feed
            keyClick(Qt.Key_Return)
            tryVerify(() => !win.modal && list.activeFocus)
            tryCompare(App.articles, "count", 7)
            const selectedId = App.articles.articleIdAt(0)
            const nextId = App.articles.articleIdAt(1)
            compare(App.articleDetails(selectedId).title, title)
            compare(App.articleDetails(nextId).title, "The return of the swallows")

            keyClick(Qt.Key_Slash)
            tryVerify(() => win.typing && win.activeFocusItem.Accessible.name === "Search")
            for (const key of [Qt.Key_R, Qt.Key_I, Qt.Key_V, Qt.Key_E, Qt.Key_R]) keyClick(key)
            tryCompare(App.articles, "count", 1)
            const rows = list.children.find(item => item.model === App.articles)
            tryVerify(() => rows.itemAtIndex(0) && rows.itemAtIndex(0).model.articleId === selectedId)
            mouseClick(rows.itemAtIndex(0))
            compare(win.currentArticleId, selectedId)
            keyClick(Qt.Key_Escape)
            tryCompare(App.articles, "count", 7)
            keyClick(Qt.Key_J)
            compare(win.currentArticleId, nextId)
            keyClick(Qt.Key_K)
            compare(win.currentArticleId, selectedId)
            keyClick(Qt.Key_Return)
            compare(win.focusedPane, 3)
            readers.waitForDocument(view)
            verify(view.displayedContent.body.includes("first light"))
            keyClick(Qt.Key_T)
            tryVerify(() => view.readerView && !view.readerLoading, 10000)
            readers.waitForDocument(view)
            verify(view.displayedContent.body.includes("Wildflowers"))
            keyClick(Qt.Key_Left)
            compare(view.info.url, page)
            view.browserLoads = true // only the loopback story may load
            keyClick(Qt.Key_Right)
            tryVerify(() => win.browserOpen && view.browser && !view.browser.loading && view.browser.title === title)
            keyClick(Qt.Key_Left)
            verify(!win.browserOpen && list.activeFocus)
            view.browserLoads = false
            compare(win.currentArticleId, selectedId)
            compare(win.focusedPane, 2)
            verify(!win.parts.list.searchOpen)
            verify(view.readerView && view.displayedContent.body.includes("Wildflowers"))

            const toolbar = view.toolbar
            const star = findItem(toolbar, item => item.label === "Star (S)")
            verify(star && star.visible && star.enabled)
            compare(star.Accessible.name, "Star (S)")
            mouseClick(star)
            verify(star.Accessible.checked && App.articleDetails(selectedId).isStarred)
            keyClick(Qt.Key_S)
            verify(!star.Accessible.checked && !App.articleDetails(selectedId).isStarred)
            keyClick(Qt.Key_S)
            keyClick(Qt.Key_L)
            tryVerify(() => TestSeed.hasSavedItems())
            keyClick(Qt.Key_Comma, Qt.ControlModifier)
            tryVerify(() => settings.open && settings.activeFocus)
            const density = findItem(settings, item => item.label === "Ultra-compact list density")
            mouseClick(density)
            verify(density.Accessible.checked && App.settings.compactList)
            keyClick(Qt.Key_Escape)
            tryVerify(() => list.activeFocus && !win.modal)
            compare(win.currentArticleId, selectedId)
            keyClick(Qt.Key_J)
            compare(win.currentArticleId, nextId)
            verify(!App.articleDetails(nextId).isStarred)
            App.selectView(2, 0) // Read Later
            tryCompare(App.articles, "count", 1)
            const savedId = App.articles.articleIdAt(0)
            tryVerify(() => App.articleContent(savedId, false).body.includes("Wildflowers"), 10000)
            win.close() // cleanup drains the renderer after removing the temporary feed
            const state = TestSeed.reopenDesktopState(selectedId)
            verify(!state.error, state.error)
            compare(state.subscription, feed)
            verify(state.read && state.starred && state.compact)
            compare(state.savedUrl, page)
            verify(state.savedBody.includes("Wildflowers"))
        } finally {
            App.articles.searchQuery = ""
            App.settings.reduceMotion = motion
            App.settings.compactList = compact
            TestSeed.clearReadLater()
            bulkFeed = TestSeed.localFeedId(feed)
        }
    }

    function test_viewAccountShowsTheTopAtOnce() {
        const fallbackDark = Theme.dark, account = TestSeed.addDesktopLibrary()
        try {
            const win = makeWin(1280, true), sidebar = win.parts.sidebar
            win.height = 420
            activate(win)
            const list = Array.from(sidebar.children).find(c => c.model === App.sidebar)
            list.positionViewAtEnd(); wait(50)
            verify(list.contentY > list.originY + 100)
            win.viewAccount(account)
            compare(App.accountFilter, account)
            compare(list.contentY, list.originY)
        } finally {
            App.accountFilter = 0
            TestSeed.clearDesktopLibrary(account, fallbackDark)
        }
    }

    function test_emptySearchIsNotFirstLaunch() {
        const remote = TestSeed.addRemoteAccount()
        try {
            TestSeed.addFeedWithUnread(1, remote)
            App.viewMode = 1
            const win = makeWin(1280, true)
            activate(win)
            const list = win.parts.list
            for (const account of [0, remote]) {
                App.accountFilter = account
                const count = App.articles.count
                verify(count > 0)
                keyClick(Qt.Key_Slash)
                keyClick(Qt.Key_Z)
                keyClick(Qt.Key_Slash)
                keyClick(Qt.Key_Q)
                compare(App.articles.searchQuery, "z/q")
                compare(App.articles.count, 0)
                compare(list.emptyKind, "noMatches")
                verify(!findChild(win.contentItem, "firstLaunch").visible)
                const clearSearch = findChild(list, "clearSearch")
                verify(clearSearch.visible)
                verify(!findChild(win.parts.view, "articlePrompt").visible)
                verify(!findChild(win.parts.view, "viewStop").visible)
                keyClick(Qt.Key_Tab) // Close search
                keyClick(Qt.Key_Tab)
                verify(clearSearch.activeFocus)
                keyClick(Qt.Key_Return)
                compare(App.articles.searchQuery, "")
                compare(App.articles.count, count)
                compare(App.accountFilter, account)
                compare(App.viewMode, 1)
                verify(list.activeFocus && win.keysEnabled)
                verify(findChild(win.parts.view, "viewStop").visible)
            }
            keyClick(Qt.Key_J)
            compare(win.currentArticleId, App.articles.articleIdAt(0))
        } finally {
            App.accountFilter = 0
            App.articles.searchQuery = ""
            TestSeed.removeAccount(remote)
        }
    }

    function tabToAction(win, button) {
        verify(button && button.enabled && button.visible)
        for (let n = 0; n < 16 && !button.activeFocus; ++n) keyClick(Qt.Key_Tab)
        verify(button.activeFocus, button.label)
        tryVerify(() => {
            const pos = button.mapToItem(win.contentItem, 0, 0)
            return pos.x >= 0 && pos.x + button.width <= win.width && pos.y >= 0 && pos.y + button.height <= win.height
        }, 1000, button.label)
    }

    property string desktopProfile: ""
    Binding { target: Style.desktop; property: "platform"; value: tc.desktopProfile; when: tc.desktopProfile !== "" }
    function test_firstLaunchActions_data() {
        const rows = []
        for (const profile of ["linux", "macos", "windows"]) {
            rows.push({tag: profile + " wide", profile, width: 1280, size: 12, dark: true})
            rows.push({tag: profile + " large light", profile, width: 480, size: 20, dark: false})
        }
        return rows
    }
    function test_firstLaunchActions(data) {
        const motion = App.settings.reduceMotion
        App.settings.reduceMotion = true
        TestSeed.setSeedSubscriptions(false)
        try {
            desktopProfile = data.profile
            verify(TestSeed.setTheme(data.dark, data.size))
            App.viewMode = 1 // production default, unlike the usual test fixture
            const win = makeWin(data.width, true)
            win.height = data.width === 480 ? 400 : 800
            activate(win)
            const list = win.parts.list
            const settings = win.parts.settings
            verify(win.welcome)
            verify(findChild(win.contentItem, "firstLaunch").visible)
            verify(!findChild(win.parts.view, "articlePrompt").visible)
            const add = findChild(win.contentItem, "welcomeSubscribe")
            compare(Style.desktop.platform, data.profile)
            tryCompare(add, "activeFocus", true)
            compare(win.header.height, 0)
            verify(!win.parts.panes.enabled && !win.parts.panes.visible)
            keyClick(Qt.Key_Backtab, Qt.ShiftModifier)
            const preferences = findChild(win.contentItem, "welcomeSettings")
            tryCompare(preferences, "activeFocus", true)
            keyClick(Qt.Key_Space)
            tryCompare(settings, "open", true)
            keyClick(Qt.Key_Escape)
            tryCompare(preferences, "activeFocus", true)
            keyClick(Qt.Key_Tab)
            verify(add.activeFocus)
            tabToAction(win, add)
            for (let i = 0; i < 2; ++i) {
                keyClick(Qt.Key_Return)
                tryVerify(() => win.typing && win.activeFocusItem.parent.placeholder === "Website or feed URL")
                keyClick(Qt.Key_Slash)
                compare(win.activeFocusItem.text, "/")
                keyClick(Qt.Key_Escape)
                tryVerify(() => add.activeFocus && !win.modal)
            }

            const choose = findChild(win.contentItem, "welcomeImport")
            tabToAction(win, choose)
            const picker = findChild(settings, "importPicker")
            picker.options = Native.FileDialog.DontUseNativeDialog
            if ("popupType" in picker) picker.popupType = Controls.Popup.Item
            // After a slow directory scan Qt can reopen with the first row focused
            // but no selected URL. Give the keyboard a second row to move to.
            verify(TestSeed.writeTempFile("welcome/00-other.xml", "<opml/>") !== "")
            const path = TestSeed.writeTempFile("welcome/01 start here.opml", "<opml><body><outline text='News' xmlUrl='" + TestSeed.closedUrl() + "news'/></body></opml>")
            verify(path !== "")
            const file = "file://" + (path.startsWith("/") ? "" : "/") + encodeURI(path)
            picker.currentFolder = file.slice(0, file.lastIndexOf("/"))
            keyClick(Qt.Key_Return)
            tryCompare(picker, "visible", true)
            verify(win.modal)
            keyClick(Qt.Key_Escape)
            tryCompare(picker, "visible", false)
            // On older Qt the offscreen plugin leaves the transient picker window active.
            if (!("popupType" in picker)) win.requestActivate()
            tryVerify(() => choose.activeFocus && !win.modal)
            keyClick(Qt.Key_Return)
            tryCompare(picker, "visible", true)
            tryVerify(() => {
                keyClick(Qt.Key_Up)
                keyClick(Qt.Key_Down)
                return picker.selectedFile.toString().endsWith(".opml")
            })
            keyClick(Qt.Key_Return)
            if (!("popupType" in picker)) win.requestActivate()
            const preview = findChild(win.contentItem, "opmlImport")
            tryVerify(() => preview.open && preview.preview.ok)
            compare(preview.path, path)
            tabToAction(win, findChild(preview, "opmlStart"))
            keyClick(Qt.Key_Escape)
            tryVerify(() => choose.activeFocus && !win.modal)
            verify(App.showWelcome)

            const connect = findChild(win.contentItem, "welcomeConnect")
            tabToAction(win, connect)
            for (let i = 0; i < 2; ++i) {
                keyClick(Qt.Key_Return)
                tryVerify(() => !settings.open && win.activeFocusItem.label === "FreshRSS")
                if (i) keyClick(Qt.Key_Tab)
                const opener = win.activeFocusItem
                compare(opener.label, i ? "Miniflux" : "FreshRSS")
                keyClick(Qt.Key_Return)
                tryVerify(() => win.typing && win.activeFocusItem.parent.placeholder.startsWith("Server URL"))
                let card = win.activeFocusItem.parent
                while (card && !(card instanceof Dialog)) card = card.parent
                verify(card)
                const primary = findItem(card, button => button.glyph === "Test")
                const area = findChild(card, "dialogContent")
                tryVerify(() => primary.mapToItem(area, 0, 0).y >= area.height
                          && primary.mapToItem(card, primary.width, primary.height).y <= card.height)
                keyClick(Qt.Key_Tab)
                if (!i) keyClick(Qt.Key_Tab)
                compare(win.activeFocusItem.parent.placeholder, i ? "API key" : "API password")
                keyClick(Qt.Key_X)
                keyClick(Qt.Key_Tab)
                keyClick(Qt.Key_Tab)
                compare(win.activeFocusItem.label, "Back")
                keyClick(Qt.Key_Return)
                tryVerify(() => opener.activeFocus && !settings.open)
                keyClick(Qt.Key_Return)
                tryVerify(() => win.typing)
                keyClick(Qt.Key_Tab)
                if (!i) keyClick(Qt.Key_Tab)
                compare(win.activeFocusItem.text, "")
                keyClick(Qt.Key_Escape)
                tryVerify(() => connect.activeFocus && !win.modal)
                keyClick(Qt.Key_Return)
                tryVerify(() => win.activeFocusItem.label === "FreshRSS")
                keyClick(Qt.Key_Escape)
                tryVerify(() => connect.activeFocus && !win.modal)
            }
        } finally {
            desktopProfile = ""
            TestSeed.setSeedSubscriptions(true)
            App.settings.reduceMotion = motion
            TestSeed.setTheme(true, 12)
        }
    }

    function test_welcomeSavedFilterAndLink() {
        TestSeed.setSeedSubscriptions(false)
        try {
            App.viewMode = 2
            const win = makeWin(480, true)
            activate(win)
            const primary = findChild(win.contentItem, "welcomeSubscribe")
            tryCompare(primary, "activeFocus", true)
            keyClick(Qt.Key_L, Qt.ControlModifier)
            tryVerify(() => win.modal && win.typing)
            keyClick(Qt.Key_Escape)
            tryCompare(primary, "activeFocus", true)
            verify(!TestSeed.hasSavedItems())
            keyClick(Qt.Key_L, Qt.ControlModifier)
            tryVerify(() => win.modal && win.typing)
            win.activeFocusItem.text = TestSeed.closedUrl() + "saved"
            keyClick(Qt.Key_Return)
            tryVerify(() => win.parts.list.activeFocus && !win.modal)
            compare(App.viewMode, 2)
            compare(win.parts.list.emptyKind, "noStarred")
            readers.closeAll()
            const reopened = makeWin(480, true)
            activate(reopened)
            verify(!reopened.welcome)
            App.viewMode = 0
            App.selectView(2, 0)
            reopened.parts.list.next()
            verify(reopened.currentArticleId > 0)
            TestSeed.clearReadLater()
            tryCompare(findChild(reopened.contentItem, "welcomeSubscribe"), "activeFocus", true)
            compare(reopened.currentArticleId, 0)
            bulkFeed = TestSeed.addFeedWithUnread(1)
            tryCompare(reopened.parts.list, "activeFocus", true)
            compare(reopened.stackDepth, 2)
        } finally {
            TestSeed.clearReadLater()
            TestSeed.setSeedSubscriptions(true)
        }
    }

    function test_welcomeImportAndRemoveSelectedFeed() {
        TestSeed.setSeedSubscriptions(false)
        try {
            const win = makeWin(1280, true)
            activate(win)
            verify(win.welcome)
            const url = TestSeed.closedUrl() + "import"
            const path = TestSeed.writeTempFile("start.opml", "<opml><body><outline text='News' xmlUrl='" + url + "'/></body></opml>")
            const preview = findChild(win.contentItem, "opmlImport")
            preview.begin(path)
            tabToAction(win, findChild(preview, "opmlStart"))
            keyClick(Qt.Key_Return)
            tryVerify(() => preview.summary && !App.syncing)
            bulkFeed = TestSeed.localFeedId(url)
            verify(bulkFeed > 0 && !win.welcome)
            keyClick(Qt.Key_Escape)
            tryCompare(win.parts.list, "activeFocus", true)
            App.selectView(5, bulkFeed)
            compare(App.viewId, bulkFeed)
            win.focusPane(1)
            keyClick(Qt.Key_Delete)
            tryVerify(() => win.modal)
            keyClick(Qt.Key_Return)
            tryVerify(() => !win.modal && App.showWelcome)
            bulkFeed = 0
            tryCompare(findChild(win.contentItem, "welcomeSubscribe"), "activeFocus", true)
        } finally {
            TestSeed.setSeedSubscriptions(true)
        }
    }

    function test_welcomeWaitsForLoadRetry() {
        TestSeed.setSeedSubscriptions(false)
        try {
            TestSeed.saveLink("https://saved.example/retry", "Page")
            const win = makeWin(1280, true)
            activate(win)
            win.parts.list.focusSearch()
            win.parts.list.searchText = "alphx"
            verify(TestSeed.setVocabularyUnavailable(true))
            App.articles.reload()
            verify(App.articles.loadFailed)
            TestSeed.clearReadLater()
            verify(!win.welcome)
            compare(win.parts.list.emptyKind, "loadFailed")
            verify(TestSeed.setVocabularyUnavailable(false))
            App.articles.reload()
            tryCompare(findChild(win.contentItem, "welcomeSubscribe"), "activeFocus", true)
        } finally {
            TestSeed.setVocabularyUnavailable(false)
            App.articles.searchQuery = ""
            TestSeed.clearReadLater()
            TestSeed.setSeedSubscriptions(true)
        }
    }

    function test_welcomeRefreshKeepsFocus() {
        TestSeed.setSeedSubscriptions(false)
        try {
            const win = makeWin(1280, true)
            activate(win)
            let changes = 0
            win.welcomeChanged.connect(() => ++changes)
            for (const name of ["welcomeImport", "welcomeConnect"]) {
                const action = findChild(win.contentItem, name)
                tabToAction(win, action)
                refreshSpy.clear()
                App.refresh()
                tryCompare(App, "syncing", false)
                verify(refreshSpy.count >= 2)
                compare(changes, 0)
                verify(action.activeFocus)
            }
        } finally {
            TestSeed.setSeedSubscriptions(true)
        }
    }

    function test_welcomeEmptyServerInAll() {
        TestSeed.setSeedSubscriptions(false)
        let account = 0
        try {
            const win = makeWin(1280, true)
            activate(win)
            verify(win.welcome)
            account = TestSeed.addRemoteAccount(false, true)
            compare(App.accountFilter, 0)
            compare(App.viewKind, 3)
            tryCompare(win.parts.list, "activeFocus", true)
            compare(win.parts.list.emptyKind, "notSynced")
            TestSeed.finishFirstSync(account)
            compare(win.parts.list.emptyKind, "emptyView")
            TestSeed.removeAccount(account)
            account = 0
            tryCompare(findChild(win.contentItem, "welcomeSubscribe"), "activeFocus", true)
        } finally {
            if (account) TestSeed.removeAccount(account)
            TestSeed.setSeedSubscriptions(true)
        }
    }

    function test_welcomeOwnsWindowUntilFirstSubscription() {
        TestSeed.setSeedSubscriptions(false)
        const motion = App.settings.reduceMotion
        App.settings.reduceMotion = true
        try {
            const win = makeWin(1280, true)
            activate(win)
            const list = win.parts.list
            const width = App.settings.listWidth
            for (const w of [1280, 700, 480, 1280]) {
                win.width = w
                verify(!win.parts.panes.visible && !win.parts.panes.enabled)
                compare(win.visiblePanes().length, 0)
                compare(win.header.height, 0)
                verify(!win.header.enabled && !win.keysEnabled)
                for (const key of [Qt.Key_Right, Qt.Key_Left, Qt.Key_U, Qt.Key_Slash, Qt.Key_Escape])
                    keyClick(key)
                for (const key of [Qt.Key_F, Qt.Key_1, Qt.Key_Backslash])
                    keyClick(key, Qt.ControlModifier)
                verify(!list.searchOpen && !win.accountsVisible && !win.sidebarCollapsed && !win.modal)
                compare(App.viewMode, 0)
                verify(findChild(win.contentItem, "welcomeSubscribe").activeFocus)
            }
            const add = findChild(win.contentItem, "welcomeSubscribe")
            tabToAction(win, add)
            keyClick(Qt.Key_Return)
            const rss = TestSeed.servePage("<rss><channel><title>New subscription</title></channel></rss>")
            win.activeFocusItem.text = rss
            keyClick(Qt.Key_Return)
            tryVerify(() => !win.modal)
            bulkFeed = TestSeed.localFeedId(rss)
            verify(bulkFeed > 0)
            tryCompare(list, "width", width)
            compare(App.settings.listWidth, width)
            verify(win.visiblePanes().includes(3))
            verify(!add.visible && list.activeFocus)
            compare(list.emptyKind, "emptyView")
        } finally {
            App.settings.reduceMotion = motion
            TestSeed.setSeedSubscriptions(true)
        }
    }

    function test_savedOnlyLibraryAndCaughtUpFeed() {
        TestSeed.setSeedSubscriptions(false)
        try {
            App.viewMode = 1
            const win = makeWin(480, true)
            activate(win)
            const list = win.parts.list
            const saved = TestSeed.saveLink("https://saved.example/only", "Saved story")
            compare(App.articles.articleIdAt(0), saved)
            verify(!findChild(win.contentItem, "firstLaunch").visible)
            App.setRead(saved, true)
            App.selectView(3, 0)
            compare(list.emptyKind, "caughtUp")
            tabToAction(win, findChild(list, "viewAll"))
            keyClick(Qt.Key_Return)
            compare(App.viewMode, 0)
            compare(App.articles.articleIdAt(0), saved)
            verify(list.activeFocus)
            TestSeed.clearReadLater()
            tryCompare(win, "welcome", true)
            const primary = findChild(win.contentItem, "welcomeSubscribe")
            tryCompare(primary, "activeFocus", true)
            keyClick(Qt.Key_Comma, Qt.ControlModifier)
            tryCompare(win.parts.settings, "open", true)
            keyClick(Qt.Key_Escape)
            tryCompare(primary, "activeFocus", true)
            bulkFeed = TestSeed.addFeedWithUnread(1)
            const id = App.articles.articleIdAt(0)
            App.setRead(id, true)
            App.viewMode = 1
            compare(App.sidebar.rowForView(5, bulkFeed), -1) // Unread hides the only subscription
            compare(list.emptyKind, "caughtUp")
            tabToAction(win, findChild(list, "viewAll"))
            keyClick(Qt.Key_Return)
            compare(App.viewMode, 0)
            keyClick(Qt.Key_J)
            compare(win.currentArticleId, id)
        } finally {
            TestSeed.clearReadLater()
            TestSeed.setSeedSubscriptions(true)
        }
    }

    function test_accountBeforeItsFirstSyncIsNotCaughtUp() {
        const account = TestSeed.addRemoteAccount(false, true)
        const retention = App.settings.retentionDays
        try {
            App.settings.retentionDays = 0                 // the refresh below would prune the seed
            const win = makeWin(480, true)
            activate(win)
            const list = win.parts.list
            App.accountFilter = account
            for (const mode of [0, 1]) {
                App.viewMode = mode
                compare(list.emptyKind, "notSynced")
            }
            verify(!findChild(list, "viewAll").visible)
            refreshSpy.clear()
            tabToAction(win, findChild(list, "retryLoad"))
            keyClick(Qt.Key_Return)
            verify(refreshSpy.count > 0 && list.emptyKind !== "caughtUp")
            tryCompare(App, "syncing", false)
            TestSeed.finishFirstSync(account)
            compare(list.emptyKind, "caughtUp")
        } finally {
            App.accountFilter = 0
            App.viewMode = 0
            App.settings.retentionDays = retention
            TestSeed.removeAccount(account)
        }
    }

    function test_emptyAccountIsNotFirstLaunch() {
        const account = TestSeed.addRemoteAccount()
        try {
            const win = makeWin(480, true)
            activate(win)
            const list = win.parts.list
            App.accountFilter = account
            compare(list.emptyKind, "emptyAccount")
            keyClick(Qt.Key_Slash)
            list.searchText = "empty/account"
            compare(list.emptyKind, "noMatches")
            App.accountFilter = 0
            compare(App.articles.searchQuery, "")
            verify(!win.typing && !list.searchOpen)
            App.accountFilter = account
            tabToAction(win, findChild(list, "allAccounts"))
            keyClick(Qt.Key_Return)
            compare(App.accountFilter, 0)
            compare(App.articles.count, 5)
            keyClick(Qt.Key_1, Qt.ControlModifier)
            compare(list.emptyKind, "noStarred")
            tabToAction(win, findChild(list, "viewAll"))
            keyClick(Qt.Key_Return)
            compare(App.articles.count, 5)
            verify(list.activeFocus)
        } finally {
            App.accountFilter = 0
            TestSeed.removeAccount(account)
        }
    }

    function test_focusAndPagedRows_data() {
        return [{tag: "reduced", first: 300, offset: 13, reduced: true},
                {tag: "animated, partly obscured", first: 202, offset: 40, reduced: false}]
    }
    function test_focusAndPagedRows(data) {
        const motion = App.settings.reduceMotion
        const account = App.articles.accountIdAt(0)
        const marking = App.markReadOnScroll(account)
        try {
            App.settings.reduceMotion = data.reduced
            App.setMarkReadOnScroll(account, false)
            const win = makeWin(1280, true)
            win.height = 800
            activate(win)
            bulkFeed = TestSeed.addFeedWithUnread(601)
            App.selectView(5, bulkFeed)
            compare(App.articles.accountIdAt(0), account)
            const list = win.parts.list
            const rows = list.children.find(c => c.model === App.articles)
            rows.positionViewAtEnd()
            tryCompare(App.articles, "count", 400)
            rows.positionViewAtIndex(data.first, ListView.Beginning)
            rows.contentY += data.offset
            const anchorId = App.articles.articleIdAt(data.first)
            const selectedId = App.articles.articleIdAt(data.first + 2)
            const nextId = App.articles.articleIdAt(data.first + 3)
            keyClick(Qt.Key_Left)
            compare(win.focusedPane, 1)
            mouseClick(rows.itemAtIndex(data.first + 2))
            compare(win.currentArticleId, selectedId)
            compare(win.focusedPane, 2)

            // A busy renderer can defer the timer past its nominal 500 ms.
            tryCompare(findChild(rows, "scrollMark"), "running", false)
            App.setMarkReadOnScroll(account, true)
            TestSeed.addFeedWithUnread(801)              // a whole page arrives ahead of the viewport
            tryCompare(App.articles, "count", 600)
            function checkPosition() {
                rows.forceLayout()
                const topRow = rows.indexAt(10, rows.contentY)
                compare(App.articles.articleIdAt(topRow), anchorId)
                compare(rows.contentY - rows.itemAtIndex(topRow).y, data.offset)
                compare(win.focusedPane, 2)
                compare(win.currentArticleId, selectedId)
                compare(rows.currentItem.model.articleId, selectedId)
                verify(rows.currentItem.selected && list.activeFocus)
            }
            tryCompare(rows, "currentIndex", data.first + 202)
            checkPosition()
            for (const size of [20, 9, 12]) {
                verify(TestSeed.setTheme(size !== 20, size))
                tryCompare(rows.currentItem, "height", Style.rowHeight)
                wait(600)                              // include any mark-on-scroll batch
                checkPosition()
                compare(App.unreadCountInView(5, bulkFeed), 800)
            }
            compare(Math.floor(rows.height / rows.currentItem.height), Style.desktop.macOS ? 7 : Style.desktop.windows ? 8 : 9)
            keyClick(Qt.Key_J)
            compare(win.currentArticleId, nextId)
            verify(!App.articleDetails(anchorId).isRead)
            mouseWheel(rows, 80, 120, 0, -480)
            tryVerify(() => App.articleDetails(anchorId).isRead)
            verify(!App.articles.isReadAt(0))           // arrivals were never in view
            compare(win.currentArticleId, nextId)
        } finally {
            App.setMarkReadOnScroll(account, marking)
            App.settings.reduceMotion = motion
            TestSeed.setTheme(true, 12)
        }
    }

    function test_syncStatusBehindSidebar() {
        const motion = App.settings.reduceMotion
        try {
            App.settings.reduceMotion = true
            App.settings.accountsWidth = Style.accountsMax
            App.settings.listWidth = Style.listMin
            verify(TestSeed.setTheme(true, 20))
            const win = makeWin(700, true)
            win.height = 400
            activate(win)
            const p = win.parts
            // The test harness disables local sync. Supply its retained message.
            findChild(win.contentItem, "syncMessage").text = "Updated Local at 10:00"
            compare(p.view.height, win.contentItem.height - Style.footerHeight)
            keyClick(Qt.Key_Left)
            keyClick(Qt.Key_Left)
            compare(win.focusedPane, 0)
            const settings = findChild(p.sidebar, "openSettings")
            // Make any overpainting apparent even along the control's unlabelled edge.
            p.sidebar.color = Theme.accent
            const point = settings.mapToItem(win.contentItem, settings.width - 6, settings.height - 4)
            verify(point.x > p.view.x && point.y > p.view.height)
            // grabWindow includes the window header above the content item.
            const sample = win.contentItem.mapToItem(null, point.x, point.y)
            verify(waitForRendering(p.sidebar))
            compare(TestSeed.windowPixel(win, sample), p.sidebar.color)
            mouseClick(settings)
            verify(p.settings.open)
            keyClick(Qt.Key_Escape)
            tryVerify(() => !win.modal && settings.activeFocus)
            let row = 0
            while (row < App.sidebar.rowCount() && !App.sidebar.canDrag(row)) ++row
            p.sidebar.startMove(row)
            verify(p.sidebar.picking)
            verify(waitForRendering(p.sidebar))
            compare(TestSeed.windowPixel(win, sample), p.sidebar.color)
            keyClick(Qt.Key_Escape)
            verify(!p.sidebar.picking && p.sidebar.activeFocus)
            keyClick(Qt.Key_Escape)
            verify(!win.overlayOpen)
            verify(waitForRendering(win.contentItem))
            compare(TestSeed.windowPixel(win, sample), Theme.background)
        } finally {
            App.settings.reduceMotion = motion
            TestSeed.setTheme(true, 12)
        }
    }

    // The line on top of a pane says which one the keys work in. It waits until they are used to move there.
    function paneLine(pane) { return Array.from(pane.children).find(child => child instanceof FocusInset) }
    function test_paneLineWaitsForTheKeyboard_data() {
        return [{tag: "omarchy"}, {tag: "macos"}, {tag: "windows"}]
    }
    function test_paneLineWaitsForTheKeyboard(data) {
        const motion = App.settings.reduceMotion
        try {
            desktopProfile = data.tag
            compare(Style.desktop.platform, data.tag)
            App.settings.reduceMotion = true
            const win = makeWin(1280, true)
            activate(win)
            const { accounts, sidebar, list, view } = win.parts
            const lines = [accounts, sidebar, list, view].map(paneLine)
            const shown = () => lines.map(line => line.opacity).join(" ")
            const feeds = sidebar.children.find(c => c.model === App.sidebar)
            const clickFeed = () => {
                const row = App.sidebar.rowForView(5, App.articleDetails(App.articles.articleIdAt(0)).feedId)
                mouseClick(feeds.itemAtIndex(row))
                compare(App.viewKind, 5)
            }
            verify(list.activeFocus)
            compare(shown(), "0 0 0 0")                 // just opened
            clickFeed()
            verify(list.activeFocus)
            compare(shown(), "0 0 0 0")
            keyClick(Qt.Key_J)                          // the first key still reads the first story, whose row shows it
            const rows = list.children.find(c => c.model === App.articles)
            verify(win.currentArticleId > 0 && rows.currentItem.focused)
            compare(shown(), "0 0 0 0")

            App.selectView(3, 0)
            keyClick(Qt.Key_Left)
            verify(sidebar.currentItem.focused)
            compare(shown(), "0 0 0 0")
            keyClick(Qt.Key_Right)
            compare(win.focusedPane, 2)
            compare(shown(), "0 0 1 0")                 // no story is selected to show it
            clickFeed()
            compare(shown(), "0 0 0 0")

            keyClick(Qt.Key_J)
            keyClick(Qt.Key_Return)
            compare(win.focusedPane, 3)
            compare(shown(), "0 0 0 1")
            mouseClick(view, view.width / 2, view.height - 40)     // Chromium takes this press itself
            compare(shown(), "0 0 0 0")
            compare(win.focusedPane, 3)
            keyClick(Qt.Key_Left)
            keyClick(Qt.Key_U)
            compare(win.focusedPane, 0)
            const people = accounts.children.find(c => c.model === App.accounts)
            verify(people.count > 1 && people.currentItem.focused)
            compare(shown(), "0 0 0 0")                 // the selected account shows it
            keyClick(Qt.Key_J)
            compare(people.currentIndex, 1)
            verify(people.currentItem.focused && !people.itemAtIndex(0).focused)
            compare(shown(), "0 0 0 0")
            keyClick(Qt.Key_K)
            people.contentY = people.currentItem.height            // as with more accounts than fit
            compare(shown(), "1 0 0 0")
            mouseClick(accounts, accounts.width / 2, accounts.height - 10)
            compare(shown(), "0 0 0 0")

            if (data.tag !== "macos") return
            keyClick(Qt.Key_Right)
            keyClick(Qt.Key_Right)
            App.selectView(3, 0)
            compare(shown(), "0 0 1 0")
            mouseClick(findChild(win.header, "macToolbar"), 300, 4)       // above the window's content
            compare(shown(), "0 0 0 0")
        } finally {
            App.settings.reduceMotion = motion
            App.accountFilter = 0
            desktopProfile = ""
        }
    }
    function test_paneLineNeedsAMove() {
        const motion = App.settings.reduceMotion
        try {
            App.settings.reduceMotion = true
            const win = makeWin(1280, true)
            activate(win)
            const list = win.parts.list, line = paneLine(list)
            win.sidebarCollapsed = true
            keyClick(Qt.Key_Left)                       // nowhere to go
            verify(list.activeFocus)
            compare(line.opacity, 0)
            keyClick(Qt.Key_Backslash, Qt.ControlModifier)
            verify(!win.sidebarCollapsed && win.parts.sidebar.activeFocus)
            keyClick(Qt.Key_Right)
            verify(list.activeFocus)
            compare(line.opacity, 1)

            App.articles.searchQuery = "no story says this"
            tryCompare(list, "emptyKind", "noMatches")
            mouseClick(list, list.width / 2, list.height / 4)
            compare(line.opacity, 0)
            keyClick(Qt.Key_Right)                      // no story to read
            verify(list.activeFocus)
            compare(line.opacity, 0)
        } finally {
            App.articles.searchQuery = ""
            App.settings.reduceMotion = motion
        }
    }

    function test_scrolledPaneFocus_data() {
        return [{tag: "stories", sidebar: false}, {tag: "subscriptions", sidebar: true}]
    }
    function test_scrolledPaneFocus(data) {
        const motion = App.settings.reduceMotion
        try {
            App.settings.reduceMotion = true
            verify(TestSeed.setTheme(false, 20))
            const win = makeWin(1100, true)
            win.height = 400
            activate(win)
            if (data.sidebar) keyClick(Qt.Key_Left)
            else keyClick(Qt.Key_J)
            const pane = data.sidebar ? win.parts.sidebar : win.parts.list
            const rows = pane.children.find(child => child.model === (data.sidebar ? App.sidebar : App.articles))
            const inset = pane.children.find(child => child instanceof FocusInset)
            const item = () => data.sidebar ? pane.currentItem : rows.currentItem
            const at = () => data.sidebar ? pane.currentRow : rows.currentIndex
            tryVerify(() => item() && item().focused)
            win.update()            // the frame after the key may already be there, see ReaderWindows.activate()
            verify(waitForRendering(rows))
            compare(inset.opacity, 0)
            const index = at()
            if (!data.sidebar) {
                keyClick(Qt.Key_Left)
                keyClick(Qt.Key_Right)          // J alone would not show the line
                tryVerify(() => item() && item().focused)
                compare(at(), index)
            }
            mouseWheel(rows, 80, 120, 0, -960)
            tryVerify(() => !rows.moving && (!item() || item().y + item().height <= rows.contentY))
            tryCompare(inset, "opacity", 1)
            const offset = rows.contentY
            keyClick(data.sidebar ? Qt.Key_Right : Qt.Key_Left)
            compare(inset.opacity, 0)
            keyClick(data.sidebar ? Qt.Key_Left : Qt.Key_Right)
            compare(inset.opacity, 1)
            compare(at(), index)
            compare(rows.contentY, offset)
            keyClick(Qt.Key_J)
            compare(at(), index + 1)
            tryVerify(() => item() && item().focused && inset.opacity === 0)
        } finally {
            App.settings.reduceMotion = motion
            TestSeed.setTheme(true, 12)
        }
    }

    // Every stop of one round of Tab. Buttons by name, the panes and the page by what they are.
    function tabStop(win) {
        const { accounts, sidebar, list, view } = win.parts
        const item = win.activeFocusItem
        const pane = [accounts, sidebar, list, view].indexOf(item)
        return pane >= 0 ? ["accounts", "sidebar", "list", "article"][pane] : view.webFocused ? "page" : item.objectName || item.label
    }
    function pageLink(view) {
        let link
        view.scrollTarget().runJavaScript("document.activeElement.tagName === 'A' ? document.activeElement.textContent : ''", text => link = text)
        tryVerify(() => link !== undefined)
        return link
    }
    function test_tabStopsOncePerGroup_data() {
        const rows = []
        for (const platform of ["omarchy", "macos", "windows"])
            for (const width of [1280, 900]) rows.push({tag: platform + " " + width, platform, width})
        return rows
    }
    function test_tabStopsOncePerGroup(data) {
        const motion = App.settings.reduceMotion
        try {
            desktopProfile = data.platform
            App.settings.reduceMotion = true
            const id = TestSeed.addArticle("Links", '<p><a href="https://fixture.example/a">A</a> <a href="https://fixture.example/b">B</a></p>', "https://fixture.example/links")
            bulkFeed = App.articleDetails(id).feedId
            const win = makeWin(data.width, true)
            activate(win)
            const { sidebar, list, view } = win.parts
            const mac = data.platform === "macos", wide = data.width === 1280
            list.activate(App.articles.rowForArticle(id))
            readers.waitForDocument(view)
            verify(list.activeFocus)
            const left = wide ? ["sidebar", mac ? "toggleSidebar" : "refreshAll"] : mac ? ["toggleSidebar"] : []
            const stops = ["openSearch", "All (" + KeyMap.label("Ctrl+3") + ")", "Reader View (T)", "article"]
            // The page is one stop of the window, but Chromium takes one press for each of its links.
            keyClick(Qt.Key_Tab)
            for (const stop of stops) {
                compare(tabStop(win), stop)
                keyClick(Qt.Key_Tab)
            }
            compare(tabStop(win), "page")
            compare(win.focusedPane, 3)
            for (const link of ["A", "B"]) {
                tryVerify(() => pageLink(view) === link)
                compare(tabStop(win), "page")
                keyClick(Qt.Key_Tab)
            }
            tryVerify(() => !view.webFocused)
            for (const stop of left.concat("list")) {
                compare(tabStop(win), stop)
                if (stop !== "list") keyClick(Qt.Key_Tab)
            }
            // And back, into the page at its last link.
            for (const stop of left.slice().reverse()) {
                keyClick(Qt.Key_Backtab, Qt.ShiftModifier)
                compare(tabStop(win), stop)
            }
            keyClick(Qt.Key_Tab, Qt.ShiftModifier)
            compare(tabStop(win), "page")
            for (const link of ["B", "A"]) {
                tryVerify(() => pageLink(view) === link)
                compare(tabStop(win), "page")
                keyClick(Qt.Key_Backtab, Qt.ShiftModifier)
            }
            tryVerify(() => !view.webFocused)
            for (const stop of stops.slice().reverse().concat("list")) {
                compare(tabStop(win), stop)
                if (stop !== "list") keyClick(Qt.Key_Backtab, Qt.ShiftModifier)
            }
        } finally {
            App.settings.reduceMotion = motion
            desktopProfile = ""
        }
    }
    function test_arrowsChooseInAGroup_data() {
        return [{tag: "omarchy"}, {tag: "macos"}, {tag: "windows"}]
    }
    function test_arrowsChooseInAGroup(data) {
        const motion = App.settings.reduceMotion
        try {
            desktopProfile = data.tag
            App.settings.reduceMotion = true
            const win = makeWin(1280, true)
            activate(win)
            const { sidebar, list, view } = win.parts
            const line = paneLine(view)
            keyClick(Qt.Key_J)
            const id = win.currentArticleId
            const buttons = Style.tabStops(view.toolbar)
            verify(buttons.length >= 7)
            keyClick(Qt.Key_Tab); keyClick(Qt.Key_Tab); keyClick(Qt.Key_Tab)
            const xs = []
            for (const button of buttons) {
                verify(button.activeFocus, button.label)
                xs.push(button.mapToItem(null, 0, 0).x)
                keyClick(Qt.Key_Right)
            }
            compare(xs, xs.slice().sort((a, b) => a - b))
            verify(buttons[buttons.length - 1].activeFocus && !view.browserOpen)    // stays at the end
            keyClick(Qt.Key_Left)
            verify(buttons[buttons.length - 2].activeFocus)
            compare(win.focusedPane, 3)

            keyClick(Qt.Key_Escape)                     // back to the pane, and its own keys
            verify(view.activeFocus)
            compare(line.opacity, 1)
            keyClick(Qt.Key_Left)
            verify(list.activeFocus)
            compare(win.currentArticleId, id)

            keyClick(Qt.Key_Tab); keyClick(Qt.Key_Tab)
            const modes = list.viewSwitch
            verify(modes.all.activeFocus)               // the filter in use, though it is the last one
            keyClick(Qt.Key_Left)
            verify(modes.unread.activeFocus)
            compare(App.viewMode, 0)
            keyClick(Qt.Key_Return)
            compare(App.viewMode, 1)
            keyClick(Qt.Key_Escape)
            verify(list.activeFocus)

            // Tab enters the header at Search. Mark all as read is beside it.
            keyClick(Qt.Key_Tab)
            compare(win.activeFocusItem.objectName, "openSearch")
            keyClick(Qt.Key_Left)
            compare(win.activeFocusItem.objectName, "markAllRead")
            keyClick(Qt.Key_Right)
            compare(win.activeFocusItem.objectName, "openSearch")
            keyClick(Qt.Key_Left)
            for (let row = 0; row < App.articles.count; ++row) App.setRead(App.articles.articleIdAt(row), true)
            tryVerify(() => list.activeFocus)           // with nothing left to mark, the button goes

            // A button on its own leaves the arrows to the panes.
            keyClick(Qt.Key_Tab)
            compare(win.activeFocusItem.objectName, "openSearch")
            keyClick(Qt.Key_Left)
            verify(sidebar.activeFocus)

            // In a search the arrows move the cursor, and Escape closes it from its own button only.
            keyClick(Qt.Key_Slash)
            keyClick("a")
            const input = win.activeFocusItem
            keyClick(Qt.Key_Left)
            verify(input.activeFocus)
            compare(input.cursorPosition, 0)
            keyClick(Qt.Key_Tab); keyClick(Qt.Key_Tab)
            verify(within(win.activeFocusItem, list))
            keyClick(Qt.Key_Escape)
            verify(list.searchOpen && list.activeFocus)
            keyClick(Qt.Key_Escape)
            verify(!list.searchOpen && list.activeFocus)
        } finally {
            App.articles.searchQuery = ""
            App.viewMode = 0
            App.settings.reduceMotion = motion
            desktopProfile = ""
        }
    }

    // Notices keep a stop of their own, and an open web page leaves only what is on screen.
    function test_tabReachesNoticesAndWebsite() {
        const motion = App.settings.reduceMotion
        try {
            App.settings.reduceMotion = true
            const win = makeWin(1280, true)
            activate(win)
            const { sidebar, list, view } = win.parts
            win.banner.show("Sign-in expired", "Sign in again")
            keyClick(Qt.Key_Left)
            tryVerify(() => win.banner.y === 0)
            keyClick(Qt.Key_Backtab, Qt.ShiftModifier)
            compare(tabStop(win), "bannerAction")
            keyClick(Qt.Key_Tab)
            verify(sidebar.activeFocus)
            keyClick(Qt.Key_Backtab, Qt.ShiftModifier)
            keyClick(Qt.Key_Right)
            compare(tabStop(win), "Dismiss")
            keyClick(Qt.Key_Return)
            verify(!win.banner.shown)
            verify(sidebar.activeFocus)                 // not lost with the banner

            keyClick(Qt.Key_Right)
            keyClick(Qt.Key_J)
            keyClick(Qt.Key_Right)
            verify(view.browserOpen && view.activeFocus)
            keyClick(Qt.Key_Backtab, Qt.ShiftModifier)
            compare(tabStop(win), "Reader View (T)")
            keyClick(Qt.Key_Right)
            verify(view.browserOpen && !view.activeFocus)
            keyClick(Qt.Key_Escape)                     // first off the button, then out of the page
            verify(view.browserOpen && view.activeFocus)
            keyClick(Qt.Key_Tab)
            compare(tabStop(win), "page")
            keyClick(Qt.Key_Escape)
            verify(!view.browserOpen && list.activeFocus)
        } finally {
            App.settings.reduceMotion = motion
        }
    }

    // The website stays open while Tab goes on to the list, and the next keys work in the pane Tab went to.
    function test_tabWhileBrowsing() {
        const motion = App.settings.reduceMotion
        try {
            App.settings.reduceMotion = true
            const win = makeWin(1280, true)
            activate(win)
            const { list, view } = win.parts
            const modes = list.viewSwitch
            keyClick(Qt.Key_J)
            keyClick(Qt.Key_Right)
            verify(view.browserOpen && view.activeFocus)
            const back = () => keyClick(Qt.Key_Backtab, Qt.ShiftModifier)
            back(); back()
            verify(modes.all.activeFocus)
            compare(win.focusedPane, 2)
            keyClick(Qt.Key_Left)
            verify(modes.unread.activeFocus)
            keyClick(Qt.Key_Escape)
            verify(list.activeFocus && view.browserOpen)
            win.confirmDialog.show()
            win.confirmDialog.close()
            tryVerify(() => list.activeFocus)           // not the button that Escape left

            const first = win.currentArticleId
            keyClick(Qt.Key_Tab); keyClick(Qt.Key_Tab)
            verify(modes.all.activeFocus)
            keyClick(Qt.Key_Down)
            compare(win.currentArticleId, App.articles.articleIdAt(1))
            verify(win.currentArticleId !== first && list.activeFocus)

            keyClick(Qt.Key_Right)
            verify(view.browserOpen)
            back(); back(); back(); back()
            verify(list.activeFocus)
            for (let i = 0; i < 3; ++i) keyClick(Qt.Key_Tab)
            compare(tabStop(win), "Reader View (T)")
            compare(win.focusedPane, 3)
            keyClick(Qt.Key_Escape)
            verify(view.activeFocus && view.browserOpen)
            keyClick(Qt.Key_Escape)
            verify(!view.browserOpen && list.activeFocus)
        } finally {
            App.settings.reduceMotion = motion
        }
    }
    // Chromium takes the press itself, so only its focus says that the keys belong to the website again.
    function test_clickedWebsiteTakesTheKeys() {
        const motion = App.settings.reduceMotion
        try {
            App.settings.reduceMotion = true
            const win = makeWin(1280, true)
            activate(win)
            const { list, view } = win.parts
            const click = () => { mouseClick(view, view.width / 2, view.height - 40); tryVerify(() => view.webFocused) }
            keyClick(Qt.Key_J)
            const id = win.currentArticleId
            keyClick(Qt.Key_Right)
            verify(view.browserOpen)
            keyClick(Qt.Key_Backtab, Qt.ShiftModifier)
            keyClick(Qt.Key_Backtab, Qt.ShiftModifier)
            verify(list.viewSwitch.all.activeFocus)
            compare(win.focusedPane, 2)
            click()
            compare(win.focusedPane, 3)
            keyClick(Qt.Key_Down)                       // scrolls the page
            compare(win.currentArticleId, id)
            win.confirmDialog.show()
            win.confirmDialog.close()
            tryVerify(() => view.activeFocus)           // not the filter
            compare(win.focusedPane, 3)
        } finally {
            App.settings.reduceMotion = motion
        }
    }
    // The empty article is the only stop of a narrow window, so Tab moves nothing there. The Mac header adds its buttons.
    function test_tabWithOneStop_data() { return [{tag: "omarchy"}, {tag: "windows"}] }
    function test_tabWithOneStop(data) {
        const motion = App.settings.reduceMotion, compact = App.settings.compactList
        try {
            desktopProfile = data.tag
            App.settings.reduceMotion = true
            App.settings.compactList = true
            const win = makeWin(480, true)
            activate(win)
            const view = win.parts.view, line = paneLine(view)
            keyClick(Qt.Key_Right)
            verify(view.activeFocus)
            compare(line.opacity, 1)
            compare(win.tabGroups().length, 1)
            mouseClick(win.contentItem, 200, win.contentItem.height - 5)      // the status bar takes no focus
            verify(view.activeFocus)
            compare(line.opacity, 0)
            keyClick(Qt.Key_Tab)
            keyClick(Qt.Key_Backtab, Qt.ShiftModifier)
            verify(view.activeFocus)
            compare(line.opacity, 0)
        } finally {
            App.settings.reduceMotion = motion
            App.settings.compactList = compact
            desktopProfile = ""
        }
    }
    function test_tabSkipsAnEmptyPage_data() { return [{tag: "omarchy"}, {tag: "macos"}, {tag: "windows"}] }
    function test_tabSkipsAnEmptyPage(data) {
        const motion = App.settings.reduceMotion
        try {
            desktopProfile = data.tag
            App.settings.reduceMotion = true
            const win = makeWin(1280, true)
            activate(win)
            const seen = []
            for (let i = 0; i < 6; ++i) { keyClick(Qt.Key_Tab); seen.push(tabStop(win)) }
            compare(seen, ["openSearch", "All (" + KeyMap.label("Ctrl+3") + ")", "article", "sidebar",
                           data.tag === "macos" ? "toggleSidebar" : "refreshAll", "list"])
        } finally {
            App.settings.reduceMotion = motion
            desktopProfile = ""
        }
    }

    function test_tabThenNavigate_data() {
        return [{tag: "host"}, {tag: "windows", windows: true}]
    }
    function test_tabThenNavigate(data) {
        const motion = App.settings.reduceMotion
        try {
            if (data.windows) windowsPreview = true
            App.settings.reduceMotion = true
            const win = makeWin(1100, true)
            activate(win)
            const list = win.parts.list
            const rows = list.children.find(c => c.model === App.articles)
            const subs = win.parts.sidebar
            keyClick(Qt.Key_J)
            const first = rows.currentItem
            const other = rows.itemAtIndex(1)
            verify(first.focused && subs.currentItem.selected && !subs.currentItem.focused)
            const focused = String(first.surface)
            mouseMove(other, 50, 20)
            tryVerify(() => !Qt.colorEqual(other.surface, Theme.background))
            keyClick(Qt.Key_Left)
            verify(!first.focused && first.selected && subs.currentItem.focused)
            tryVerify(() => String(first.surface) !== focused)
            verify(!Qt.colorEqual(first.surface, other.surface))
            keyClick(Qt.Key_Tab)
            const order = ["refreshAll", "addSubscription", "openSettings"]
            if (Style.desktop.macOS) order.unshift("toggleSidebar")
            for (const name of order) {
                compare(win.activeFocusItem.objectName, name)
                keyClick(Qt.Key_Right)
            }
            compare(win.activeFocusItem.objectName, "openSettings")
            keyClick(Qt.Key_Tab)
            verify(list.activeFocus)
            keyClick(Qt.Key_Tab)
            compare(win.activeFocusItem.objectName, "openSearch")
            compare(win.focusedPane, 2)
            keyClick(Qt.Key_J)
            compare(App.viewKind, 3)
            compare(win.currentArticleId, App.articles.articleIdAt(1))
            verify(list.activeFocus && rows.currentItem.focused)
            keyClick(Qt.Key_Tab)
            compare(win.activeFocusItem.objectName, "openSearch")
            keyClick(Qt.Key_Return)
            verify(win.typing)
            keyClick(Qt.Key_Tab)
            compare(win.activeFocusItem.objectName, "closeSearch")
            keyClick(Qt.Key_Return)
            verify(!list.searchOpen && list.activeFocus)
        } finally {
            App.settings.reduceMotion = motion
            windowsPreview = false
        }
    }

    SignalSpy { id: refreshSpy; target: App; signalName: "syncingChanged" }
    property bool macPreview: false
    Binding { target: Style.desktop; property: "platform"; value: "macos"; when: tc.macPreview }

    function test_macOverlayKeepsItsButtonsBesideTheSidebar() {
        const motion = App.settings.reduceMotion
        try {
            macPreview = true
            App.settings.reduceMotion = true
            const win = makeWin(1000, true)
            activate(win)
            compare(win.mode, 2)
            const toggle = findChild(win.header, "toggleSidebar")
            mouseClick(toggle)
            verify(win.overlayOpen)
            verify(waitForPolish(win))
            const right = toggle.mapToItem(null, toggle.width, 0).x
            verify(right <= App.settings.sidebarWidth, "The button must stay above the sidebar, not at " + right)
            mouseClick(toggle)
            verify(!win.overlayOpen)
        } finally {
            App.settings.reduceMotion = motion
            macPreview = false
        }
    }

    function test_macTextUsesTheSystemFont() {
        // Dialogs, toasts and banners included: they are created with the window.
        verify(Theme.fontFamily !== Theme.systemFontFamily, "The two fonts must differ for this test")
        try {
            macPreview = true
            const win = makeWin(1000, true)
            activate(win)
            const wrong = []
            let count = 0
            const visit = item => {
                if (item instanceof Text || item instanceof TextInput || item instanceof TextEdit) {
                    ++count
                    if (item.font.family === Theme.fontFamily) wrong.push(item.text || String(item.parent))
                }
                for (const child of item.children) visit(child)
            }
            visit(win.contentItem.parent || win.contentItem)
            verify(count > 100)
            compare(wrong, [])
        } finally {
            macPreview = false
        }
    }

    function test_desktopFilters_data() {
        return ["linux", "omarchy", "windows", "macos"].map(profile => ({tag: profile, profile}))
    }
    function test_searchIcon_data() { return test_desktopFilters_data() }
    function test_searchIcon(data) {
        try {
            desktopProfile = data.profile
            const win = makeWin(1280, true)
            activate(win)
            const list = win.parts.list
            const header = list.headerHost || list
            const button = list.firstControl
            const title = findChild(header, "viewTitle")
            verify(waitForPolish(win))
            verify(within(button, header) && button.visible && title.visible)
            compare(button.iconSource, Icons.search)
            compare(button.width, 28)
            compare(button.mapToItem(header, button.width, 0).x, header.width - 10)
            if (!list.headerHost) compare(win.header.height, 0)
            for (const command of ["click", "ctrl-f", "slash"]) {
                if (command === "click") mouseClick(button)
                else if (command === "ctrl-f") keyClick(Qt.Key_F, Qt.ControlModifier)
                else keyClick(Qt.Key_Slash)
                verify(list.searchOpen && win.typing && within(win.activeFocusItem, header), command)
                verify(!button.visible && !title.visible)
                keyClick("a")
                compare(list.searchText, "a")
                keyClick(Qt.Key_Escape)
                verify(button.visible && title.visible && !list.searchOpen && list.activeFocus)
                compare(App.articles.searchQuery, "")
            }
        } finally {
            App.articles.searchQuery = ""
            desktopProfile = ""
        }
    }

    function test_desktopFilters(data) {
        const original = Theme.dark
        try {
            desktopProfile = data.profile
            const win = makeWin(1280, true)
            activate(win)
            compare(Style.desktop.platform, data.profile)
            const modes = win.parts.list.viewSwitch
            const buttons = [modes.starred, modes.unread, modes.all]
            for (const [width, size] of [[384, 12], [Style.listMin, 20]]) {
                App.settings.listWidth = width
                verify(TestSeed.setTheme(size === 12, size))
                tryCompare(modes, "width", width)
                verify(waitForPolish(win))
                const centers = buttons.map(b => b.mapToItem(modes, b.width / 2, 0).x)
                verify(centers[0] > 0 && centers[2] < modes.width)
                verify(buttons.reduce((sum, b) => sum + b.width, 0) < width)
                for (const button of buttons) {
                    mouseClick(button)
                    compare(App.viewMode, button.mode)
                    verify(waitForPolish(win))
                    compare(buttons.map(b => b.mapToItem(modes, b.width / 2, 0).x), centers)
                    for (const b of buttons) {
                        const caption = findItem(b, c => c instanceof Text && c.text === b.title)
                        compare(caption.visible, b === button)
                        if (caption.visible) verify(caption.paintedWidth <= caption.width + 1)
                        verify(findItem(b, c => c instanceof Icon && c.visible && c.ready))
                        verify(b.Accessible.name.length > 0 && b.height >= 28)
                    }
                }
            }
        } finally {
            TestSeed.setTheme(original, 12)
            desktopProfile = ""
        }
    }

    function test_macToolbarDoubleClick() {
        try {
            macPreview = true
            const win = makeWin(760, true)
            win.height = 540
            activate(win)
            const size = Qt.size(win.width, win.height)
            const header = win.header
            const bar = findChild(header, "macToolbar")
            compare(typeof bar.doubleClickAction(), "string")
            // Change the preference between clicks without touching the user's desktop settings.
            let action = "Maximize"
            bar.doubleClickAction = () => action
            const drag = findChild(header, "windowDrag")
            mousePress(header, 200, 6)
            verify(!drag.moved)
            mouseMove(header, 240, 6, 10, Qt.LeftButton)
            verify(drag.moved)
            verify(!drag.pressed)
            // AppKit may keep the release of a drag to itself, so there is none here.
            // A hand that moves while it presses a button still clicks it, and leaves the window alone.
            const toggle = findChild(header, "toggleSidebar")
            const shown = bar.sidebarShown
            mouseClick(toggle)
            tryVerify(() => bar.sidebarShown !== shown)
            mouseClick(toggle)
            tryVerify(() => bar.sidebarShown === shown)
            drag.moved = false
            mousePress(toggle, 4, 15)
            mouseMove(toggle, 14, 15, 10, Qt.LeftButton)
            mouseMove(toggle, 25, 15, 10, Qt.LeftButton)
            verify(!drag.moved)
            mouseRelease(toggle, 25, 15)
            tryVerify(() => bar.sidebarShown !== shown)
            mouseClick(toggle)
            tryVerify(() => bar.sidebarShown === shown)
            compare(win.visibility, Window.Windowed)
            // The window grows while the second press is still down. The hand stays where it is on the screen, give or
            // take a point. If that moves the window, AppKit takes the large frame for the one to shrink to.
            win.x += 40
            win.y += 40
            const hand = Qt.point(win.x + 300, win.y + 6)
            let held = false, shift = 0
            const slip = () => {
                const x = hand.x + 1 - win.x, y = hand.y - win.y
                shift = Math.max(Math.abs(x - 300), Math.abs(y - 6))
                mouseMove(header, x, y, -1, Qt.LeftButton)
                held = drag.pressed
            }
            drag.doubleClicked.connect(slip)
            mouseDoubleClickSequence(header, 300, 6)
            drag.doubleClicked.disconnect(slip)
            verify(shift >= Application.styleHints.startDragDistance, "The window must have grown under the pointer")
            verify(held, "A double-click must not move the window it has just enlarged")
            tryCompare(win, "visibility", Window.Maximized)
            for (action of ["None", "Unknown"]) {
                mouseDoubleClickSequence(header, 300, 6)
                compare(win.visibility, Window.Maximized)
            }
            action = "Maximize"
            mouseDoubleClickSequence(header, 300, 6)
            tryCompare(win, "visibility", Window.Windowed)
            tryVerify(() => win.width === size.width && win.height === size.height)

            action = "Minimize"
            mouseDoubleClickSequence(header, 300, 6)
            tryCompare(win, "visibility", Window.Minimized)
            // AppKit drops this while the window is still on its way into the Dock, so ask until it stays.
            let since = 0, frames = 0
            win.frameSwapped.connect(() => ++frames)
            tryVerify(() => {
                if (win.visibility === Window.Minimized) { win.showNormal(); since = Date.now(); frames = 0 }
                win.update()
                return Date.now() - since > 700 && frames > 0
            })
            activate(win)

            action = "Fill"
            // Whether a second Fill brings the old size back is up to macOS: with some versions and settings even a
            // window with a native title bar stays filled. The toolbar has to do the same as macOS with this window.
            const reset = () => {
                win.showNormal()
                win.width = size.width
                win.height = size.height
                tryVerify(() => win.width === size.width && win.height === size.height)
            }
            const settledSize = () => {
                let last = "", since = 0
                tryVerify(() => {
                    const now = win.width + "x" + win.height
                    if (now !== last) { last = now; since = Date.now() }
                    return Date.now() - since > 700
                })
                return last
            }
            const fillTwice = fill => {
                fill()
                tryVerify(() => win.width > size.width || win.height > size.height)
                const once = settledSize()
                fill()
                return [once, settledSize()]
            }
            const clicked = fillTwice(() => mouseDoubleClickSequence(header, 300, 6))
            reset()
            if (MacTitleBar.fill(win)) {
                settledSize()
                reset()
                compare(clicked, fillTwice(() => MacTitleBar.fill(win)))
                reset()
            } else compare(clicked[1], size.width + "x" + size.height)      // Zoom instead of Fill, which does go back

            mouseClick(findChild(header, "openSearch"))
            tryVerify(() => win.typing)
            win.parts.list.searchText = "Alpha"
            mouseDoubleClickSequence(win.activeFocusItem, 8, win.activeFocusItem.height / 2)
            compare(win.activeFocusItem.selectedText, "Alpha")
            mouseDoubleClickSequence(findChild(header, "exactSearch"))
            compare(win.visibility, Window.Windowed)
            verify(win.typing)
            keyClick(Qt.Key_Escape)
        } finally {
            macPreview = false
        }
    }

    // The menu bar of macOS. What AppKit does with it is in tst_macmenu.
    function menuItem(win, menu, text) {
        const m = win.appMenu.menus.findIndex(entry => entry.title === menu)
        const i = win.appMenu.menus[m].items.findIndex((item, index) => item.text !== undefined && win.appMenu.state(m, index).text === text)
        verify(i >= 0, menu + ": " + text)
        return { state: () => win.appMenu.state(m, i), run: () => win.appMenu.run(m, i) }
    }
    function test_menuBarShowsTheKeysOfTheWindow() {
        const seen = {}
        try {
            macPreview = true
            const win = makeWin(1280)
            const listed = [].concat(...KeyMap.groups.map(group => group.keys.map(key => key[0]))).join(" ").split(/ \/ | or | /)
            const standard = ["Ctrl+W", "Ctrl+M", "Ctrl+Meta+F", "Ctrl+Shift+Z", "Ctrl+X", "Ctrl+C", "Ctrl+V", "Ctrl+A"]
            for (const menu of win.appMenu.structure()) {
                verify(menu.title && menu.items.length)
                for (const item of menu.items) {
                    if (item.text === undefined) continue
                    verify(item.text && (item.own || item.system), menu.title + ": " + item.text)
                    if (!item.keys) continue
                    verify(!seen[item.keys], item.keys + " is used twice")
                    seen[item.keys] = true
                    verify(standard.includes(item.keys) || listed.includes(item.keys), item.keys + " is not in the list of shortcuts")
                }
            }
            verify(seen["Ctrl+M"] && seen["S"])
            compare(KeyMap.label(KeyMap.reorder), "⇧⌘M")
        } finally {
            macPreview = false
        }
        if (Qt.platform.os !== "osx") compare(KeyMap.reorder, "Ctrl+M")
    }
    function test_menuBarActsOnTheOpenArticle() {
        const win = makeWin(1400, true)
        activate(win)
        const star = menuItem(win, "Article", "Star")
        verify(!star.state().enabled && !menuItem(win, "Article", "Copy Link").state().enabled && !menuItem(win, "Article", "Reader View").state().enabled)
        star.run()
        verify(menuItem(win, "Article", "Next Article").state().enabled)
        menuItem(win, "Article", "Next Article").run()
        const id = win.currentArticleId
        verify(id > 0)
        tryVerify(() => star.state().enabled)
        verify(!App.articleDetails(id).isStarred)
        star.run()
        verify(App.articleDetails(id).isStarred)
        compare(star.state().text, "Unstar")
        menuItem(win, "Article", "Mark as Unread").run()
        verify(!App.articleDetails(id).isRead)
        menuItem(win, "Article", "Mark as Read").run()
        verify(App.articleDetails(id).isRead)
        // J in the sidebar steps through the sidebar, the menu through the articles.
        win.focusPane(1)
        menuItem(win, "Article", "Next Article").run()
        verify(win.currentArticleId > 0 && win.currentArticleId !== id)
        menuItem(win, "Article", "Previous Article").run()
        compare(win.currentArticleId, id)
    }
    function test_menuBarLeavesTypingAndDialogsAlone() {
        const win = makeWin(1400, true)
        activate(win)
        menuItem(win, "Article", "Next Article").run()
        const id = win.currentArticleId
        const star = menuItem(win, "Article", "Star"), copy = menuItem(win, "Edit", "Copy"), paste = menuItem(win, "Edit", "Paste")
        const undo = menuItem(win, "Edit", "Undo"), help = menuItem(win, "Help", "Keyboard Shortcuts")
        tryVerify(() => star.state().enabled)
        verify(!undo.state().enabled)
        menuItem(win, "Edit", "Find").run()
        tryVerify(() => win.typing)
        keyClick(Qt.Key_S); keyClick(Qt.Key_J)
        compare(win.parts.list.searchText, "sj")
        verify(!star.state().enabled && !help.state().enabled && !copy.state().enabled)
        star.run()
        verify(!App.articleDetails(id).isStarred)
        menuItem(win, "Edit", "Select All").run()
        compare(win.activeFocusItem.selectedText, "sj")
        verify(copy.state().enabled)
        win.activeFocusItem.echoMode = TextInput.Password
        verify(!copy.state().enabled)
        win.activeFocusItem.echoMode = TextInput.Normal
        menuItem(win, "Edit", "Cut").run()
        compare(win.parts.list.searchText, "")
        verify(paste.state().enabled)
        paste.run()
        compare(win.parts.list.searchText, "sj")
        verify(undo.state().enabled)
        undo.run()
        compare(win.parts.list.searchText, "")
        win.parts.list.closeSearch()
        win.focusPane(2)
        tryVerify(() => star.state().enabled)

        win.parts.list.openMenu(0)
        tryCompare(win.parts.list.contextMenu, "opened", true)
        verify(!help.state().enabled && !menuItem(win, "File", "Add Subscription…").state().enabled)
        win.parts.list.contextMenu.close()
        tryCompare(win.parts.list.contextMenu, "opened", false)
        tryVerify(() => help.state().enabled)

        help.run()
        tryVerify(() => win.shortcutsDialog.open)
        const close = menuItem(win, "File", "Close Window")
        for (const item of [star, close, menuItem(win, "File", "Import OPML…"), menuItem(win, "View", "Ultra-compact List"), menuItem(win, "Help", "What's New")])
            verify(!item.state().enabled, item.state().text)
        close.run()
        verify(win.visible && win.shortcutsDialog.open)
        win.shortcutsDialog.close()
    }
    function test_menuBarCopiesFromTheArticle() {
        const win = makeWin(1400, true)
        activate(win)
        menuItem(win, "Article", "Next Article").run()
        readers.waitForDocument(win.parts.view)
        win.parts.view.scrollTarget().forceActiveFocus()        // as a click in the text does
        const copy = menuItem(win, "Edit", "Copy")
        verify(!copy.state().enabled)
        tryVerify(() => menuItem(win, "Edit", "Select All").state().enabled)
        menuItem(win, "Edit", "Select All").run()
        tryVerify(() => copy.state().enabled)
        for (const text of ["Cut", "Paste"]) verify(!menuItem(win, "Edit", text).state().enabled, text)
        copy.run()
        menuItem(win, "Edit", "Find").run()
        tryVerify(() => win.typing)
        tryVerify(() => {
            win.parts.list.searchText = ""
            menuItem(win, "Edit", "Paste").run()
            return win.parts.list.searchText.includes(App.articleDetails(win.currentArticleId).title)
        })
        win.parts.list.closeSearch()
    }
    // ⌘Z in a field of a web page takes back the typing, so the menu does too. Elsewhere it takes back Mark All as Read.
    function test_menuBarUndoesInAWebPage() {
        const win = makeWin(1400, true)
        activate(win)
        const id = TestSeed.addArticle("Form", "<p>Form</p>", TestSeed.servePage("<body><textarea></textarea></body>"))
        try {
            const undo = menuItem(win, "Edit", "Undo"), redo = menuItem(win, "Edit", "Redo")
            keyClick(Qt.Key_A)
            keyClick(Qt.Key_Return)
            compare(App.unreadCountInView(3, 0), 0)
            verify(TestSeed.openArticle(id))
            readers.waitForDocument(win.parts.view)
            win.parts.view.scrollTarget().forceActiveFocus()
            verify(undo.state().enabled && !redo.state().enabled)
            undo.run()
            tryVerify(() => App.unreadCountInView(3, 0) > 0)
            verify(!undo.state().enabled)

            App.selectView(3, 0)          // opening the article went to its feed
            const count = App.unreadCountInView(3, 0)
            menuItem(win, "Article", "Mark All as Read…").run()
            menuItem(win, "Article", "Mark All as Read…").run()
            compare(App.unreadCountInView(3, 0), count)
            keyClick(Qt.Key_Return)
            compare(App.unreadCountInView(3, 0), 0)
            win.parts.view.browserLoads = true
            verify(win.openBrowser())
            const page = win.parts.view.browser
            tryVerify(() => page.loadProgress === 100 && !page.loading)
            page.forceActiveFocus()
            const js = code => { let r; page.runJavaScript("String(" + code + ")", v => r = v); tryVerify(() => r !== undefined); return r }
            const shows = text => {
                for (let i = 0; i < 100 && js("document.querySelector('textarea').value") !== text; ++i) wait(20)
                compare(js("document.querySelector('textarea').value"), text)
            }
            page.runJavaScript("document.querySelector('textarea').focus()")
            shows("")
            js("document.execCommand('insertText', false, 'q')")          // as typing it does
            shows("q")
            undo.run()
            shows("")
            compare(App.unreadCountInView(3, 0), 0)
            const paste = menuItem(win, "Edit", "Paste")
            verify(paste.state().enabled && redo.state().enabled)
            win.focusPane(2)
            tryVerify(() => !paste.state().enabled && !redo.state().enabled)
            page.forceActiveFocus()
            tryVerify(() => paste.state().enabled)
            redo.run()
            shows("q")
            page.runJavaScript("document.activeElement.blur()")
            shows("q")
            undo.run()
            tryVerify(() => App.unreadCountInView(3, 0) > 0)
            shows("q")

            // The page's own alert has the keys, which no Shortcut says.
            const next = menuItem(win, "Article", "Next Article"), close = menuItem(win, "File", "Close Window")
            verify(next.state().enabled && close.state().enabled)
            page.runJavaScript("alert('Hello')")
            tryVerify(() => !next.state().enabled && !close.state().enabled && !win.settingsMenuEnabled)
            keyClick(Qt.Key_Escape)
            tryVerify(() => next.state().enabled && close.state().enabled && win.settingsMenuEnabled)

            // The answer can find the page closed.
            App.selectView(3, 0)
            menuItem(win, "Article", "Mark All as Read…").run()
            page.forceActiveFocus()
            undo.run()
            win.closeBrowser()
            wait(300)
        } finally {
            TestSeed.removeArticle(id)
        }
    }
    function test_menuBarClosesSettingsBeforeTheWindow() {
        const win = makeWin(1400, true)
        activate(win)
        const close = menuItem(win, "File", "Close Window")
        menuItem(win, "File", "Export OPML…").run()
        tryVerify(() => win.parts.settings.open)
        tryVerify(() => win.activeFocusItem && win.activeFocusItem.Accessible.name.endsWith("subscriptions as OPML"))
        compare(close.state().text, "Close Settings")
        menuItem(win, "Edit", "Find").run()
        tryVerify(() => win.typing)
        close.run()
        verify(!win.parts.settings.open && win.visible)
        compare(close.state().text, "Close Window")
        close.run()
        tryVerify(() => !win.visible)
    }
    function test_menuBarFollowsTheView() {
        const win = makeWin(1400, true)
        activate(win)
        const mode = App.viewMode, compact = App.settings.compactList
        try {
            for (const [text, value] of [["Starred", 2], ["Unread", 1], ["All", 0]]) {
                menuItem(win, "View", text).run()
                compare(App.viewMode, value)
                for (const other of ["Starred", "Unread", "All"]) compare(menuItem(win, "View", other).state().on, other === text)
            }
            menuItem(win, "View", compact ? "Standard List" : "Ultra-compact List").run()
            compare(App.settings.compactList, !compact)
            menuItem(win, "View", "Hide Sidebar").run()
            verify(win.sidebarCollapsed)
            menuItem(win, "View", "Show Sidebar").run()
            verify(!win.sidebarCollapsed)
            App.selectView(3, 0)
            verify(!menuItem(win, "Subscriptions", "Refresh Feed").state().enabled)
            verify(!menuItem(win, "Subscriptions", "Remove Subscription…").state().enabled && !menuItem(win, "Subscriptions", "Reorder…").state().enabled)
            const feed = App.articleDetails(App.articles.articleIdAt(0)).feedId
            App.selectView(5, feed)
            win.parts.sidebar.syncSelection()
            verify(menuItem(win, "Subscriptions", "Refresh Feed").state().enabled)
            verify(!menuItem(win, "Subscriptions", "Expand or Collapse Folder").state().enabled)
            menuItem(win, "Subscriptions", "Reorder…").run()
            tryVerify(() => win.parts.sidebar.reordering)
            // The move has every key, so no command works meanwhile.
            for (const menu of win.appMenu.menus.keys())
                for (const i of win.appMenu.menus[menu].items.keys()) verify(!win.appMenu.state(menu, i).enabled)
            keyClick(Qt.Key_Escape)
            tryVerify(() => !win.parts.sidebar.reordering)
            // A move in a hidden sidebar would have no keys to end it with.
            menuItem(win, "View", "Hide Sidebar").run()
            menuItem(win, "Subscriptions", "Reorder…").run()
            tryVerify(() => win.parts.sidebar.reordering && win.parts.sidebar.activeFocus)
            verify(!win.sidebarCollapsed)
            keyClick(Qt.Key_Escape)
            tryVerify(() => !win.parts.sidebar.reordering)
            menuItem(win, "Subscriptions", "Edit Subscription…").run()
            tryVerify(() => win.modal)
            keyClick(Qt.Key_Escape)
            tryVerify(() => !win.modal)
            // The sidebar has no row for a feed in a collapsed folder.
            const folder = TestSeed.putInFolder(feed, "Menu folder")
            const edit = menuItem(win, "Subscriptions", "Edit Subscription…")
            tryVerify(() => edit.state().enabled)
            App.sidebar.toggleFolder(folder)
            tryVerify(() => !edit.state().enabled)
        } finally {
            App.settings.compactList = compact
            App.viewMode = mode
            App.selectView(3, 0)
            TestSeed.resetSubscriptions()
        }
    }

    function test_macToolbarCommands() {
        const motion = App.settings.reduceMotion
        const retention = App.settings.retentionDays
        try {
            macPreview = true
            App.settings.reduceMotion = true
            App.settings.retentionDays = 0
            const win = makeWin(1280, true)
            activate(win)
            verify(win.header && win.header.visible, "The Mac window must expose its toolbar")
            compare(KeyMap.label("Ctrl+F"), "⌘F")
            compare(KeyMap.label("Ctrl+Shift+N"), "⇧⌘N")
            const toggle = findChild(win.header, "toggleSidebar")
            const refresh = findChild(win.header, "refreshAll")
            const search = findChild(win.header, "openSearch")
            verify(toggle && refresh && search)
            // Simulate a native title strip even on the offscreen platform.
            const nativeTop = win.header.SafeArea.margins.top
            win.header.SafeArea.additionalMargins.top = Math.max(0, 28 - nativeTop)
            verify(waitForPolish(win))
            if (nativeTop <= 36) compare(win.header.height, Math.max(52, Style.toolbarHeight))
            if (Qt.platform.os === "osx") {
                verify(win.flags & Qt.ExpandedClientAreaHint)
                verify(win.flags & Qt.NoTitleBarBackgroundHint)
            }
            mouseClick(toggle)
            verify(win.sidebarCollapsed && App.settings.sidebarCollapsed)
            verify(waitForPolish(win))
            const position = toggle.mapToItem(null, 0, 0)
            verify(position.x >= 88 || position.y >= win.header.SafeArea.margins.top,
                   "Leave room for the native window controls")
            keyClick(Qt.Key_Backslash, Qt.ControlModifier)
            verify(!win.sidebarCollapsed && win.parts.sidebar.activeFocus)
            for (const keyboard of [false, true]) {
                refreshSpy.clear()
                if (keyboard) keyClick(Qt.Key_R)
                else mouseClick(refresh)
                tryCompare(refreshSpy, "count", 2)
                win.focusPane(1)
                if (keyboard) keyClick(Qt.Key_F, Qt.ControlModifier)
                else mouseClick(search)
                verify(win.parts.list.searchOpen)
                compare(win.focusedPane, 2)
                verify(win.typing)
                win.parts.list.searchText = "Alpha"
                compare(App.articles.count, 3)
                keyClick(Qt.Key_Escape)
                verify(!win.parts.list.searchOpen && win.parts.list.activeFocus)
                compare(win.focusedPane, 2)
                compare(App.articles.count, 5)
            }
            keyClick(Qt.Key_J)
            const id = win.currentArticleId
            keyClick(Qt.Key_Right)
            verify(win.browserOpen && !win.visiblePanes().includes(1))
            mouseClick(toggle)
            verify(!win.browserOpen && win.parts.sidebar.activeFocus && !App.settings.sidebarCollapsed)
            keyClick(Qt.Key_Right)
            verify(win.parts.list.activeFocus)
            const star = findItem(win.header, c => c.label === "Star (S)")
            verify(star && star.visible && star.enabled)
            mouseClick(star)
            verify(App.articleDetails(id).isStarred)
            keyClick(Qt.Key_S)
            verify(!App.articleDetails(id).isStarred)
            const link = findItem(win.header, c => c.iconSource === Icons.link)
            verify(link.label.includes("⇧C"))
            TestSeed.takeCopies()
            mouseClick(link)
            keyClick(Qt.Key_C, Qt.ShiftModifier)
            compare(TestSeed.takeCopies(), [App.articleDetails(id).url, App.articleDetails(id).url])
            const modes = win.parts.list.viewSwitch
            modes.all.forceActiveFocus()
            keyClick(Qt.Key_Tab)
            compare(win.activeFocusItem.iconSource, Icons.reader)
            compare(win.focusedPane, 3)
            keyClick(Qt.Key_Backtab, Qt.ShiftModifier)
            verify(modes.all.activeFocus)
            compare(win.focusedPane, 2)
            for (const [button, key, mode] of [[modes.starred, Qt.Key_1, 2], [modes.unread, Qt.Key_2, 1], [modes.all, Qt.Key_3, 0]]) {
                mouseClick(button)
                compare(App.viewMode, mode)
                verify(button.Accessible.checked)
                keyClick(mode === 0 ? Qt.Key_1 : Qt.Key_3, Qt.ControlModifier)
                verify(!button.Accessible.checked)
                keyClick(key, Qt.ControlModifier)
                verify(button.Accessible.checked)
                compare(App.settings.viewMode, mode)
            }
            keyClick(Qt.Key_Comma, Qt.ControlModifier)
            verify(win.modal)
            keyClick(Qt.Key_F, Qt.ControlModifier)
            search.Accessible.pressAction()
            star.Accessible.toggleAction()
            verify(!win.parts.list.searchOpen && !App.articleDetails(id).isStarred)
            keyClick(Qt.Key_Escape)
            tryVerify(() => !win.modal && modes.all.activeFocus)
            compare(win.focusedPane, 2)
            keyClick(Qt.Key_J)
            verify(win.parts.list.activeFocus)
        } finally {
            App.settings.retentionDays = retention
            App.settings.reduceMotion = motion
            macPreview = false
        }
    }

    function test_searchSettingsFromReader() {
        const win = makeWin(1280, true)
        activate(win)
        const page = win.parts.settings
        keyClick(Qt.Key_Comma, Qt.ControlModifier)
        const frame = findChild(page, "settingsFrame")
        const left = frame.x
        keyClick(Qt.Key_F, Qt.ControlModifier)
        const search = findChild(page, "settingsSearch")
        verify(search.inputFocused && !win.parts.list.searchOpen)
        for (const letter of "font") keyClick(letter)
        keyClick(Qt.Key_Down)
        compare(win.activeFocusItem.glyph, "Article font")
        keyClick(Qt.Key_Down)
        compare(win.activeFocusItem.glyph, "Article size")
        keyClick(Qt.Key_Return)
        compare(win.activeFocusItem.objectName, "articleSize")
        compare(frame.x, left)
        compare(search.text, "")
        keyClick(Qt.Key_Slash)
        verify(search.inputFocused)
        search.text = "refresh"
        keyClick(Qt.Key_Return)
        compare(win.activeFocusItem.objectName, "refreshInterval")
        keyClick(Qt.Key_Space)
        const picker = findChild(page, "refreshInterval")
        tryVerify(() => picker.popup.visible)
        keyClick(Qt.Key_Escape)
        tryVerify(() => !picker.popup.visible)
        verify(page.open && picker.activeFocus)
        keyClick(Qt.Key_Escape)
        tryVerify(() => !page.open && win.parts.list.activeFocus)
    }

    function test_macHeaderFocusAfterSettings() {
        const motion = App.settings.reduceMotion
        const retention = App.settings.retentionDays
        try {
            macPreview = true
            App.settings.reduceMotion = true
            App.settings.retentionDays = 0
            const win = makeWin(1280, true)
            activate(win)
            function openAndCloseSettings(name) {
                const button = win.activeFocusItem
                compare(button.objectName, name)
                keyClick(Qt.Key_Comma, Qt.ControlModifier)
                verify(win.modal)
                verify(!button.visible)
                keyClick(Qt.Key_Escape)
                tryVerify(() => !win.modal && button.visible && button.activeFocus)
            }
            keyClick(Qt.Key_Left)
            keyClick(Qt.Key_Tab)
            openAndCloseSettings("toggleSidebar")
            keyClick(Qt.Key_Return)
            verify(win.sidebarCollapsed && win.parts.list.activeFocus)
            keyClick(Qt.Key_F, Qt.ControlModifier)
            win.parts.list.searchText = "Alpha"
            keyClick(Qt.Key_Backtab, Qt.ShiftModifier)
            verify(win.parts.list.activeFocus)
            keyClick(Qt.Key_Backtab, Qt.ShiftModifier)
            keyClick(Qt.Key_Right)
            openAndCloseSettings("refreshAll")
            refreshSpy.clear()
            keyClick(Qt.Key_Return)
            tryCompare(refreshSpy, "count", 2)
            keyClick(Qt.Key_Tab)
            verify(win.parts.list.activeFocus)
            keyClick(Qt.Key_Tab)
            verify(win.typing)
            compare(win.parts.list.searchText, "Alpha")
            keyClick(Qt.Key_Escape)
            verify(win.parts.list.activeFocus)
        } finally {
            App.settings.retentionDays = retention
            App.settings.reduceMotion = motion
            macPreview = false
        }
    }

    function resizeReader(win, width) {
        win.width = width
        // A simulated 1× Cocoa window can only represent even widths. If
        // rounding crosses a breakpoint, use the nearest width on its intended side.
        const tolerance = Qt.platform.os === "osx" ? 1 : 0
        const mode = Style.modeFor(width)
        tryVerify(() => Math.abs(win.width - width) <= tolerance && win.mode === Style.modeFor(win.width))
        if (win.mode !== mode)
            win.width = width + (width - win.width)
        tryCompare(win, "mode", mode)
        verify(Math.abs(win.width - width) <= tolerance)
    }

    function resizeMacHeader(win, width, inset) {
        resizeReader(win, width)
        win.header.SafeArea.additionalMargins.top = inset
        win.header.SafeArea.additionalMargins.left = inset
        win.header.SafeArea.additionalMargins.right = inset
        tryCompare(win.header, "width", win.width)
    }

    function test_macSearchAtMinimumListWidth() {
        const motion = App.settings.reduceMotion
        const original = Theme.dark
        const listWidth = App.settings.listWidth
        try {
            macPreview = true
            App.settings.reduceMotion = true
            App.settings.listWidth = Style.listMin
            verify(TestSeed.setTheme(false, 20))
            const win = makeWin(700, true)
            activate(win)
            keyClick(Qt.Key_J)
            keyClick(Qt.Key_F, Qt.ControlModifier)
            verify(win.typing)
            const input = win.activeFocusItem
            win.parts.list.searchText = "Alpha"
            for (const [width, inset] of [[1280, 0], [480, 44], [700, 0], [700, 44], [1100, 0], [1280, 0]]) {
                resizeMacHeader(win, width, inset)
                win.sidebarCollapsed = width === 1100
                verify(waitForPolish(win))
                verify(input.activeFocus && input.width >= input.contentWidth, "Show the complete query at large type")
                keyClick(Qt.Key_Backtab, Qt.ShiftModifier)
                verify(win.parts.list.activeFocus)
                keyClick(Qt.Key_Backtab, Qt.ShiftModifier)
                compare(win.activeFocusItem.objectName, "toggleSidebar", "width " + width)
                keyClick(Qt.Key_Tab)
                verify(win.parts.list.activeFocus)
                keyClick(Qt.Key_Tab)
                verify(input.activeFocus)
                const close = findChild(win.header, "closeSearch")
                if (win.mode !== 1)
                    verify(close.mapToItem(null, close.width, 0).x <= win.parts.view.toolbar.mapToItem(null, 0, 0).x)
                keyClick(Qt.Key_Tab)
                verify(close.activeFocus)
                keyClick(Qt.Key_Tab)
                verify(win.parts.list.viewSwitch.current.activeFocus)
                keyClick(Qt.Key_Backtab, Qt.ShiftModifier)
                verify(close.activeFocus)
                keyClick(Qt.Key_Backtab, Qt.ShiftModifier)
                verify(input.activeFocus)
            }
            keyClick(Qt.Key_Escape)
            verify(win.parts.list.activeFocus)
            keyClick(Qt.Key_Tab)
            verify(win.parts.list.firstControl.activeFocus)
            keyClick(Qt.Key_Tab)
            verify(win.parts.list.viewSwitch.current.activeFocus)
            keyClick(Qt.Key_Backtab, Qt.ShiftModifier)
            verify(win.parts.list.firstControl.activeFocus)
            keyClick(Qt.Key_J)
            compare(win.currentArticleId, App.articles.articleIdAt(1))
        } finally {
            App.settings.listWidth = listWidth
            App.settings.reduceMotion = motion
            TestSeed.setTheme(original, 12)
            macPreview = false
        }
    }

    function test_macSavedActions() {
        const motion = App.settings.reduceMotion
        const saved = TestSeed.saveLink("https://saved.example/toolbar", "Toolbar")
        try {
            macPreview = true
            App.settings.reduceMotion = true
            const win = makeWin(1280, true)
            activate(win)
            const plain = App.articles.articleIdAt(1)
            win.showArticle(plain)
            const tags = findChild(win.header, "tagsButton")
            const highlight = findChild(win.header, "highlightButton")
            verify(tags && highlight && !tags.visible && !highlight.visible)
            verify(highlight.label.includes("⇧H"))
            win.showArticle(saved)
            readers.waitForDocument(win.parts.view)
            const toolbar = win.parts.view.toolbar
            win.focusPane(3)
            keyClick(Qt.Key_Backtab, Qt.ShiftModifier)
            for (const icon of [Icons.reader, Icons.bionic, Icons.starOutline, Icons.check, Icons.bookmark,
                                Icons.tag, Icons.highlight, Icons.link, Icons.external]) {
                compare(win.activeFocusItem.iconSource, icon)
                keyClick(Qt.Key_Right)
            }
            keyClick(Qt.Key_Tab)
            verify(win.parts.view.activeFocus, "Tab reaches the article after its commands")
            for (const [width, inset] of [[1280, 0], [700, 44], [1100, 0], [1099, 0], [700, 0], [699, 0],
                                          [480, 0], [480, 44]]) {
                resizeMacHeader(win, width, inset)
                win.ensureFocusVisible(3)
                tryVerify(() => tags.visible && highlight.visible && toolbar.parent === win.parts.view.toolbarHost)
                // Row widths can still be pending after the window presents a frame.
                verify(waitForPolish(win))
                const toggle = findChild(win.header, "toggleSidebar")
                verify(toggle.mapToItem(null, 0, 0).x >= win.header.SafeArea.margins.left)
                const refresh = findChild(win.header, "refreshAll")
                let right = refresh.mapToItem(null, refresh.width, 0).x
                let count = 0
                for (const group of toolbar.children) for (const button of group.children) {
                    if (!button.label || !button.visible) continue
                    const rect = button.mapToItem(null, 0, 0, button.width, button.height)
                    verify(rect.width >= 28 && rect.height >= 28 && rect.x >= right
                           && rect.x + rect.width <= win.width - win.header.SafeArea.margins.right,
                           button.label + " at " + rect + ", previous right " + right + ", window " + win.width)
                    const top = win.header.SafeArea.margins.top
                    verify(rect.y >= 0 && rect.y + rect.height <= win.header.height)
                    if (rect.y < top) verify(top <= 36 && rect.x >= 88)
                    right = rect.x + rect.width
                    ++count
                }
                compare(count, 9)
                if (width === 700 && inset === 44) {
                    const star = findItem(toolbar, c => c.iconSource === Icons.starOutline)
                    mouseClick(star)
                    verify(star.active && App.articleDetails(saved).isStarred)
                    keyClick(Qt.Key_S)
                    verify(!star.active && !App.articleDetails(saved).isStarred)
                }
            }
            const input = findChild(win.contentItem, "tagInput")
            const dialog = findChild(win.contentItem, "highlightsDialog")
            for (const keyboard of [false, true]) {
                if (keyboard) keyClick(Qt.Key_G)
                else mouseClick(tags)
                tryVerify(() => input.inputFocused)
                keyClick(Qt.Key_Escape)
                tryVerify(() => win.parts.view.activeFocus)
                if (keyboard) keyClick(Qt.Key_H, Qt.ShiftModifier)
                else mouseClick(highlight)
                tryVerify(() => dialog.open)
                keyClick(Qt.Key_Escape)
                tryVerify(() => win.parts.view.activeFocus)
            }
            win.showArticle(plain)
            verify(!tags.visible && !highlight.visible)
            tags.Accessible.pressAction()
            verify(!win.modal)
            win.currentArticleId = 0
        } finally {
            TestSeed.clearReadLater()
            App.settings.reduceMotion = motion
            macPreview = false
        }
    }

    function test_macReadingSurfaces_data() {
        return [{tag: "reduced", reduced: true}, {tag: "animated", reduced: false}]
    }
    function test_macReadingSurfaces(data) {
        const motion = App.settings.reduceMotion
        const original = Theme.dark
        try {
            macPreview = true
            App.settings.reduceMotion = data.reduced
            const win = makeWin(1280, true)
            win.height = 800
            activate(win)
            const rows = win.parts.list.children.find(c => c.model === App.articles)
            const title = findChild(win.header, "viewTitle")
            for (const dark of [false, true]) {
                verify(TestSeed.setTheme(dark, 12))
                compare(win.font.family, Theme.systemFontFamily)
                keyClick(Qt.Key_J)
                const row = rows.currentItem
                verify(row.focused && row.solid)
                App.setRead(row.model.articleId, false)
                tryCompare(row, "readness", 0)
                compare(row.height, 98)
                compare(Math.floor(rows.height / row.height), 7)
                compare(findChild(row, "storyTitle").font.pixelSize, 15)
                // The selection and its white text need to change in the same frame.
                compare(row.surface, Style.desktop.storySelection)
                verify(1.05 / (Style.luminance(row.surface) + 0.05) >= 4.5)
                for (const name of ["storySource", "storyTitle", "storySummary", "storyTime"])
                    verify(Qt.colorEqual(findChild(row, name).color, "white"))
                // Reading it fades the text on the selection too, still readable.
                App.setRead(row.model.articleId, true)
                tryCompare(row, "readness", 1)
                for (const name of ["storySource", "storyTitle", "storySummary", "storyTime"]) {
                    const ink = findChild(row, name).color
                    verify(!Qt.colorEqual(ink, "white") && Style.contrast(ink, row.surface) >= 4.5, name)
                }
                verify(title.font.pixelSize > findChild(row, "storyTitle").font.pixelSize)
                keyClick(Qt.Key_Left)
                verify(row.selected && !row.solid)
                verify(!Qt.colorEqual(row.surface, Style.desktop.storySelection))
                keyClick(Qt.Key_Right)
                verify(row.solid)
                compare(row.surface, Style.desktop.storySelection)
            }
        } finally {
            TestSeed.setTheme(original, 12)
            App.settings.reduceMotion = motion
            macPreview = false
        }
    }

    function test_navigationControls_data() {
        const cases = []
        for (const w of [480, 699, 700, 1099, 1100, 1280]) {
            cases.push({tag: String(w), w})
            cases.push({tag: w + " large text", w, large: true})
        }
        return cases
    }
    function test_navigationControls(data) {
        const motion = App.settings.reduceMotion
        const retention = App.settings.retentionDays
        try {
            App.settings.reduceMotion = true
            App.settings.retentionDays = 0              // Refresh must keep the fixed seed's old, read article
            if (data.large) {
                verify(TestSeed.setTheme(false, 20))
                App.settings.sidebarWidth = Style.sidebarMin
                App.settings.listWidth = Style.listMin
            }
            const win = makeWin(data.w, true)
            win.height = 400
            activate(win)
            const p = win.parts
            const checkPane = (pane, index) => {
                compare(win.focusedPane, index)
                verify(focusVisible(win))
                tryVerify(() => pane.x >= 0 && pane.width > 0 && pane.x + pane.width <= win.width)
            }
            const click = (parent, name) => {
                const button = findChild(parent, name)
                verify(button && button.enabled && button.visible, name)
                const rect = button.mapToItem(null, 0, 0, button.width, button.height)
                verify(rect.x >= 0 && rect.x + rect.width <= win.width && rect.y >= 0 && rect.y + rect.height <= win.height)
                verify(rect.width >= 24 && rect.height >= 24 && button.Accessible.name.length > 0)
                mouseClick(button)
            }
            keyClick(Qt.Key_Left)
            checkPane(p.sidebar, 1)
            const brand = findItem(p.sidebar, c => c.text === (Style.desktop.macOS ? "Add Feed" : Style.desktop.windows ? "Library" : "Rill"))
            verify(brand && brand.visible && !brand.truncated && brand.paintedWidth <= brand.width)
            keyClick(Qt.Key_Left)
            checkPane(p.accounts, 0)
            keyClick(Qt.Key_Right)
            checkPane(p.sidebar, 1)
            verify(!win.accountsVisible)
            click(p.sidebar, "addSubscription")
            verify(win.modal)
            keyClick(Qt.Key_Escape)
            tryVerify(() => !win.modal && p.sidebar.activeFocus)
            click(p.sidebar, "openSettings")
            verify(p.settings.open)
            keyClick(Qt.Key_Escape)
            tryVerify(() => !win.modal && findChild(p.sidebar, "openSettings").activeFocus)
            refreshSpy.clear()
            click(p.sidebar, "refreshAll")
            tryCompare(refreshSpy, "count", 2)         // start and finish a single refresh
            keyClick(Qt.Key_J)
            checkPane(p.sidebar, 1)
            compare(App.viewKind, 6)                       // Today
            keyClick(Qt.Key_K)
            compare(App.viewKind, 3)
            keyClick(win.mode === 3 ? Qt.Key_Right : Qt.Key_Return)
            checkPane(p.list, 2)

            const title = findChild(p.list, "viewTitle")
            tryCompare(title, "text", "All Articles")
            if (data.large && win.mode > 1) compare(p.list.width, Style.listMin)
            const bar = p.list.viewSwitch
            tryVerify(() => bar.all.x >= bar.unread.x + bar.unread.width)
            verify(bar.starred.mapToItem(p.list, 0, 0).x >= 0)
            verify(bar.all.mapToItem(p.list, bar.all.width, 0).x <= p.list.width)
            click(p.list, "openSearch")
            verify(win.typing)
            p.list.searchText = "alp"
            compare(App.articles.count, 3)
            keyClick(Qt.Key_E, Qt.ControlModifier)
            compare(App.articles.count, 0)
            click(p.list, "exactSearch")
            compare(App.articles.count, 3)
            mouseClick(p.list.viewSwitch.unread)
            compare(App.viewMode, 1)
            compare(App.articles.count, 2)
            compare(App.articles.searchQuery, "alp")
            click(p.list, "closeSearch")
            checkPane(p.list, 2)
            verify(!win.typing && !p.list.searchOpen)
            tryCompare(title, "text", "All Unread")
            for (const [key, mode] of [[Qt.Key_1, 2], [Qt.Key_2, 1], [Qt.Key_3, 0]]) {
                keyClick(key, Qt.ControlModifier)
                compare(App.viewMode, mode)
                checkPane(p.list, 2)
            }
            keyClick(Qt.Key_Down)
            compare(win.currentArticleId, App.articles.articleIdAt(0))
            checkPane(win.mode === 1 ? p.view : p.list, win.mode === 1 ? 3 : 2)
            keyClick(Qt.Key_F, Qt.ControlModifier)
            checkPane(p.list, 2)
            verify(win.typing)
            keyClick(Qt.Key_Escape)
            verify(p.list.activeFocus)
        } finally {
            App.settings.reduceMotion = motion
            App.settings.retentionDays = retention
            App.articles.exactSearch = false
            App.articles.searchQuery = ""
            if (data.large) TestSeed.setTheme(true, 12)
        }
    }

    function test_macDragSplitters() {
        try {
            macPreview = true
            checkDragSplitters(1280)
        } finally {
            macPreview = false
        }
    }

    function test_dragSplitters_data() {
        return test_navigationControls_data().filter(d => d.w >= 700 && !d.large)
    }
    function test_dragSplitters(data) { checkDragSplitters(data.w) }
    function checkDragSplitters(width) {
        const win = makeWin(width, true)
        activate(win)
        const p = win.parts
        function drag(pane, dx, inset = 0) {
            const x = pane.x + pane.width - inset
            mousePress(win.contentItem, x, 210)
            mouseMove(win.contentItem, x + Math.sign(dx) * 18, 210)
            mouseMove(win.contentItem, x + dx, 210)
            mouseRelease(win.contentItem, x + dx, 210)
        }
        tryCompare(p.list, "width", p.panes.listW)
        const before = p.list.width
        drag(p.list, -32)
        tryCompare(App.settings, "listWidth", before - 32)
        tryCompare(p.list, "width", App.settings.listWidth)
        const unread = App.unreadCountInView(3, 0)
        drag(p.list, 80, 2)                        // within both the grab area and the story
        tryCompare(p.list, "width", Math.min(p.panes.listMaxW, before + 48))
        compare(App.unreadCountInView(3, 0), unread)
        compare(win.currentArticleId, 0)
        verify(p.view.width >= Style.articleMin)
        if (win.mode === 3) {
            keyClick(Qt.Key_Left)
            keyClick(Qt.Key_Left)
            tryCompare(p.accounts, "width", App.settings.accountsWidth)
            drag(p.accounts, -32)
            tryVerify(() => App.settings.accountsWidth < 180)
            compare(win.focusedPane, 0)
            keyClick(Qt.Key_Right)
            tryCompare(p.sidebar, "x", 0)
            compare(win.focusedPane, 1)
            drag(p.sidebar, -99)
            tryCompare(p.sidebar, "width", 0)
            verify(win.sidebarCollapsed)
            compare(win.focusedPane, 2)
            verify(p.list.activeFocus)
            keyClick(Qt.Key_J)
            compare(win.currentArticleId, App.articles.articleIdAt(0))
            keyClick(Qt.Key_Backslash, Qt.ControlModifier)
            tryCompare(p.sidebar, "width", Style.sidebarMin)
            compare(win.focusedPane, 1)
        }
        verify(focusVisible(win))
    }

    // rill open (RILL-48): the window shows the article in its feed, selected, read and in focus, in every view
    // mode and inside a collapsed folder, and the next key moves on from it.
    SignalSpy { id: raiseSpy; target: App; signalName: "raiseRequested" }
    function folderRows() {
        const rows = []
        for (let row = 0; row < App.sidebar.rowCount(); ++row)
            if (App.sidebar.data(App.sidebar.index(row, 0), Qt.UserRole + 1) === "folder")
                rows.push(App.sidebar.data(App.sidebar.index(row, 0), Qt.UserRole + 5))
        return rows
    }
    // Also from a notification: an article that opens out of sight would only be marked read.
    function test_openArticleBringsAMinimizedWindowBack() {
        const win = makeWin(1400, true)
        activate(win)
        win.showMinimized()
        compare(win.visibility, Window.Minimized)
        if (Qt.platform.os === "osx") wait(1000)            // AppKit drops a request while it is on its way into the Dock
        verify(TestSeed.openArticle(App.articles.articleIdAt(0)))
        tryCompare(win, "visibility", Window.Windowed)
        tryCompare(win, "active", true)
    }
    function test_openArticleFromCommandLine_data() {
        return [{ tag: "all", mode: 0, after: 0 }, { tag: "unread", mode: 1, after: 1 },
                { tag: "starred, unstarred article", mode: 2, after: 1 }]
    }
    function test_openArticleFromCommandLine(data) {
        const win = makeWin(1400, true)
        activate(win)
        const collapsed = folderRows().filter(id => !App.sidebar.isCollapsed(id))
        try {
            for (const id of collapsed) App.sidebar.toggleFolder(id)
            // An unread, unstarred article whose feed a collapsed folder hides ("Alpha two").
            let target = 0
            for (let row = App.articles.count - 1; row > 0 && !target; --row) {
                const d = App.articleDetails(App.articles.articleIdAt(row))
                if (!d.isRead && !d.isStarred && App.sidebar.hiddenParentRow(5, d.feedId) >= 0) target = App.articles.articleIdAt(row)
            }
            verify(target > 0)
            const feed = App.articleDetails(target).feedId
            App.viewMode = data.mode
            win.focusPane(1)
            win.parts.settings.show()
            raiseSpy.clear()
            verify(!TestSeed.openArticle(987654))                     // unknown: nothing changes
            verify(win.parts.settings.open)
            compare(raiseSpy.count, 0)

            verify(TestSeed.openArticle(target))
            compare(raiseSpy.count, 1)
            compare(App.viewMode, data.after)                         // Starred would not list an unstarred article
            compare(App.viewKind, 5)
            compare(App.viewId, feed)
            compare(App.sidebar.hiddenParentRow(5, feed), -1)          // its folder is open
            verify(!win.parts.settings.open)
            compare(win.currentArticleId, target)
            compare(win.parts.list.currentArticleId, target)
            const row = App.articles.rowForArticle(target)
            verify(row >= 0)                                           // still listed, read, as when chosen in the list
            tryCompare(win.parts.list, "currentIndex", row)
            compare(win.focusedPane, 2)
            verify(App.articleDetails(target).isRead)
            if (row + 1 < App.articles.count) {
                const next = App.articles.articleIdAt(row + 1)
                keyClick(Qt.Key_J)
                compare(win.currentArticleId, next)
            }
        } finally {
            for (const id of collapsed) if (App.sidebar.isCollapsed(id)) App.sidebar.toggleFolder(id)
        }
    }
    function test_hideRuleFromSettings() {
        try {
            const win = makeWin(1400, true)
            activate(win)
            win.parts.settings.show()
            findItem(win.parts.settings, c => c.glyph === "Rules").Accessible.pressAction()
            const add = findItem(win.parts.settings, c => c.label === "Add rule…", "children")
            add.forceActiveFocus()
            tryCompare(add, "activeFocus", true)                      // the window's focus arrives asynchronously
            keyClick(Qt.Key_Return)
            const editor = findItem(win.contentItem, c => c.objectName === "ruleEditor", "children")
            verify(editor)
            tryVerify(() => editor.open)
            verify(win.modal)
            keyClick("b"); keyClick("e"); keyClick("t"); keyClick("a")
            keyClick("a")                                             // no global shortcut fires while typing a rule
            compare(App.articles.count, 5)
            keyClick(Qt.Key_Backspace)
            keyClick(Qt.Key_Return)
            tryVerify(() => !editor.open)
            compare(App.articles.count, 3)
            verify(win.parts.settings.open)
            tryCompare(add, "activeFocus", true)                      // back where the rule was added
            win.parts.settings.close()
        } finally {
            TestSeed.clearHideRules()
        }
    }
    function test_websiteFocusFromSidebar() {
        const win = makeWin(1400, true)
        activate(win)
        const first = App.articles.articleIdAt(0)
        const feed = App.articleDetails(first).feedId
        App.openFeedMenuAction(feed, "reading:website")
        try {
            keyClick(Qt.Key_Left)
            compare(win.focusedPane, 1)
            tryCompare(win.parts.list, "x", 241)
            mouseClick(win.contentItem, 300, rowCenter(win, 0))
            compare(win.currentArticleId, first)
            verify(win.browserOpen)
            compare(win.focusedPane, 3)
            lineSpy.clear(); lineSpy.target = win.parts.view
            keyClick(Qt.Key_Down)
            compare(lineSpy.count, 1)
            compare(win.currentArticleId, first)
            keyClick(Qt.Key_J)
            compare(win.currentArticleId, App.articles.articleIdAt(1))
            verify(focusVisible(win))
        } finally {
            App.openFeedMenuAction(feed, "reading:feed")
        }
    }

    // A page that closed itself hands focus back to the list it took it from, so the next keys
    // walk the list again and Right can reopen it. Stack mode keeps reading in the article pane.
    function test_websiteCloseReturnsFocus_data() {
        return [{tag: "stack", width: 480, back: 3}, {tag: "overlay", width: 900, back: 2}, {tag: "three", width: 1400, back: 2}]
    }
    function test_websiteCloseReturnsFocus(data) {
        const win = makeWin(data.width, true)
        activate(win)
        const list = win.parts.list
        const site = App.articleDetails(App.articles.articleIdAt(4)).feedId
        verify(site !== App.articleDetails(App.articles.articleIdAt(0)).feedId)
        App.openFeedMenuAction(site, "reading:website")
        try {
            win.focusPane(2)
            list.activate(4)
            verify(win.browserOpen)
            compare(win.focusedPane, 3)
            list.activate(0)
            verify(!win.browserOpen)
            compare(win.focusedPane, data.back)
            verify(focusVisible(win))
            if (data.back === 2) {
                keyClick(Qt.Key_Right)
                verify(win.browserOpen)
                compare(win.focusedPane, 3)
                keyClick(Qt.Key_Escape)
                verify(!win.browserOpen)
                compare(win.focusedPane, 2)
            }
            // T reads the same story in place: focus stays on it and Down scrolls, not selects.
            list.activate(4)
            verify(win.browserOpen)
            const shown = win.currentArticleId
            keyClick(Qt.Key_T)
            verify(!win.browserOpen)
            compare(win.focusedPane, 3)
            keyClick(Qt.Key_Down)
            compare(win.currentArticleId, shown)
        } finally {
            App.openFeedMenuAction(site, "reading:feed")
        }
    }

    function test_readingModes_data() {
        const rows = []
        for (const width of [480, 900, 1400])
            for (const theme of test_mixedConfirmation_data())
                rows.push({tag: width + "-" + theme.tag, width, dark: theme.dark, size: theme.size})
        return rows
    }
    function test_readingModes(data) {
        const win = makeWin(data.width, true)
        activate(win)
        const view = win.parts.view
        const feed = App.articles.articleIdAt(0)
        const website = App.articles.articleIdAt(4)
        const siteFeed = App.articleDetails(website).feedId
        verify(siteFeed !== App.articleDetails(feed).feedId)
        const reader = TestSeed.addArticle("Delayed", "<p>Original</p>", "http://127.0.0.1/held/mode")
        bulkFeed = App.articleDetails(reader).feedId
        App.openFeedMenuAction(bulkFeed, "reading:reader")
        App.openFeedMenuAction(siteFeed, "reading:website")
        try {
            verify(TestSeed.setTheme(data.dark, data.size))
            win.showArticle(reader)
            verify(view.readerLoading)
            win.showArticle(website)
            verify(win.browserOpen)
            verify(TestSeed.releaseReader(true, "<p>Cached</p>"))
            verify(win.browserOpen && !view.readerView)
            compare(view.info.id, website)
            keyClick(Qt.Key_Escape)
            verify(!win.browserOpen && focusVisible(win))
            compare(App.feedDetails(siteFeed).readingMode, "website")
            win.showArticle(reader)
            verify(view.readerView && !view.readerLoading)
            compare(view.displayedContent.body, "<p>Cached</p>")
            keyClick(Qt.Key_T)
            verify(!view.readerView)
            compare(App.feedDetails(bulkFeed).readingMode, "reader")
            win.showArticle(website)
            verify(win.browserOpen)
            win.showArticle(feed)
            verify(!win.browserOpen && !view.readerView && focusVisible(win))
            compare(view.info.id, feed)
        } finally {
            TestSeed.setTheme(true, 12)
            App.openFeedMenuAction(siteFeed, "reading:feed")
            TestSeed.releaseReader(false, "")
        }
    }

    function test_nextAfterRetry_data() {
        return [{tag: "Return", key: Qt.Key_Return}, {tag: "Enter", key: Qt.Key_Enter},
                {tag: "Space", key: Qt.Key_Space}]
    }
    function test_nextAfterRetry(data) {
        App.viewMode = 1
        const win = makeWin(1400, true)
        activate(win)
        const list = win.parts.list
        list.focusSearch()
        list.searchText = "alphx"
        compare(App.articles.count, 2)
        list.activate(0)
        const selected = win.currentArticleId
        const next = App.articles.articleIdAt(1)
        try {
            verify(TestSeed.setVocabularyUnavailable(true))
            App.articles.reload()
            const retry = findChild(list, "retryRefresh")
            verify(retry.visible)
            keyClick(Qt.Key_Tab)
            verify(findChild(list, "closeSearch").activeFocus)
            keyClick(Qt.Key_Tab)
            verify(retry.activeFocus)
            keyClick(Qt.Key_Tab)
            verify(list.viewSwitch.current.activeFocus)
            keyClick(Qt.Key_Backtab, Qt.ShiftModifier)
            tryVerify(() => retry.activeFocus)
            verify(TestSeed.setVocabularyUnavailable(false))
            keyClick(data.key)
            verify(!App.articles.loadFailed)
            verify(list.activeFocus)
            compare(win.currentArticleId, selected)
            keyClick(Qt.Key_J)
            tryCompare(win, "currentArticleId", next)
            compare(win.parts.view.info.title, "Alpha two")
            verify(App.articleDetails(next).isRead)
        } finally {
            TestSeed.setVocabularyUnavailable(false)
        }
    }

    function test_nextAfterClearingLastLiteral() {
        bulkFeed = TestSeed.addCorrectionFeed()
        App.viewMode = 1
        App.selectView(5, bulkFeed)
        const win = makeWin(1400, true)
        activate(win)
        const list = win.parts.list
        list.focusSearch()
        list.searchText = "agentc"
        tryCompare(App.articles, "count", 1)
        list.activate(0)
        compare(win.parts.view.info.title, "Agentc")
        list.forceActiveFocus()
        keyClick(Qt.Key_C)
        tryVerify(() => App.articles.count >= 200)
        keyClick(Qt.Key_J)
        tryVerify(() => win.parts.view.info.title === "Agentic 500")
        verify(App.articles.isReadAt(0))
        verify(!App.articles.isReadAt(1))
    }

    function test_largeSearchHit_data() {
        return [{tag: "aboveInt", key: 2147483648}, {tag: "aboveSafeInteger", key: "9007199254740993"}]
    }
    function test_largeSearchHit(data) {
        const id = data.key
        const win = makeWin(1400, false)
        const pane = win.parts.list
        bulkFeed = TestSeed.addFeedWithUnread(1)
        verify(TestSeed.seedLargeArticleId(bulkFeed, String(id)))
        App.selectView(5, bulkFeed)
        pane.focusSearch()
        pane.searchText = "agentc"
        tryCompare(App.articles, "count", 1)
        pane.activate(0)
        compare(pane.currentArticleId, id)
        compare(win.currentArticleId, id)
        compare(win.parts.view.articleId, id)
        compare(win.parts.view.info.title, "Agentic")
        const rows = pane.children.find(c => c.model === App.articles)
        tryVerify(() => rows.currentItem && rows.currentItem.selected)
        compare(rows.currentItem.model.articleId, id)
        verify(App.articleContent(id, false).body.includes("Bulk 0"))
        compare(App.articles.rowForArticle(id), 0)
        compare(App.articleDetails(id).id, id)
        compare(App.articleDetails(id).title, "Agentic")
        verify(App.articles.isReadAt(0))
        pane.toggleRead()
        verify(!App.articles.isReadAt(0))
        pane.toggleStar()
        verify(App.articleDetails(id).isStarred)
    }

    function test_loadOnceTakesPrecedenceOverListShortcuts() {
        try {
            App.settings.remoteImages = false
            const win = makeWin(1400, true)
            activate(win)
            win.showArticle(App.articles.articleIdAt(0))
            const once = findChild(win.parts.view, "loadImagesOnce")
            tryVerify(() => once.visible && once.enabled)
            once.forceActiveFocus()
            tryCompare(once, "activeFocus", true)
            keyClick(Qt.Key_Return)
            verify(win.parts.view.imagesOnce)
            const id = win.currentArticleId
            lineSpy.clear(); lineSpy.target = win.parts.view
            keyClick(Qt.Key_Down)
            compare(lineSpy.count, 1)
            compare(win.currentArticleId, id)
        } finally {
            App.settings.remoteImages = true
        }
    }
    function test_repeatAndReopenKeepImagesBlocked() {
        const id = TestSeed.addArticle("Reopen", '<img src="/images/reopen">' + "<p>text</p>".repeat(100), TestSeed.servePage("Story"))
        bulkFeed = App.articleDetails(id).feedId
        const start = TestSeed.imageRequests().length
        try {
            const win = makeWin(1400, true)
            activate(win)
            win.showArticle(id)
            tryVerify(() => TestSeed.imageRequests().length === start + 1)
            const view = win.parts.view
            const initial = view.renderGeneration
            win.parts.settings.show()
            findItem(win.parts.settings, c => c.glyph === "Images & storage").Accessible.pressAction()
            const toggle = findChild(win.parts.settings, "remoteImages")
            toggle.forceActiveFocus()
            tryCompare(toggle, "activeFocus", true)
            keyClick(Qt.Key_Return)
            verify(!App.settings.remoteImages)
            verify(TestSeed.repeatKey(Qt.Key_Return))
            verify(!App.settings.remoteImages)
            verify(TestSeed.repeatKey(Qt.Key_Enter))
            verify(!App.settings.remoteImages)
            win.parts.settings.close()
            tryVerify(() => !win.parts.settings.visible)
            // Closing Settings can beat the position capture and blocked render.
            // The grant is disabled until the article can accept another action.
            readers.waitForDocument(view)
            compare(view.articleId, id)
            verify(view.renderGeneration > initial)
            const blocked = view.shownDocument
            compare(blocked, String(view.renderGeneration))
            const once = findChild(view, "loadImagesOnce")
            verify(once.visible && once.enabled && !view.imagesOnce)
            compare(TestSeed.imageRequests().length, start + 1)
            mouseClick(once)
            tryVerify(() => TestSeed.imageRequests().length === start + 2)
            readers.waitForDocument(view)
            verify(view.imagesOnce && view.shownDocument !== blocked)
            verify(!App.settings.remoteImages)
            win.close()
            const reopened = makeWin(1400, true)
            reopened.showArticle(id)
            readers.waitForDocument(reopened.parts.view)
            compare(reopened.parts.view.articleId, id)
            verify(!reopened.parts.view.imagesOnce)
            const web = findItem(reopened.parts.view, c => typeof c.loadHtml === "function", "children")
            tryVerify(() => web.contentsSize.height > 1000 && !web.loading)
            verify(findChild(reopened.parts.view, "loadImagesOnce").visible)
            compare(TestSeed.imageRequests().length, start + 2)
            reopened.currentArticleId = 0
            win.currentArticleId = 0
        } finally {
            App.settings.remoteImages = true
        }
    }
    function test_readerResumesMeasurementAfterHiddenResize() {
        const win = makeWin(1400, true)
        activate(win)
        const view = win.parts.view
        const web = view.scrollTarget()
        const article = App.articles.articleIdAt(0)
        win.showArticle(article)
        readers.waitForDocument(view)
        const doc = view.shownDocument
        tryVerify(() => view.column && view.column.left > 24)
        win.hide()
        const before = view.column
        win.width = 1140
        // A final script in the same world must drain a retiring reader,
        // even while its pane width is changing.
        view.measureColumn()
        web.runJavaScript("document.title = 'hidden:' + window.rillSettled", WebEngineScript.ApplicationWorld)
        tryCompare(web, "title", "hidden:" + doc)
        verify(view.column === before)
        win.show()
        tryVerify(() => view.column.left < before.left && Math.abs(view.column.width + 48 - web.width) <= 1)
        compare(view.shownDocument, doc)
        compare(view.articleId, article)
    }
    function test_closeChecksEveryReaderAfterStaleDocument() {
        const first = makeWin(1400, true)
        first.showArticle(App.articles.articleIdAt(0))
        readers.waitForDocument(first.parts.view)
        first.parts.view.shownDocument = "stale"
        const second = makeWin(1400, true)
        second.showArticle(App.articles.articleIdAt(1))
        let document = "", title = ""
        second.closing.connect(() => {
            document = second.parts.view.shownDocument
            title = second.parts.view.scrollTarget().title
        })
        let failure = ""
        try {
            readers.closeAll()
        } catch (error) {
            failure = error.message
        }
        verify(failure.includes("stale"))
        verify(document !== "")
        compare(title, "rill-test:" + document)
        compare(readers.windows.length, 0)
        verify(!first.visible && !second.visible)
    }
    function test_closeWaitsForClearedReader() {
        const win = makeWin(1400, true)
        const view = win.parts.view
        win.showArticle(App.articles.articleIdAt(0))
        readers.waitForDocument(view)
        win.currentArticleId = 0
        readers.closeAll()
        const web = view.scrollTarget()
        verify(!web.loading)
        compare(web.title, "rill-test:")
    }
    function test_closeDoesNotRestartArticleAfterSettingsReset() {
        const original = App.settings.remoteImages
        const win = makeWin(1280, true)
        const view = win.parts.view
        try {
            App.settings.remoteImages = false
            win.showArticle(App.articles.articleIdAt(0))
            readers.waitForDocument(view)
            verify(view.displayedContent)
            readers.closeAll()
            const generation = view.renderGeneration
            verify(!view.displayedContent)
            App.settings.remoteImages = true
            verify(!view.transitioning)
            compare(view.renderGeneration, generation)
        } finally {
            win.currentArticleId = 0
            App.settings.remoteImages = original
        }
    }
    function test_heldSpaceCannotStarTheNextStory() {
        const win = makeWin(1280, true)
        activate(win)
        win.showArticle(App.articles.articleIdAt(0))
        const star = findItem(win.parts.view.toolbar, c => c.label === "Star (S)")
        star.forceActiveFocus()
        tryVerify(() => star.activeFocus)
        keyPress(Qt.Key_Space)
        const next = App.articles.articleIdAt(1)
        win.showArticle(next)
        keyRelease(Qt.Key_Space)
        verify(!App.articleDetails(next).isStarred)
        keyClick(Qt.Key_Space)
        verify(App.articleDetails(next).isStarred)
        verify(star.Accessible.checked)
        star.Accessible.toggleAction()
        verify(!App.articleDetails(next).isStarred && !star.Accessible.checked)
    }

    function test_heldSpaceCancelledByWebsiteFallback() {
        const win = makeWin(1280, true)
        activate(win)
        const view = win.parts.view
        const first = App.articles.articleIdAt(0), next = App.articles.articleIdAt(1)
        const site = App.articleDetails(first).feedId
        App.openFeedMenuAction(site, "reading:website")
        try {
            win.focusPane(2)
            win.parts.list.activate(0)
            verify(view.automaticWebsite && win.focusedPane === 3)
            const star = findItem(view.toolbar, c => c.label === "Star (S)")
            star.forceActiveFocus()
            tryVerify(() => star.activeFocus)
            keyPress(Qt.Key_Space)
            view.closeBrowser() // the first load failed, returning focus to the list
            readers.waitForDocument(view)
            verify(win.parts.list.activeFocus && !App.articleDetails(next).isRead)
            const web = view.scrollTarget()
            TestSeed.repeatSpace()
            TestSeed.repeatSpace()
            keyRelease(Qt.Key_Space)
            web.runJavaScript("document.title = 'after repeat'", WebEngineScript.ApplicationWorld)
            tryVerify(() => web.title === "after repeat" || win.currentArticleId !== first)
            compare(web.scrollPosition.y, 0)
            compare(win.currentArticleId, first)
            verify(!App.articleDetails(first).isStarred && !App.articleDetails(next).isRead)
            keyClick(Qt.Key_Space)
            tryCompare(win, "currentArticleId", next)
            verify(App.articleDetails(next).isRead)
        } finally {
            App.openFeedMenuAction(site, "reading:feed")
        }
    }

    function test_heldSpaceCancelledBySearch() {
        const win = makeWin(1280, true)
        activate(win)
        const id = App.articles.articleIdAt(0)
        win.showArticle(id)
        const star = findItem(win.parts.view.toolbar, c => c.label === "Star (S)")
        star.forceActiveFocus()
        tryVerify(() => star.activeFocus)
        keyPress(Qt.Key_Space)
        keyClick(Qt.Key_F, Qt.ControlModifier)
        tryVerify(() => win.typing)
        TestSeed.repeatSpace()
        keyRelease(Qt.Key_Space)
        compare(win.parts.list.searchText, "")
        verify(!App.articleDetails(id).isStarred)
        keyPress(Qt.Key_Space)
        TestSeed.repeatSpace()
        keyRelease(Qt.Key_Space)
        compare(win.parts.list.searchText, "  ")
        keyClick(Qt.Key_Escape)
    }

    function test_heldSpaceSurvivesReaderCompletion() {
        const win = makeWin(1280, true)
        activate(win)
        const view = win.parts.view
        const id = TestSeed.addArticle("Delayed", "<p>Original</p>", "http://127.0.0.1/held/star")
        bulkFeed = App.articleDetails(id).feedId
        App.openFeedMenuAction(bulkFeed, "reading:reader")
        try {
            win.showArticle(id)
            readers.waitForDocument(view)
            verify(view.readerLoading)
            const star = findItem(view.toolbar, c => c.label === "Star (S)")
            star.forceActiveFocus()
            tryVerify(() => star.activeFocus)
            keyPress(Qt.Key_Space)
            verify(TestSeed.releaseReader(true, "<p>Extracted</p>"))
            readers.waitForDocument(view)
            verify(view.readerView && star.activeFocus)
            keyRelease(Qt.Key_Space)
            verify(App.articleDetails(id).isStarred)
            keyPress(Qt.Key_Space)
            win.showArticle(App.articles.articleIdAt(0))
            win.showArticle(id)
            keyRelease(Qt.Key_Space)
            verify(App.articleDetails(id).isStarred)
        } finally {
            if (TestSeed.heldReaders()) TestSeed.releaseReader(false, "")
        }
    }

    function test_heldSpaceOpeningTagsLeavesInputEmpty() {
        const win = makeWin(1280, true)
        activate(win)
        const id = TestSeed.saveLink("https://saved.example/space", "Held Space")
        try {
            win.showArticle(id)
            const tags = findChild(win.parts.view, "tagsButton")
            const input = findChild(win.contentItem, "tagInput")
            tags.forceActiveFocus()
            tryVerify(() => tags.activeFocus)
            compare(win.focusedPane, 3)
            keyPress(Qt.Key_Space)
            TestSeed.repeatSpace()
            TestSeed.repeatSpace()
            keyRelease(Qt.Key_Space)
            tryVerify(() => input.inputFocused)
            compare(input.text, "")
            keyClick(Qt.Key_Space)
            compare(input.text, " ")
            keyClick(Qt.Key_Escape)
            // The focused action belongs to the reader. Escape restores its
            // pane, then Left must return to the list.
            tryVerify(() => !win.modal && win.parts.view.activeFocus)
            keyClick(Qt.Key_Left)
            tryVerify(() => win.parts.list.activeFocus)
        } finally {
            win.currentArticleId = 0
            TestSeed.clearReadLater()
        }
    }

    function test_heldSpaceStartingReaderDoesNotPage() {
        const win = makeWin(1280, true)
        activate(win)
        const view = win.parts.view
        const url = TestSeed.servePage("Story").replace(/\/page\d+$/, "/held/space")
        const id = TestSeed.addArticle("Delayed", "<p>text</p>".repeat(300), url)
        bulkFeed = App.articleDetails(id).feedId
        try {
            win.showArticle(id)
            readers.waitForDocument(view)
            const web = view.scrollTarget()
            tryVerify(() => web.contentsSize.height > 2000)
            const reader = findItem(view.toolbar, c => c.iconSource === Icons.reader)
            reader.forceActiveFocus()
            tryVerify(() => reader.activeFocus)
            keyPress(Qt.Key_Space)
            TestSeed.repeatSpace()
            TestSeed.repeatSpace()
            keyRelease(Qt.Key_Space)
            verify(view.readerLoading && !reader.enabled)
            compare(TestSeed.heldReaders(), 1)
            web.runJavaScript("document.title = 'after repeat'", WebEngineScript.ApplicationWorld)
            tryCompare(web, "title", "after repeat")
            compare(web.scrollPosition.y, 0)
            keyClick(Qt.Key_Space)
            tryVerify(() => web.scrollPosition.y > 0)
            compare(win.currentArticleId, id)
        } finally {
            if (TestSeed.heldReaders()) TestSeed.releaseReader(false, "")
        }
    }

    function test_heldSpaceDoesNotPagePastImages() {
        try {
            App.settings.remoteImages = false
            const win = makeWin(1400, true)
            activate(win)
            const id = TestSeed.addArticle("Space", '<img src="/images/space">' + "<p>text</p>".repeat(300), TestSeed.servePage("Story"))
            bulkFeed = App.articleDetails(id).feedId
            win.showArticle(id)
            const web = findItem(win.parts.view, c => typeof c.loadHtml === "function", "children")
            tryVerify(() => web.contentsSize.height > 2000 && !web.loading)
            const once = findChild(win.parts.view, "loadImagesOnce")
            once.forceActiveFocus()
            tryCompare(once, "activeFocus", true)
            keyPress(Qt.Key_Space)
            wait(400)
            TestSeed.repeatSpace()
            keyRelease(Qt.Key_Space)
            tryVerify(() => win.parts.view.imagesOnce && !web.loading)
            wait(300)
            compare(web.scrollPosition.y, 0)
            keyClick(Qt.Key_Space)
            tryVerify(() => web.scrollPosition.y > 0)
        } finally {
            App.settings.remoteImages = true
        }
    }
    function test_shiftSpaceDoesNotGrantImages() {
        try {
            App.settings.remoteImages = false
            const win = makeWin(1400, true)
            activate(win)
            const id = TestSeed.addArticle("Page up", '<img src="/images/page-up">' + "<p>text</p>".repeat(300), TestSeed.servePage("Story"))
            bulkFeed = App.articleDetails(id).feedId
            const start = TestSeed.imageRequests().length
            win.showArticle(id)
            const web = findItem(win.parts.view, c => typeof c.loadHtml === "function", "children")
            tryVerify(() => web.contentsSize.height > 2000)
            web.runJavaScript("scrollTo(0, 1200)")
            tryVerify(() => web.scrollPosition.y > 1000)
            const once = findChild(win.parts.view, "loadImagesOnce")
            once.forceActiveFocus()
            tryCompare(once, "activeFocus", true)
            keyClick(Qt.Key_Space, Qt.ShiftModifier)
            verify(!win.parts.view.imagesOnce)
            tryVerify(() => web.scrollPosition.y < 1000)
            compare(TestSeed.imageRequests().length, start)
        } finally {
            App.settings.remoteImages = true
        }
    }
    function test_threePaneDefault() {
        const win = makeWin(1400)
        compare(win.mode, 3)
        compare(win.visiblePanes(), [1, 2, 3])
        compare(win.focusedPane, 2)
    }
    function test_arrowsWalkVisiblePanesAndClamp() {
        const win = makeWin(1400)
        win.moveFocus(-1); compare(win.focusedPane, 1)
        win.moveFocus(-1); compare(win.focusedPane, 0)            // the accounts pane comes in
        win.moveFocus(-1); compare(win.focusedPane, 0)            // and clamps there
        win.moveFocus(1); compare(win.focusedPane, 1)
        win.moveFocus(1); win.moveFocus(1); compare(win.focusedPane, 3)
        win.moveFocus(1); compare(win.focusedPane, 3)
    }
    function test_accountsToggleShowsFirstPane() {
        const win = makeWin(1400)
        win.toggleAccounts()
        compare(win.visiblePanes(), [0, 1, 2, 3])
        compare(win.focusedPane, 0)
        win.toggleAccounts()
        compare(win.visiblePanes(), [1, 2, 3])
    }
    // The accounts pane is hidden at start and only comes in on Left from the sidebar; Right (or
    // focusing the list or article) puts it away again.
    function test_accountsPaneOpensOnLeftFromSidebar() {
        const win = readers.create(1400, 700, false)
        verify(!win.accountsVisible)
        compare(win.visiblePanes(), [1, 2, 3])
        win.focusPane(1)
        win.moveFocus(-1)
        verify(win.accountsVisible); compare(win.focusedPane, 0)
        win.moveFocus(-1)                                       // nothing further left
        compare(win.focusedPane, 0)
        win.moveFocus(1)
        verify(!win.accountsVisible); compare(win.focusedPane, 1)
        win.moveFocus(-1); verify(win.accountsVisible)
        win.focusPane(2)
        verify(!win.accountsVisible)
        for (const w of [900, 600]) {
            const n = makeWin(w)
            n.ensureFocusVisible(1)
            n.moveFocus(-1)
            verify(n.accountsVisible); compare(n.focusedPane, 0)
            if (w === 600) compare(n.stackDepth, 0); else verify(n.overlayOpen)
            n.moveFocus(1)
            verify(!n.accountsVisible); compare(n.focusedPane, 1)
            if (w === 600) compare(n.stackDepth, 1); else verify(n.overlayOpen)
        }
    }
    function test_sidebarCollapseHidesSecondPane() {
        const win = makeWin(1400)
        win.sidebarCollapsed = true
        compare(win.visiblePanes(), [2, 3])
        compare(App.settings.sidebarCollapsed, true)
        win.sidebarCollapsed = false
    }
    function test_overlayModeSlidesSidebarInFromTheLeft() {
        const win = makeWin(900)
        compare(win.mode, 2)
        compare(win.visiblePanes(), [2, 3])
        win.moveFocus(-1)
        verify(win.overlayOpen); compare(win.focusedPane, 1)
        win.moveFocus(1)
        verify(!win.overlayOpen); compare(win.focusedPane, 2)
        win.moveFocus(-1); verify(win.overlayOpen)
        verify(win.popStack()); verify(!win.overlayOpen)
    }
    function test_stackModePushesAndPops() {
        const win = makeWin(600)
        compare(win.mode, 1)
        compare(win.visiblePanes(), [2])
        const id = App.articles.articleIdAt(0)
        verify(id > 0)
        win.showArticle(id)
        compare(win.visiblePanes(), [3]); compare(win.focusedPane, 3)
        compare(win.currentArticleId, id)
        verify(win.popStack()); compare(win.visiblePanes(), [2])
        verify(win.popStack()); compare(win.visiblePanes(), [1])
        verify(!win.popStack()); compare(win.visiblePanes(), [1])   // accounts hidden: already at the bottom of the stack
    }
    // What every frame shows of the panes. A pane that trails behind the window ends in the right place too, so
    // checking it afterwards proves nothing.
    QtObject {
        id: paneFrames
        property var win: null
        property var recorded: []
        property Connections sampler: Connections {
            target: paneFrames.win
            function onAfterAnimating() { paneFrames.recorded.push(paneFrames.shown()); paneFrames.win.update() }
        }
        function shown() {
            // A window reports a requested size before it has it. The frame has the size of its content.
            const at = {width: win.contentItem.width, mode: win.mode, depth: win.stackDepth}
            for (const pane of ["accounts", "sidebar", "list", "view"]) at[pane] = {x: win.parts[pane].x, width: win.parts[pane].width}
            return at
        }
        function start(window) { recorded = []; win = window; win.update(); next(1) }
        function next(count) { const target = recorded.length + count; tc.tryVerify(() => recorded.length >= target) }
        function stop() { win = null }
        // The article ends at the edge of the window and starts where the list ends. A stack shows one pane, all of it.
        function verifyFilled(frame, what) {
            const text = what + ": " + JSON.stringify(frame)
            tc.compare(frame.mode, Style.modeFor(frame.width), text)
            for (const pane of ["accounts", "sidebar", "list", "view"]) tc.verify(frame[pane].width >= 0, pane + ", " + text)
            if (frame.mode === 1) {
                const pane = ["accounts", "sidebar", "list", "view"][frame.depth]
                tc.compare(frame[pane].x, 0, text)
                tc.compare(frame[pane].width, frame.width, text)
                return
            }
            tc.compare(frame.view.x + frame.view.width, frame.width, text)
            tc.compare(frame.list.x + frame.list.width + 1, frame.view.x, text)
            if (frame.mode === 3) tc.compare(frame.list.x, frame.sidebar.x + frame.sidebar.width + (frame.sidebar.width > 0 ? 1 : 0), text)
        }
        // Resizes the window and checks the frames that follow, until any slide would be over.
        function resize(width) {
            const first = recorded.length
            win.width = width
            tc.wait(Style.paneSlide + 100)
            next(2)
            const there = JSON.stringify(shown()), after = recorded.slice(first).filter(at => at.width === width)
            tc.verify(after.length > 2)
            verifyFilled(shown(), "in the end")
            after.forEach((at, i) => tc.compare(JSON.stringify(at), there, "frame " + i + " after the resize"))
        }
    }
    // The panes slide when one of them hides or shows. A resize is no slide: they keep up with the window.
    function test_panesFollowTheWindowWithoutASlide_data() {
        return [{tag: "three panes", from: 1400, to: 1700}, {tag: "smaller", from: 1700, to: 1400}, {tag: "list gives way", from: 1400, to: 1100, listWidth: 480},
                {tag: "overlay", from: 800, to: 900}, {tag: "stack", from: 600, to: 500},
                {tag: "three panes to overlay", from: 1400, to: 900}, {tag: "overlay to three panes", from: 900, to: 1400},
                {tag: "three panes to stack", from: 1400, to: 480}, {tag: "stack to three panes", from: 480, to: 1400},
                {tag: "accounts to stack", from: 1400, to: 480, accounts: true}, {tag: "accounts to overlay", from: 1400, to: 900, accounts: true}]
    }
    function test_panesFollowTheWindowWithoutASlide(data) {
        verify(!Style.reduceMotion)
        if (data.listWidth) App.settings.listWidth = data.listWidth
        const win = makeWin(data.from, true)
        if (data.accounts) { win.accountsVisible = true; win.focusPane(0) }
        paneFrames.start(win)
        wait(Style.paneSlide + 100)                             // whatever moved at the start has stopped
        paneFrames.verifyFilled(paneFrames.shown(), "before")
        paneFrames.resize(data.to)
        paneFrames.stop()
    }
    // Hiding the sidebar and opening a page slide the panes. A resize meanwhile ends that slide for all of them.
    function test_resizeDuringASlideEndsIt_data() {
        return [{tag: "sidebar hides", to: 1500}, {tag: "sidebar shows", hidden: true, to: 1500}, {tag: "website opens", website: true, to: 1500},
                {tag: "sidebar hides, smaller", to: 1399}, {tag: "sidebar hides, to overlay", to: 900}, {tag: "website opens, to stack", website: true, to: 480}]
    }
    function test_resizeDuringASlideEndsIt(data) {
        const win = makeWin(1400, true)
        const view = win.parts.view
        if (data.hidden) win.sidebarCollapsed = true
        if (data.website) { win.showArticle(App.articles.articleIdAt(0)); tryVerify(() => view.articleId > 0) }
        paneFrames.start(win)
        wait(Style.paneSlide + 100)
        const before = view.x, first = paneFrames.recorded.length
        if (data.website) win.openBrowser()
        else win.sidebarCollapsed = !data.hidden
        const target = data.hidden ? before + 241 : before - 241
        tryVerify(() => view.x !== before)
        verify(Math.abs(view.x - before) < 241, "the pane slides: " + view.x)
        paneFrames.resize(data.to)
        verify(paneFrames.recorded.slice(first).some(at => at.view.x !== before && at.view.x !== target && at.width === 1400))
        // The next one slides again.
        if (win.mode === 3 && !data.website) {
            const from = view.x, next = paneFrames.recorded.length
            win.sidebarCollapsed = !win.sidebarCollapsed
            tryCompare(view, "x", before)
            verify(paneFrames.recorded.slice(next).some(at => at.view.x > Math.min(from, view.x) && at.view.x < Math.max(from, view.x)))
        }
        paneFrames.stop()
    }
    // As a dragged edge does it: many small steps, over both changes of the layout and back.
    function test_dragOfTheWindowEdge_data() {
        return [{tag: "three panes and overlay", from: 1115, to: 1085}, {tag: "overlay and stack", from: 715, to: 685}, {tag: "all", from: 1400, to: 500, step: 30}]
    }
    function test_dragOfTheWindowEdge(data) {
        const win = makeWin(data.from, true)
        paneFrames.start(win)
        wait(Style.paneSlide + 100)
        const before = JSON.stringify(paneFrames.shown())
        const drag = function(from, to) {
            for (let w = from; w !== to; w += Math.sign(to - from) * (data.step || 1)) { win.width = w; paneFrames.next(1) }
            win.width = to
            tryCompare(win.contentItem, "width", to)
            paneFrames.next(2)
        }
        const first = paneFrames.recorded.length
        drag(data.from, data.to)
        drag(data.to, data.from)
        verify(new Set(paneFrames.recorded.slice(first).map(at => at.width)).size > 20)
        paneFrames.recorded.slice(first).forEach((at, i) => paneFrames.verifyFilled(at, "frame " + i))
        compare(JSON.stringify(paneFrames.shown()), before)
        paneFrames.stop()
    }
    function test_resizeAcrossBoundaryReflows() {
        const win = makeWin(1400)
        win.width = 900; compare(win.mode, 2); compare(win.visiblePanes(), [2, 3])
        win.width = 600; compare(win.mode, 1); compare(win.visiblePanes(), [2])
        win.width = 1400; compare(win.mode, 3); compare(win.visiblePanes(), [1, 2, 3])
    }
    function test_compactFooter() {
        const win = makeWin(1280, true)
        activate(win)
        const hints = findChild(win.contentItem, "shortcutHints")
        verify(hints)
        verify(!hints.visible)
        const status = findChild(win.contentItem, "syncMessage")
        const pending = findChild(win.contentItem, "pendingChanges")
        function labels() {
            const result = []
            function visit(item) {
                if (!item.visible) return
                if (item.text) {
                    const p = item.mapToItem(hints, 0, 0)
                    verify(p.x >= 0 && p.x + item.paintedWidth <= hints.width + 1, item.text)
                    verify(p.y >= 0 && p.y + item.paintedHeight <= hints.height + 1, item.text)
                    result.push(item.text)
                }
                for (const child of item.children) visit(child)
            }
            visit(hints)
            return result
        }
        try {
            App.settings.compactList = true
            // Quick Test disables local providers. Exercise the real footer
            // with a synthetic sync and the message it leaves behind.
            // A previous sign-in test can leave a failed sync in the shared controller.
            status.failed = false
            status.refreshing = true
            compare(status.text, "Refreshing…")
            verify(status.visible && !hints.visible)
            status.refreshing = false
            status.text = ""
            tryVerify(() => hints.visible && labels().includes("Navigate"))
            verify(!labels().includes("Read") && !labels().includes("Star"))
            keyClick(Qt.Key_J)
            const normal = ["J / K", "Navigate", "Enter", "Read", "S", "Star", "M", "Toggle read",
                            "L", "Save", "/", "Search", "A", "Mark all read", "?", "Shortcuts"]
            tryCompare(win.parts.list, "activeFocus", true)
            tryVerify(() => labels().length === normal.length)
            compare(labels(), normal)
            keyClick(Qt.Key_S)
            tryVerify(() => labels().includes("Unstar"))
            keyClick(Qt.Key_S)
            tryVerify(() => labels().includes("Star"))
            const listHeight = win.parts.list.height
            keyClick(Qt.Key_Slash)
            tryVerify(() => win.typing)
            compare(labels(), [KeyMap.label("Ctrl+E"), "Exact words", "Escape", "Close search"])
            keyClick(Qt.Key_S)
            compare(App.articles.searchQuery, "s")
            keyClick(Qt.Key_Escape)
            tryVerify(() => labels().includes("Navigate"))
            keyClick(Qt.Key_A)
            compare(labels(), ["Enter", "Mark as read", "Escape", "Cancel"])
            keyClick(Qt.Key_Return)
            const undo = findChild(win.contentItem, "undoMarkRead")
            tryVerify(() => undo.visible && undo.enabled)
            verify(!hints.visible)
            keyClick(Qt.Key_Z, Qt.ControlModifier)
            tryCompare(hints, "visible", true)
            win.banner.show("Sign-in expired", "Sign in again")
            verify(!hints.visible)
            win.banner.hide()

            pending.text = "3 pending"
            verify(!hints.visible)
            pending.text = ""
            status.text = "Feed: network error"
            status.failed = true
            verify(!hints.visible)
            status.failed = false
            status.text = "Updated Local at 10:34"
            tryVerify(() => hints.visible && labels().includes("Navigate"))
            verify(!status.truncated && hints.x > status.x + status.width)
            status.text = "A very long account name ".repeat(20)
            tryVerify(() => status.truncated && labels().length === 0)
            compare(win.parts.list.height, listHeight)
            status.text = ""
            win.width = 480
            verify(TestSeed.setTheme(false, 20))
            verify(waitForRendering(hints))
            const small = labels()
            verify(small.includes("?") && small.includes("Shortcuts") && small.length < normal.length)
            keyClick(Qt.Key_Slash)
            verify(waitForRendering(hints))
            verify(labels().includes(KeyMap.label("Ctrl+E")) && !labels().includes("?"))
        } finally {
            App.articles.searchQuery = ""
            App.settings.compactList = false
            TestSeed.setTheme(true, 12)
        }
    }

    function test_bannerHiddenUntilAuthRequired() {
        const win = makeWin(1400)
        tryVerify(() => !win.banner.visible)
        win.banner.show("x", "Sign in again")
        tryVerify(() => win.banner.visible && win.banner.y === 0, 1000)
        win.banner.hide()
        tryVerify(() => !win.banner.visible, 1000)
    }

    // H1: in stack mode the panes below the top one used to sit above it (z 1 vs 0) and take its taps.
    function test_stackModeTopPaneTakesTaps() {
        const win = makeWin(600, true)
        const p = win.parts
        compare(win.mode, 1)
        tryCompare(p.list, "x", 0)
        compare(p.panes.childAt(200, 300), p.list)
        const kind = App.viewKind
        mouseClick(win.contentItem, 200, rowCenter(win, 0))                            // the first article row
        tryCompare(win, "currentArticleId", App.articles.articleIdAt(0))
        compare(App.viewKind, kind)                             // not a sidebar row underneath
        compare(win.stackDepth, 3)
        tryCompare(p.view, "x", 0)
        compare(p.panes.childAt(200, 300), p.view)
    }
    // H2: at mid width a collapsed sidebar was parked at x 0 over the list.
    function test_overlayClosedHidesACollapsedSidebar() {
        const win = makeWin(900)
        const p = win.parts
        win.accountsVisible = true
        win.sidebarCollapsed = true
        tryVerify(() => p.sidebar.x + p.sidebar.width <= 0 && p.accounts.x + p.accounts.width <= 0, 2000)
        win.moveFocus(-1)                                       // the overlay still opens at full width
        verify(win.overlayOpen)
        tryCompare(p.accounts, "width", App.settings.accountsWidth)
        tryCompare(p.sidebar, "x", App.settings.accountsWidth)
        compare(p.sidebar.width, App.settings.sidebarWidth)
        win.popStack()
        tryVerify(() => p.sidebar.x + p.sidebar.width <= 0, 2000)
        win.sidebarCollapsed = false; win.accountsVisible = false
    }
    // H3: a view change closed the search field but left focus in its input, so `typing` stayed
    // true, single-key shortcuts died and J typed an invisible query.
    function test_viewChangeWhileSearchingReleasesKeys() {
        const win = makeWin(1400, true)
        const p = win.parts
        activate(win)
        keyClick(Qt.Key_Slash)
        verify(p.list.searchOpen); verify(win.typing)
        keyClick(Qt.Key_A)
        compare(App.articles.searchQuery, "a")
        keyClick(Qt.Key_Slash)
        compare(App.articles.searchQuery, "a/")
        App.selectView(3, 0)                                    // e.g. a click on a sidebar row
        verify(!p.list.searchOpen)
        verify(!win.typing); verify(win.keysEnabled)
        keyClick(Qt.Key_J)
        compare(App.articles.searchQuery, "")
        compare(win.currentArticleId, App.articles.articleIdAt(0))
    }
    // H4: every path that changes which panes are on screen keeps the focused pane among them.
    function test_focusFollowsModeChanges() {
        const win = makeWin(1400)
        win.moveFocus(-1); compare(win.focusedPane, 1)
        win.width = 900
        verify(win.overlayOpen); compare(win.focusedPane, 1); verify(focusVisible(win))
        win.width = 600
        compare(win.stackDepth, 1); compare(win.visiblePanes(), [1]); verify(focusVisible(win))
        win.moveFocus(1); win.moveFocus(1); compare(win.focusedPane, 3)
        win.width = 900
        verify(!win.overlayOpen); verify(focusVisible(win))
    }
    function test_accountsToggleKeepsFocusVisible() {
        const mid = makeWin(900)
        mid.toggleAccounts()
        verify(mid.overlayOpen); compare(mid.focusedPane, 0); verify(focusVisible(mid))
        mid.toggleAccounts()
        compare(mid.focusedPane, 1); verify(focusVisible(mid))
        const stack = makeWin(600)
        stack.toggleAccounts()
        compare(stack.stackDepth, 0); compare(stack.focusedPane, 0)
        stack.toggleAccounts()                                  // hidden while it is the top of the stack
        compare(stack.stackDepth, 1); compare(stack.focusedPane, 1); verify(focusVisible(stack))
    }
    function test_sidebarCollapseMovesFocusOff() {
        const win = makeWin(1400)
        win.moveFocus(-1); compare(win.focusedPane, 1)
        win.toggleSidebar()
        verify(win.sidebarCollapsed); compare(win.focusedPane, 2)
        win.toggleSidebar()
        verify(!win.sidebarCollapsed); compare(win.focusedPane, 1)
        const mid = makeWin(900)
        mid.sidebarCollapsed = true
        mid.toggleSidebar()                                     // expanding at mid width shows it in the overlay
        verify(mid.overlayOpen); compare(mid.focusedPane, 1)
        mid.toggleSidebar()
        verify(!mid.overlayOpen); compare(mid.focusedPane, 2)
        mid.sidebarCollapsed = false
    }
    // Minor: J/K browse the sidebar without closing the overlay; Enter opens the selected view.
    function test_jkBrowseTheOverlaySidebar() {
        const win = makeWin(900, true)
        activate(win)
        win.moveFocus(-1); verify(win.overlayOpen); compare(win.focusedPane, 1)
        keyClick(Qt.Key_J)
        verify(win.overlayOpen); compare(win.focusedPane, 1)
        keyClick(Qt.Key_J)
        verify(win.overlayOpen)
        const kind = App.viewKind
        keyClick(Qt.Key_Return)
        verify(!win.overlayOpen); compare(win.focusedPane, 2); compare(App.viewKind, kind)
    }
    // M1: the tap that dismissed the overlay also opened the article under the scrim.
    function test_scrimTapOnlyClosesTheOverlay() {
        const win = makeWin(900, true)
        win.moveFocus(-1); verify(win.overlayOpen)
        tryCompare(win.parts.sidebar, "x", 0)
        mouseClick(win.contentItem, 300, rowCenter(win, 0))         // over the list's first row, outside the sidebar
        verify(!win.overlayOpen)
        wait(50)
        compare(win.currentArticleId, 0)
        compare(win.parts.list.currentArticleId, 0)
    }
    // M4: toolbar state is read back from the store, also when the article is not (or no longer) in the list.
    function test_toolbarTogglesFollowTheStore() {
        const win = makeWin(1400)
        const p = win.parts
        const id = App.articles.articleIdAt(1)
        App.setStarred(id, true)
        App.viewMode = 2; tryCompare(App.articles, "count", 1)          // Starred
        p.list.activate(0); compare(win.currentArticleId, id)
        p.view.toggleStar()                                     // the row leaves Starred (model reset)
        verify(!App.articleDetails(id).isStarred); compare(p.view.info.isStarred, false)
        p.view.toggleStar()
        verify(App.articleDetails(id).isStarred); compare(p.view.info.isStarred, true)
        App.selectView(2, 0)                                    // Read Later: the article is in no list at all
        p.view.toggleRead()
        verify(!App.articleDetails(id).isRead); compare(p.view.info.isRead, false)
        p.view.toggleRead()
        verify(App.articleDetails(id).isRead); compare(p.view.info.isRead, true)
    }
    SignalSpy { id: toastSpy; target: App; signalName: "toast" }
    function test_mixedReadSupportExplainsSkippedRows() {
        const win = makeWin(900, true)
        activate(win)
        const account = TestSeed.addRemoteAccount()
        try {
            const feed = TestSeed.addFeedWithUnread(2, account)
            App.selectView(3, 0)
            tryCompare(App.articles, "count", 7)
            toastSpy.clear()
            keyClick(Qt.Key_A)
            keyClick(Qt.Key_Return)
            compare(toastSpy.count, 1)
            verify(toastSpy.signalArguments[0][0].includes("read-only"))
            compare(App.unreadCountInView(3, 0), 0)
            App.selectView(5, feed)
            tryCompare(App.articles, "count", 2)
            // Nothing here can be marked, so there is no button. The key says why.
            tryCompare(win.parts.list.markAllButton, "visible", false)
            keyClick(Qt.Key_A)
            compare(toastSpy.count, 2)
            verify(!win.parts.list.markAllQuestion.open)
            verify(!App.articles.isReadAt(0))
        } finally {
            App.selectView(3, 0)
            TestSeed.removeAccount(account)
        }
    }
    function test_mixedConfirmation_data() {
        return [{tag: "dark12", dark: true, size: 12}, {tag: "light20", dark: false, size: 20},
                {tag: "dark20", dark: true, size: 20}, {tag: "light12", dark: false, size: 12}]
    }
    function test_mixedConfirmation(data) {
        const win = makeWin(600, true)
        activate(win)
        const account = TestSeed.addRemoteAccount()
        try {
            verify(TestSeed.setTheme(data.dark, data.size))
            TestSeed.addFeedWithUnread(2, account)
            bulkFeed = TestSeed.addFeedWithUnread(51)
            App.selectView(3, 0)
            toastSpy.clear()
            win.parts.list.activate(0)                // one column: the article covers the list and its header
            App.setRead(win.currentArticleId, false)
            keyClick(Qt.Key_A)
            verify(win.confirmDialog.open)
            verify(win.confirmDialog.message.includes("55 unread"))
            verify(win.confirmDialog.message.includes("read-only"))
            keyClick(Qt.Key_Escape)
            verify(!win.confirmDialog.open)
            compare(App.unreadCountInView(3, 0), 55)
            compare(toastSpy.count, 0)
            keyClick(Qt.Key_A)
            keyClick(Qt.Key_Return)
            compare(App.unreadCountInView(3, 0), 0)
            verify(App.hasReadOnlyUnread())
        } finally {
            TestSeed.removeAccount(account)
            TestSeed.setTheme(true, 12)
        }
    }
    function test_registeredRemoteArticleKeys() {
        const win = makeWin(900, true)
        activate(win)
        const account = TestSeed.addRemoteAccount(false, true)
        try {
            App.selectView(5, TestSeed.addFeedWithUnread(2, account))
            tryCompare(App.articles, "count", 2)
            win.parts.list.activate(0)
            const id = win.currentArticleId
            verify(App.articleDetails(id).isRead)
            keyClick(Qt.Key_M)
            keyClick(Qt.Key_S)
            verify(!App.articleDetails(id).isRead)
            verify(App.articleDetails(id).isStarred)
        } finally {
            App.selectView(3, 0)
            TestSeed.removeAccount(account)
        }
    }
    function test_unsupportedArticleKeys() {
        const win = makeWin(900, true)
        activate(win)
        const account = TestSeed.addRemoteAccount()
        try {
            App.selectView(5, TestSeed.addFeedWithUnread(2, account))
            tryCompare(App.articles, "count", 2)
            win.parts.list.activate(0)
            const id = win.currentArticleId
            verify(id > 0)
            keyClick(Qt.Key_M)
            keyClick(Qt.Key_S)
            toastSpy.clear()
            keyClick(Qt.Key_A)
            TestSeed.repeatKey(Qt.Key_A)
            TestSeed.repeatKey(Qt.Key_A)
            compare(toastSpy.count, 1)
            verify(!App.articleDetails(id).isRead)
            verify(!App.articleDetails(id).isStarred)
            keyClick(Qt.Key_J)
            compare(win.currentArticleId, App.articles.articleIdAt(1))
        } finally {
            App.selectView(3, 0)
            TestSeed.removeAccount(account)
        }
    }
    // M6: after a view switch M/S acted on the list's (cleared) selection instead of the open article.
    function test_markKeysActOnTheOpenArticle() {
        const win = makeWin(1400, true)
        const p = win.parts
        activate(win)
        p.list.activate(0)
        const id = win.currentArticleId
        verify(App.articleDetails(id).isRead)
        App.selectView(5, App.articleDetails(App.articles.articleIdAt(1)).feedId)   // the other feed
        compare(p.list.currentArticleId, 0); compare(win.currentArticleId, id)
        keyClick(Qt.Key_M)
        verify(!App.articleDetails(id).isRead); compare(p.view.info.isRead, false)
        keyClick(Qt.Key_S)
        verify(App.articleDetails(id).isStarred); compare(p.view.info.isStarred, true)
    }
    // RILL-40: Shift+F10 in the focused list opens the selected article's menu. While it is open the keys walk the
    // menu, letters do nothing behind it, and Escape closes only the menu; choosing an item acts and Undo restores.
    function test_articleMenuTakesTheKeys() {
        const win = makeWin(1400, true)
        const p = win.parts
        activate(win)
        p.list.activate(1)                              // Beta one: Alpha two and Beta two are unread below it
        win.focusPane(2)
        tryVerify(() => p.list.activeFocus)
        keyClick(Qt.Key_F10, Qt.ShiftModifier)
        const menu = p.list.contextMenu
        tryCompare(menu, "opened", true)
        verify(win.menuOpen); verify(!win.keysEnabled)
        keyClick(Qt.Key_A)                              // mark all read: not behind the menu
        keyClick(Qt.Key_J)
        keyClick(Qt.Key_F, Qt.ControlModifier)
        keyClick(Qt.Key_1, Qt.ControlModifier)
        verify(!p.list.searchOpen)
        compare(App.viewMode, 0)
        compare(App.unreadCountInView(3, 0), 3)
        compare(p.list.currentArticleId, App.articles.articleIdAt(1))
        keyClick(Qt.Key_Escape)
        tryCompare(menu, "opened", false)
        compare(win.focusedPane, 2)
        keyClick(Qt.Key_F10, Qt.ShiftModifier)
        tryCompare(menu, "opened", true)
        let below = -1
        for (let i = 0; i < menu.count; ++i) if (menu.itemAt(i).objectName === "markBelow") below = i
        verify(below >= 0)
        menu.currentIndex = below
        keyClick(Qt.Key_Return)
        tryCompare(menu, "opened", false)
        compare(App.unreadCountInView(3, 0), 1)         // Alpha one, above, stays unread
        keyClick(Qt.Key_Z, Qt.ControlModifier)
        compare(App.unreadCountInView(3, 0), 3)
    }
    // RILL-88: Delete asks, then removes the open saved article and selects the one below it, still unread; at the
    // end of the list the one above. Cancel keeps everything, and a feed article ignores the key.
    function test_deleteSavedArticle_data() {
        return [{ tag: "three panes", width: 1400 }, { tag: "stack", width: 600 }]
    }
    function test_deleteSavedArticle(data) {
        const win = makeWin(data.width, true)
        const p = win.parts
        activate(win)
        try {
            p.list.activate(0)
            win.focusPane(3)
            keyClick(Qt.Key_Delete)
            verify(!win.confirmDialog.open)                     // a feed article
            for (const t of ["One", "Two", "Three"]) verify(TestSeed.saveLink("https://saved.example/" + t, t) > 0)
            App.selectView(2, 0)
            tryCompare(App.articles, "count", 3)
            win.focusPane(2)
            const order = [0, 1, 2].map(i => App.articles.articleIdAt(i))
            p.list.activate(1)
            win.focusPane(3)
            const unread = App.unreadCountInView(2, 0)
            const message = () => win.confirmDialog.message
            win.requestDeleteSaved(order[1])
            verify(!message().includes("too"))                  // nothing else to lose
            win.confirmDialog.close()
            compare(App.tagArticle(order[1], "Later").error || "", "")
            compare(App.tagArticle(order[1], "Sooner").error || "", "")
            tryVerify(() => win.keysEnabled)
            keyClick(Qt.Key_Delete)
            tryCompare(win.confirmDialog, "open", true)
            verify(message().includes(App.articleDetails(order[1]).title))
            verify(message().includes("Its 2 tags will be deleted too."), message())
            verify(TestSeed.setSavedContent(order[1], "<p>Quoted words</p>"))
            verify(App.addHighlight(order[1], "Quoted", 0, 6).id)
            win.requestDeleteSaved(order[1])
            verify(message().includes("Its 2 tags and 1 highlight will be deleted too."), message())
            keyClick(Qt.Key_Escape)
            tryCompare(win.confirmDialog, "open", false)
            compare(App.articles.count, 3)
            compare(win.currentArticleId, order[1])

            // A highlight that comes in while it asks is not deleted unseen.
            tryVerify(() => win.keysEnabled)
            keyClick(Qt.Key_Delete)
            tryCompare(win.confirmDialog, "open", true)
            verify(App.addHighlight(order[1], "Quoted words", 7, 12).id)
            keyClick(Qt.Key_Return)
            compare(App.articles.count, 3)

            tryVerify(() => win.keysEnabled)
            keyClick(Qt.Key_Delete)
            tryCompare(win.confirmDialog, "open", true)
            keyClick(Qt.Key_Return)
            compare(App.articles.count, 2)
            compare(win.currentArticleId, order[2])             // below it
            compare(p.list.currentArticleId, order[2])
            wait(50)                                            // the list applies a removed row at its next layout
            compare(p.list.currentIndex, 1)
            compare(p.view.info.title, App.articleDetails(order[2]).title)
            verify(!App.articleDetails(order[2]).isRead)
            compare(App.unreadCountInView(2, 0), unread)        // the deleted one was read already
            tryVerify(() => win.keysEnabled)
            compare(win.focusedPane, 3)

            keyClick(Qt.Key_Delete)
            tryCompare(win.confirmDialog, "open", true)
            win.confirmDialog.accept()
            compare(win.currentArticleId, order[0])             // the last row: above it
            tryVerify(() => win.keysEnabled)
            keyClick(Qt.Key_Delete)
            tryCompare(win.confirmDialog, "open", true)
            win.confirmDialog.accept()
            compare(App.articles.count, 0)
            compare(win.currentArticleId, 0)
            compare(p.list.currentArticleId, 0)
            compare(win.focusedPane, 2)                         // nothing to read: back to the list
        } finally {
            TestSeed.clearReadLater()
        }
    }
    // The open article can lie past the rows the list has loaded, after leaving its view and coming back.
    function test_deleteSavedArticlePastTheLoadedPage_data() { return [{ tag: "all", mode: 0 }, { tag: "unread", mode: 1 }] }
    function test_deleteSavedArticlePastTheLoadedPage(data) {
        const win = makeWin(1400, true)
        const p = win.parts
        activate(win)
        try {
            for (let i = 0; i < 210; ++i) verify(TestSeed.saveLink("https://saved.example/" + i, "Saved " + i) > 0)
            App.viewMode = data.mode
            App.selectView(2, 0)
            App.articles.ensureRow(App.articles.count)
            compare(App.articles.count, 210)
            const open = App.articles.articleIdAt(204), below = App.articles.articleIdAt(205)
            p.list.activate(204)
            compare(win.currentArticleId, open)
            App.selectView(3, 0)
            App.selectView(2, 0)
            compare(App.articles.rowForArticle(open), -1)
            win.focusPane(3)
            win.requestDeleteSaved(open)
            tryCompare(win.confirmDialog, "open", true)
            win.confirmDialog.accept()
            compare(win.currentArticleId, below)
            compare(p.list.currentArticleId, below)
        } finally {
            App.viewMode = 0
            TestSeed.clearReadLater()
        }
    }
    // Opening an article reads it, so Unread no longer lists it after leaving the view and coming back.
    function test_deleteSavedArticleGoneFromUnread_data() {
        return [{ tag: "first", row: 0 }, { tag: "middle", row: 1 }, { tag: "last", row: 2 }]
    }
    function test_deleteSavedArticleGoneFromUnread(data) {
        const win = makeWin(1400, true)
        const p = win.parts
        activate(win)
        try {
            for (const t of ["One", "Two", "Three"]) verify(TestSeed.saveLink("https://saved.example/" + t, t) > 0)
            App.viewMode = 1
            App.selectView(2, 0)
            tryCompare(App.articles, "count", 3)
            const order = [0, 1, 2].map(i => App.articles.articleIdAt(i))
            p.list.activate(data.row)
            const open = win.currentArticleId
            App.selectView(3, 0)
            App.selectView(2, 0)
            compare(App.articles.count, 2)
            compare(App.articles.rowForArticle(open), -1)
            win.requestDeleteSaved(open)
            win.confirmDialog.accept()
            compare(win.currentArticleId, order[data.row < 2 ? data.row + 1 : 1])
            verify(!App.articleDetails(win.currentArticleId).isRead)
        } finally {
            App.viewMode = 0
            TestSeed.clearReadLater()
        }
    }
    // Deleting the open article from a view that never listed it opens nothing there.
    function test_deleteSavedArticleInAnotherView_data() { return [{ tag: "tag" }, { tag: "starred" }] }
    function test_deleteSavedArticleInAnotherView(data) {
        const win = makeWin(1400, true)
        const p = win.parts
        activate(win)
        try {
            for (const t of ["One", "Two"]) verify(TestSeed.saveLink("https://saved.example/" + t, t) > 0)
            App.selectView(2, 0)
            tryCompare(App.articles, "count", 2)
            const tagged = App.articles.articleIdAt(1)
            compare(App.tagArticle(tagged, "Other").error || "", "")
            p.list.activate(0)
            const open = win.currentArticleId
            if (data.tag === "tag") App.selectView(7, App.tags()[0].id)
            else { App.setStarred(tagged, true); App.viewMode = 2; App.selectView(3, 0); App.selectView(2, 0) }
            compare(App.viewKind, data.tag === "tag" ? 7 : 2)
            tryCompare(App.articles, "count", 1)
            compare(win.currentArticleId, open)
            win.requestDeleteSaved(open)
            win.confirmDialog.accept()
            verify(!App.savedArticle(open).id)
            compare(win.currentArticleId, 0)
            compare(p.list.currentArticleId, 0)
        } finally {
            App.viewMode = 0
            TestSeed.clearReadLater()
        }
    }
    // From the menu of another row: the open article stays open, selected and unread neighbors stay as they are.
    function test_deleteAnotherSavedArticleFromTheMenu() {
        const win = makeWin(1400, true)
        const p = win.parts
        activate(win)
        try {
            p.list.openMenu(0)
            const entry = () => { const m = p.list.contextMenu; for (let i = 0; i < m.count; ++i) if (m.itemAt(i).objectName === "deleteSaved") return m.itemAt(i) }
            tryCompare(p.list.contextMenu, "opened", true)
            verify(!entry().visible)                            // a feed article
            p.list.contextMenu.close()
            tryCompare(p.list.contextMenu, "opened", false)

            for (const t of ["One", "Two", "Three"]) verify(TestSeed.saveLink("https://saved.example/" + t, t) > 0)
            App.selectView(2, 0)
            tryCompare(App.articles, "count", 3)
            p.list.activate(2)
            const open = win.currentArticleId, gone = App.articles.articleIdAt(0)
            p.list.openMenu(0)
            tryCompare(p.list.contextMenu, "opened", true)
            verify(entry().visible)
            entry().triggered()
            p.list.contextMenu.close()
            tryCompare(win.confirmDialog, "open", true)
            win.confirmDialog.accept()
            compare(App.articles.rowForArticle(gone), -1)
            compare(win.currentArticleId, open)
            compare(p.list.currentArticleId, open)
            tryCompare(p.list, "currentIndex", App.articles.rowForArticle(open))
        } finally {
            TestSeed.clearReadLater()
        }
    }
    // RILL-89: a view change clears the list's selection while the article stays in the reading pane. Go to feed
    // on that article keeps it open and selected; on another one it opens the feed at its top.
    function test_goToFeedKeepsTheArticleBeingRead_data() {
        return [{ tag: "being read", same: true }, { tag: "another article", same: false }]
    }
    function test_goToFeedKeepsTheArticleBeingRead(data) {
        const win = makeWin(1400, true)
        const p = win.parts
        activate(win)
        p.list.activate(2)                              // Alpha two
        const read = p.list.currentArticleId
        const title = p.view.info.title
        const other = App.articles.articleIdAt(4)       // Beta two
        App.selectView(5, App.articleDetails(read).feedId)
        App.selectView(3, 0)                            // All lists both again
        compare(p.list.currentArticleId, 0)
        compare(win.currentArticleId, read)
        const target = data.same ? read : other
        p.list.goToFeed(target)
        compare(App.viewKind, 5)
        compare(App.viewId, App.articleDetails(target).feedId)
        compare(p.list.currentArticleId, data.same ? read : 0)
        compare(p.list.currentIndex, data.same ? App.articles.rowForArticle(read) : -1)
        compare(win.currentArticleId, read)
        compare(p.view.info.title, title)
    }
    // The feed opens at its top even when it lists the open article far down.
    function test_goToFeedOfAnotherArticleStartsAtTheTop() {
        const win = makeWin(1400, true)
        const p = win.parts
        activate(win)
        const feed = TestSeed.addFeedWithUnread(300)
        verify(feed > 0)
        try {
            App.selectView(3, 0)
            const rows = []
            for (let i = 0; i < App.articles.count; ++i) if (App.articleDetails(App.articles.articleIdAt(i)).feedId == feed) rows.push(i)
            verify(rows.length > 121)
            p.list.activate(rows[120])
            const read = win.currentArticleId
            let view = null
            for (let i = 0; i < p.list.children.length; ++i) if (p.list.children[i].model === App.articles) view = p.list.children[i]
            verify(view)
            tryVerify(() => view.contentY > view.originY)
            p.list.goToFeed(App.articles.articleIdAt(rows[119]))
            compare(App.viewKind, 5)
            tryCompare(App.articles, "count", 200)
            wait(50)
            compare(view.contentY, view.originY)
            compare(win.currentArticleId, read)
        } finally {
            TestSeed.removeFeed(feed)
        }
    }
    // In stack mode Escape goes back a pane; with the article menu open it only closes the menu.
    function test_escapeClosesOnlyTheArticleMenu() {
        const win = makeWin(600, true)
        compare(win.mode, 1)
        activate(win)
        const p = win.parts
        p.list.select(App.articles.articleIdAt(0))      // selected, not opened: the list stays on top
        compare(win.visiblePanes(), [2])
        win.focusPane(2)
        tryVerify(() => p.list.activeFocus)
        keyClick(Qt.Key_Menu)
        tryCompare(p.list.contextMenu, "opened", true)
        keyClick(Qt.Key_Escape)
        tryCompare(p.list.contextMenu, "opened", false)
        compare(win.visiblePanes(), [2])
        keyClick(Qt.Key_Escape)                         // and then goes back as before
        compare(win.visiblePanes(), [1])
    }
    // M7: '/' in stack mode opened the search field on the (off-screen) list.
    function test_slashInStackModeShowsTheSearchField() {
        const win = makeWin(600, true)
        activate(win)
        win.showArticle(App.articles.articleIdAt(0)); compare(win.stackDepth, 3)
        keyClick(Qt.Key_Slash)
        compare(win.stackDepth, 2); compare(win.focusedPane, 2)
        verify(win.parts.list.searchOpen); verify(win.typing)
        keyClick(Qt.Key_Escape)
        verify(!win.parts.list.searchOpen); verify(!win.typing)
    }
    function test_forwardedFeedsWaitForModalAndEachOther() {
        const win = makeWin(900, true)
        activate(win)
        win.confirmDialog.show()
        tryVerify(() => win.confirmDialog.activeFocus)
        const first = TestSeed.servePage("<rss><channel><title>First</title></channel></rss>")
        const second = TestSeed.servePage("<rss><channel><title>Second</title></channel></rss>")
        try {
            App.handleInstanceMessage("subscribe " + first)
            App.handleInstanceMessage("subscribe " + second)
            verify(win.confirmDialog.activeFocus)
            keyClick(Qt.Key_Escape)
            verify(!win.confirmDialog.open)
            tryVerify(() => TestSeed.localFeedId(first) > 0 && TestSeed.localFeedId(second) > 0)
            tryVerify(() => !win.modal && win.parts.list.activeFocus)
        } finally {
            for (const url of [first, second]) {
                const id = TestSeed.localFeedId(url)
                if (id) TestSeed.removeFeed(id)
            }
        }
    }
    // L2 (+ QD-14): Escape and Ctrl+, close a dialog opened from Settings before Settings itself,
    // and keyboard focus returns to Settings, then to the focused pane.
    function test_escapeClosesTheDialogBeforeSettings() {
        const win = makeWin(1400, true)
        const p = win.parts
        activate(win)
        p.settings.show()
        p.settings.removeAccount(987654)                        // Main opens the confirm dialog over Settings
        verify(win.confirmDialog.open)
        keyClick(Qt.Key_Comma, Qt.ControlModifier)
        verify(p.settings.open); verify(win.confirmDialog.open)
        keyClick(Qt.Key_Escape)
        verify(!win.confirmDialog.open); verify(p.settings.open)
        compare(win.confirmAction, "")
        verify(p.settings.activeFocus)
        keyClick(Qt.Key_Escape)
        verify(!p.settings.open)
        verify(p.list.activeFocus)
    }
    function test_escapeAndResizeStayInTheTopDialog() {
        const win = makeWin(1280, true)
        const page = win.parts.settings
        activate(win)
        keyClick(Qt.Key_Slash)
        keyClick(Qt.Key_A)
        keyClick(Qt.Key_Slash)
        const search = win.activeFocusItem
        keyClick(Qt.Key_Comma, Qt.ControlModifier)
        findItem(page, c => c.glyph === "Rules").Accessible.pressAction()
        const add = findItem(page, c => c.label === "Add rule…")
        add.forceActiveFocus()
        keyClick(Qt.Key_Return)
        const rule = findChild(win.contentItem, "ruleEditor")
        tryVerify(() => rule.open && win.typing)
        keyClick(Qt.Key_Slash)
        win.width = 480
        win.height = 400
        tryCompare(win, "mode", 1)
        compare(win.activeFocusItem.text, "/")
        keyClick(Qt.Key_Tab)
        verify(within(win.activeFocusItem, rule))
        keyClick(Qt.Key_Escape)
        verify(!rule.open && page.open && add.activeFocus)
        TestSeed.repeatKey(Qt.Key_Escape)
        verify(page.open)

        const path = TestSeed.writeTempFile("nested.opml", "<opml><body><outline text='News' xmlUrl='" + TestSeed.closedUrl() + "news'/></body></opml>")
        page.importRequested(path)
        const opml = findChild(win.contentItem, "opmlImport")
        tryVerify(() => opml.open)
        keyClick(Qt.Key_Backtab)
        verify(within(win.activeFocusItem, opml))
        keyClick(Qt.Key_Escape)
        verify(!opml.open && page.open && add.activeFocus)
        keyClick(Qt.Key_Escape)
        verify(search.activeFocus)
        // A held Escape belongs to the dismissal. The restored search keeps
        // its query until a fresh press.
        verify(TestSeed.repeatKey(Qt.Key_Escape))
        compare(App.articles.searchQuery, "a/")
        verify(search.activeFocus)
        keyClick(Qt.Key_Slash)
        compare(App.articles.searchQuery, "a//")
        keyClick(Qt.Key_Escape)
        verify(win.parts.list.activeFocus)
    }

    function chooseServer(win, fresh) {
        win.parts.settings.connectRequested()
        compare(win.activeFocusItem.label, "FreshRSS")
        if (!fresh) keyClick(Qt.Key_Tab)
        keyClick(Qt.Key_Return)
    }

    function test_backDuringSave_data() {
        return [{tag: "FreshRSS", fresh: true}, {tag: "Miniflux", fresh: false}]
    }
    function test_backDuringSave(data) {
        const win = makeWin(480, true)
        win.height = 400
        activate(win)
        const settings = win.parts.settings
        const url = TestSeed.loginServer(data.fresh)
        const kind = data.fresh ? "freshrss" : "miniflux"
        try {
            verify(TestSeed.setTheme(true, 20))
            settings.showAccounts()
            const opener = win.activeFocusItem
            keyClick(Qt.Key_Return)
            if (!data.fresh) keyClick(Qt.Key_Tab)
            const option = win.activeFocusItem
            keyClick(Qt.Key_Return)
            const dialog = findItem(win.contentItem, item => item.provider === kind && item.open)
            win.activeFocusItem.text = url
            keyClick(Qt.Key_Tab)
            if (data.fresh) {
                win.activeFocusItem.text = "reader"
                keyClick(Qt.Key_Tab)
            }
            const input = win.activeFocusItem
            input.text = "corrected"
            keyClick(Qt.Key_Return)
            tryVerify(() => TestSeed.pendingLogins() === 1)
            TestSeed.releaseLogins(true)
            tryVerify(() => dialog.tested)
            keyClick(Qt.Key_Return)
            tryVerify(() => TestSeed.pendingLogins() === 1)
            tabToAction(win, findItem(dialog, item => item.label === "Back"))
            keyClick(Qt.Key_Return)
            verify(option.activeFocus)
            compare(input.text, "")
            keyClick(data.fresh ? Qt.Key_Tab : Qt.Key_Backtab)
            keyClick(Qt.Key_Return)
            verify(dialog.open && dialog.fresh !== data.fresh)
            TestSeed.releaseLogins()
            wait(100)
            verify(dialog.open && !dialog.tested && !dialog.busy && !dialog.feedback)
            compare(TestSeed.loginId(kind), 0)
            keyClick(Qt.Key_Escape)
            tryVerify(() => opener.activeFocus)
        } finally {
            TestSeed.releaseLogins()
            const id = TestSeed.loginId(kind)
            if (id) TestSeed.removeAccount(id)
            TestSeed.setTheme(true, 12)
        }
    }

    function test_savedAccountRevealed_data() {
        return [{tag: "FreshRSS", fresh: true}, {tag: "Miniflux", fresh: false},
                {tag: "welcome FreshRSS", fresh: true, welcome: true},
                {tag: "welcome Miniflux", fresh: false, welcome: true}]
    }
    function test_savedAccountRevealed(data) {
        if (data.welcome) TestSeed.setSeedSubscriptions(false)
        const win = makeWin(480, true)
        win.height = 400
        activate(win)
        const settings = win.parts.settings
        const kind = data.fresh ? "freshrss" : "miniflux"
        const others = []
        if (!data.fresh && !data.welcome) {
            for (let i = 0; i < 6; ++i) others.push(TestSeed.addRemoteAccount(false, true, kind, "Work"))
        }
        const url = TestSeed.loginServer(data.fresh)
        try {
            verify(TestSeed.setTheme(true, 20))
            if (data.welcome) tabToAction(win, findChild(win.contentItem, "welcomeConnect"))
            else settings.showAccounts()
            keyClick(Qt.Key_Return)
            tryVerify(() => win.activeFocusItem.label === "FreshRSS")
            if (!data.fresh) keyClick(Qt.Key_Tab)
            keyClick(Qt.Key_Return)
            const dialog = findItem(win.contentItem, item => item.provider === kind && item.open)
            verify(dialog)
            win.activeFocusItem.text = url
            keyClick(Qt.Key_Backtab)
            win.activeFocusItem.text = "Work"
            keyClick(Qt.Key_Tab)
            keyClick(Qt.Key_Tab)
            if (data.fresh) {
                win.activeFocusItem.text = "reader"
                keyClick(Qt.Key_Tab)
            }
            win.activeFocusItem.text = "corrected"
            keyClick(Qt.Key_Return)
            tryVerify(() => TestSeed.pendingLogins() === 1)
            TestSeed.releaseLogins(true)
            tryVerify(() => dialog.tested)
            compare(TestSeed.loginId(kind), 0)
            keyClick(Qt.Key_Return)
            tryVerify(() => TestSeed.pendingLogins() === 1)
            TestSeed.releaseLogins(true)
            tryVerify(() => !dialog.open)
            const id = TestSeed.loginId(kind)
            verify(id > 0)
            const row = findChild(settings, "connectedAccount" + id)
            verify(row)
            tryVerify(() => row.preference.activeFocus && settings.open)
            const area = findChild(settings, "settingsContent")
            tryVerify(() => row.mapToItem(area, 0, 0).y >= 0 && row.mapToItem(area, 0, row.height).y <= area.height)
            verify(row.hint.includes(url) && row.hint.includes(data.fresh ? "reader" : "User ID 7"))
            verify(!row.hint.includes("corrected"))
            verify(findItem(settings, item => item.glyph === "Add another account" && item.visible))
            tryVerify(() => TestSeed.pendingLogins() > 0 && row.hint.includes("First sync in progress"))
            verify(!win.welcome)
            TestSeed.releaseLogins()
            tryVerify(() => row.hint.includes("Sync failed"))
            verify(!win.welcome)
            keyClick(Qt.Key_Tab)
            verify(within(win.activeFocusItem, row))
            compare(win.activeFocusItem.label, "Retry sync")
            keyClick(Qt.Key_Return)
            tryVerify(() => row.preference.activeFocus && row.hint.includes("Sync failed"))
            settings.close()
            settings.showAccounts()
            verify(row.visible && row.hint.includes(url) && row.hint.includes("Sync failed"))
            TestSeed.recordSuccessfulSync(id)
            tryVerify(() => row.hint.includes("0 subscriptions") && row.hint.includes("Last successful sync"))
            TestSeed.addRemoteCategory(id, "News")
            tryVerify(() => row.hint.includes("1 subscription"))
        } finally {
            TestSeed.releaseLogins()
            const id = TestSeed.loginId(kind)
            if (id) TestSeed.removeAccount(id)
            for (const other of others) TestSeed.removeAccount(other)
            if (data.welcome) TestSeed.setSeedSubscriptions(true)
            TestSeed.setTheme(true, 12)
        }
    }

    function test_viewConnectedAccount() {
        const win = makeWin(380, true)
        activate(win)
        const id = TestSeed.addRemoteAccount(false, true)
        try {
            const settings = win.parts.settings
            settings.show()
            chooseServer(win, true)
            const dialog = findItem(win.contentItem, item => item.provider === "freshrss" && item.open)
            verify(dialog)
            dialog.busy = true
            App.accountAlreadyConnected("freshrss", id)
            tryVerify(() => win.activeFocusItem && win.activeFocusItem.label === "View account")
            keyClick(Qt.Key_Space)
            verify(!settings.open && !dialog.open)
            compare(App.accountFilter, id)
            compare(App.viewKind, 3)
        } finally {
            App.accountFilter = 0
            TestSeed.removeAccount(id)
        }
    }

    function test_minifluxSetup_data() {
        return [ {tag: "dark", dark: true, size: 12}, {tag: "light", dark: false, size: 12},
                 {tag: "dark-large", dark: true, size: 20}, {tag: "light-large", dark: false, size: 20} ]
    }
    function test_minifluxSetup(data) {
        const win = makeWin(380, true)
        activate(win)
        try {
            verify(TestSeed.setTheme(data.dark, data.size))
            const settings = win.parts.settings
            settings.show()
            chooseServer(win, false)
            tryVerify(() => win.activeFocusItem && win.activeFocusItem.parent.placeholder === "Server URL")
            keyClick(Qt.Key_Tab)
            const input = win.activeFocusItem
            compare(input.parent.placeholder, "API key")
            compare(input.echoMode, TextInput.Password)
            input.text = "dummy"
            keyClick(Qt.Key_Tab)
            keyClick(Qt.Key_Tab)
            keyClick(Qt.Key_Tab)
            compare(win.activeFocusItem.label, "Test connection")
            keyClick(Qt.Key_Escape)
            compare(input.text, "")
            verify(settings.activeFocus)
            keyClick(Qt.Key_Escape)
            verify(!settings.open)
        } finally {
            TestSeed.setTheme(true, 12)
        }
    }

    // Reported: Tab didn't move between the FreshRSS fields. Opened the way users do, from Settings,
    // where Settings' own Tab handling and Main's window shortcuts sit around the dialog.
    function test_tabWalksTheFreshRssDialogOpenedFromSettings() {
        const win = makeWin(1400, true)
        const p = win.parts
        activate(win)
        p.settings.show()
        chooseServer(win, true)
        const field = () => win.activeFocusItem && win.activeFocusItem.parent ? win.activeFocusItem.parent.placeholder : undefined
        tryVerify(() => field() !== undefined)
        const order = [field()]
        for (let i = 0; i < 6; ++i) { keyClick(Qt.Key_Tab); order.push(field() ?? "button") }
        compare(order.filter(f => f !== "button").length, 4)    // all four fields reached
        compare(new Set(order.filter(f => f !== "button")).size, 4)
        keyClick(Qt.Key_Tab); compare(field(), order[0])        // wraps inside the dialog
        keyClick(Qt.Key_Tab, Qt.ShiftModifier); compare(field(), order[6])
        keyClick(Qt.Key_Escape); keyClick(Qt.Key_Escape)
    }
    function test_actionsFollowVisiblePanes_data() {
        return [{tag: "reduced", reduced: true}, {tag: "animated", reduced: false}]
    }
    function test_actionsFollowVisiblePanes(data) {
        const motion = App.settings.reduceMotion
        try {
            App.settings.reduceMotion = data.reduced
            const win = makeWin(480, true)
            win.height = 400
            compare(Style.reduceMotion, data.reduced)
            activate(win)
            const list = win.parts.list
            const id = App.articles.articleIdAt(0)
            win.showArticle(id)
            const star = findItem(win.parts.view.toolbar, c => c.label === "Star (S)")
            verify(star && star.enabled)
            list.viewSwitch.unread.Accessible.pressAction()
            compare(App.viewMode, 0)
            keyClick(Qt.Key_Backtab, Qt.ShiftModifier)
            verify(within(win.activeFocusItem, findChild(win.parts.view, "articleToolbar")))

            verify(win.popStack())
            const original = App.articleDetails(id).isStarred
            star.Accessible.pressAction()
            compare(App.articleDetails(id).isStarred, original)
            keyClick(Qt.Key_S)
            compare(App.articleDetails(id).isStarred, !original)
            keyClick(Qt.Key_Tab)
            verify(findChild(list, "openSearch").activeFocus)
            keyClick(Qt.Key_Tab)
            verify(list.viewSwitch.current.activeFocus)

            win.width = 900
            tryCompare(win, "mode", 2)
            win.ensureFocusVisible(1)
            verify(win.overlayOpen)
            list.viewSwitch.unread.Accessible.toggleAction()
            compare(App.viewMode, 0)
            verify(win.popStack())
            list.viewSwitch.unread.Accessible.toggleAction()
            compare(App.viewMode, 1)
        } finally {
            App.settings.reduceMotion = motion
        }
    }

    property bool windowsPreview: false
    Binding { target: Style.desktop; property: "platform"; value: "windows"; when: tc.windowsPreview }

    function test_windowsCommands_data() {
        return [{tag: "left to right", mirrored: false}, {tag: "right to left", mirrored: true}]
    }
    function test_windowsCommands(data) {
        const motion = App.settings.reduceMotion
        const bionic = App.settings.bionic
        let win
        try {
            windowsPreview = true
            App.settings.reduceMotion = true
            const url = "https://example.test/commands"
            const story = TestSeed.addArticle("Windows commands", "<p>Original text</p>", url)
            bulkFeed = App.articleDetails(story).feedId
            verify(TestSeed.cacheReader(story, url, "<p>Reader text</p>"))
            win = makeWin(1280, true)
            activate(win)
            win.showArticle(story)
            const view = win.parts.view
            readers.waitForDocument(view)
            const bar = findChild(view, "articleToolbar")
            bar.LayoutMirroring.childrenInherit = true
            bar.LayoutMirroring.enabled = data.mirrored
            verify(waitForPolish(win))
            const command = source => {
                const button = findItem(bar, c => c.iconSource === source)
                verify(button && button.enabled && button.visible && !button.textBesideIcon)
                verify(button.Accessible.name.length > 0)
                const icon = button.children.find(c => c instanceof Icon)
                verify(icon.visible && Math.abs(icon.x * 2 + icon.width - button.width) <= 1)
                return button
            }
            const reader = command(Icons.reader), star = command(Icons.starOutline), save = command(Icons.bookmark)
            mouseClick(reader)
            tryVerify(() => view.readerView && reader.Accessible.checked)
            readers.waitForDocument(view)
            keyClick(Qt.Key_T)
            tryVerify(() => !view.readerView && !reader.Accessible.checked)
            readers.waitForDocument(view)
            mouseClick(star)
            tryVerify(() => App.articleDetails(story).isStarred && star.Accessible.checked)
            keyClick(Qt.Key_S)
            verify(!App.articleDetails(story).isStarred && !star.Accessible.checked)

            const more = findChild(bar, "moreCommands")
            const menu = findChild(bar, "commandMenu")
            verify(!!menu && !!more && more.visible)
            const read = findChild(bar, "markButton")
            const copy = findItem(bar, c => c.iconSource === Icons.link)
            const external = findItem(bar, c => c.iconSource === Icons.external)
            const position = b => b.mapToItem(bar, 0, 0).x
            const ordered = [reader, star, save, read, copy, external, more]
            if (data.mirrored) ordered.reverse()
            for (let i = 1; i < ordered.length; ++i)
                verify(position(ordered[i - 1]) + ordered[i - 1].width <= position(ordered[i]), ordered[i].label)
            mouseClick(more)
            tryVerify(() => win.menuOpen)
            keyClick(Qt.Key_J)
            keyClick(Qt.Key_S)
            keyClick(Qt.Key_F, Qt.ControlModifier)
            verify(!win.parts.list.searchOpen && !App.articleDetails(story).isStarred)
            compare(win.currentArticleId, story)
            keyClick(Qt.Key_Escape)
            tryVerify(() => !win.menuOpen)
            more.forceActiveFocus()
            keyClick(Qt.Key_Return)
            tryVerify(() => win.menuOpen)
            const toggle = findChild(menu, "toggleBionic")
            verify(!!toggle && toggle.visible && toggle.enabled)
            tryVerify(() => menu.height >= toggle.height && toggle.height > 0)
            mouseClick(toggle)
            tryCompare(App.settings, "bionic", !bionic)
            keyClick(Qt.Key_B, Qt.ShiftModifier)
            compare(App.settings.bionic, bionic)

            mouseClick(save)
            App.selectView(2, 0)
            tryCompare(App.articles, "count", 1)
            const saved = App.articles.articleIdAt(0)
            compare(App.articleDetails(saved).url, url)
            keyClick(Qt.Key_L)
            compare(App.articles.count, 1)
            compare(App.articles.articleIdAt(0), saved)
            mouseClick(more)
            tryVerify(() => win.menuOpen)
            win.showArticle(saved)
            tryVerify(() => !win.menuOpen)
            verify(findChild(bar, "tagsButton").visible && findChild(bar, "highlightButton").visible)
            for (const w of [1280, 700, 480]) {
                win.width = w
                win.ensureFocusVisible(3)
                tryCompare(win, "width", w)
                verify(TestSeed.setTheme(w === 700, w === 1280 ? 12 : 20))
                tryVerify(() => bar.width <= w && bar.width >= 400)
                verify(waitForPolish(win))
                const bounds = []
                for (const button of [...ordered, findChild(bar, "tagsButton"), findChild(bar, "highlightButton")]) {
                    verify(button.visible && button.Accessible.name.length > 0)
                    const rect = button.mapToItem(bar, 0, 0, button.width, button.height)
                    verify(rect.width >= 28 && rect.height >= 28 && rect.x >= 0 && rect.x + rect.width <= bar.width)
                    for (const other of bounds)
                        verify(other.x + other.width <= rect.x || rect.x + rect.width <= other.x, button.label)
                    bounds.push(rect)
                }
                compare(bounds.length, 9)
            }
        } finally {
            if (win) win.currentArticleId = 0
            TestSeed.clearReadLater()
            App.settings.reduceMotion = motion
            App.settings.bionic = bionic
            TestSeed.setTheme(true, 12)
            windowsPreview = false
        }
    }

    function test_windowsLibraryHeading() {
        const motion = App.settings.reduceMotion
        const sidebarWidth = App.settings.sidebarWidth
        const name = "North Country field journals and research subscriptions"
        const remote = TestSeed.addRemoteAccount(false, false, "", name)
        try {
            windowsPreview = true
            App.settings.reduceMotion = true
            App.settings.sidebarWidth = Style.sidebarMin
            verify(TestSeed.addRemoteCategory(remote, "Journals"))
            App.accountFilter = remote
            const win = makeWin(1100, true)
            win.height = 400
            activate(win)
            const sidebar = win.parts.sidebar
            const refresh = findChild(sidebar, "refreshAll")
            const add = findChild(sidebar, "addSubscription")
            compare(win.title, "Rill")
            for (const [w, size] of [[1100, 12], [1100, 20], [700, 20], [480, 20]]) {
                win.width = w
                tryCompare(win, "width", w)
                win.ensureFocusVisible(1)
                verify(TestSeed.setTheme(w === 700, size))
                tryCompare(sidebar, "width", w === 480 ? w : Style.sidebarMin)
                verify(waitForPolish(win))
                const title = findItem(sidebar, c => c instanceof Text && c.text === "Library")
                verify(!!title && title.visible && !title.truncated && title.paintedWidth <= title.width)
                const icon = title.parent.children.find(c => c instanceof Icon && c.source === Icons.rss)
                verify(!!icon && icon.ready)
                let right = 0
                for (const item of [icon, title, refresh, add]) {
                    verify(!!item && item.visible && item.enabled && item.width > 0)
                    const rect = item.mapToItem(sidebar, 0, 0, item.width, item.height)
                    verify(rect.x >= right && rect.x + rect.width <= sidebar.width)
                    verify(Math.abs(rect.y + rect.height / 2 - title.parent.height / 2) <= 1)
                    right = rect.x + rect.width
                }
                const account = findItem(sidebar, c => c.objectName === "sidebarLabel" && c.text === name)
                verify(!!account && account.visible && account.elide === Text.ElideRight)
                const y = account.mapToItem(sidebar, 0, 0).y
                verify(y >= title.parent.height && y + account.height <= sidebar.height)
                verify(account.paintedWidth <= account.width + 1)
                if (w !== 480) verify(account.truncated)
            }
        } finally {
            App.accountFilter = 0
            TestSeed.removeAccount(remote)
            App.settings.sidebarWidth = sidebarWidth
            TestSeed.setTheme(true, 12)
            App.settings.reduceMotion = motion
            windowsPreview = false
        }
    }

    function test_windowsSearchTabOrder() {
        try {
            windowsPreview = true
            const win = makeWin(1280, true)
            activate(win)
            const list = win.parts.list
            keyClick(Qt.Key_F, Qt.ControlModifier)
            keyClick("a")
            const input = win.activeFocusItem
            for (const w of [1280, 900, 480, 1280]) {
                win.width = w
                tryCompare(win, "width", w)
                verify(within(input, list))
                keyClick(Qt.Key_Tab)
                compare(win.activeFocusItem.objectName, "closeSearch")
                keyClick(Qt.Key_Tab)
                verify(list.viewSwitch.current.activeFocus)
                keyClick(Qt.Key_Backtab, Qt.ShiftModifier)
                compare(win.activeFocusItem.objectName, "closeSearch")
                keyClick(Qt.Key_Backtab, Qt.ShiftModifier)
                compare(win.activeFocusItem, input)
                if (w === 1280 || w === 480) {
                    // Only the list is on screen at 480, so the round goes from it to its own last stop.
                    const previous = w === 480 ? list.viewSwitch.current : findChild(win.parts.sidebar, "refreshAll")
                    keyClick(Qt.Key_Backtab, Qt.ShiftModifier)
                    verify(list.activeFocus)
                    keyClick(Qt.Key_Backtab, Qt.ShiftModifier)
                    compare(win.activeFocusItem, previous)
                    keyClick(Qt.Key_Tab)
                    verify(list.activeFocus)
                    keyClick(Qt.Key_Tab)
                    compare(win.activeFocusItem, input)
                }
            }
            keyClick("/")
            compare(list.searchText, "a/")
            keyClick(Qt.Key_Escape)
            verify(list.activeFocus && !list.searchOpen)
            keyClick(Qt.Key_Tab)
            compare(win.activeFocusItem.objectName, "openSearch")
            keyClick(Qt.Key_Tab)
            verify(list.viewSwitch.current.activeFocus)
            keyClick(Qt.Key_Backtab, Qt.ShiftModifier)
            compare(win.activeFocusItem.objectName, "openSearch")
        } finally {
            App.articles.searchQuery = ""
            windowsPreview = false
        }
    }

    function test_windowsSearchAfterWebsite() {
        const motion = App.settings.reduceMotion
        try {
            windowsPreview = true
            App.settings.reduceMotion = true
            const win = makeWin(1280, true)
            activate(win)
            const list = win.parts.list
            list.activate(0)
            keyClick(Qt.Key_F, Qt.ControlModifier)
            keyClick("a")
            const input = win.activeFocusItem
            win.focusPane(2)
            keyClick(Qt.Key_Right)
            verify(win.browserOpen && win.focusedPane === 3)
            mouseClick(input)
            verify(input.activeFocus && win.typing)
            win.width = 480
            tryCompare(win, "mode", 1)
            keyClick("/")
            compare(list.searchText, "a/")
            compare(win.focusedPane, 2)
            compare(win.activeFocusItem, input)
            keyClick(Qt.Key_Escape)
            verify(!list.searchOpen && list.activeFocus && win.browserOpen)
        } finally {
            App.settings.reduceMotion = motion
            App.articles.searchQuery = ""
            windowsPreview = false
        }
    }

    function test_windowsSearchFromOverlay() {
        const motion = App.settings.reduceMotion
        try {
            windowsPreview = true
            App.settings.reduceMotion = true
            const win = makeWin(900, true)
            activate(win)
            const list = win.parts.list
            const search = list.firstControl
            for (const command of ["click", "ctrl-f", "slash"]) {
                win.ensureFocusVisible(1)
                verify(win.overlayOpen && !list.enabled)
                if (command === "click") {
                    // The first click dismisses the overlay without activating the list underneath.
                    mouseClick(search)
                    verify(!win.overlayOpen && !list.searchOpen)
                    mouseClick(search)
                } else if (command === "ctrl-f") keyClick(Qt.Key_F, Qt.ControlModifier)
                else keyClick(Qt.Key_Slash)
                verify(list.enabled && !win.overlayOpen && win.typing && list.searchOpen, command)
                keyClick("a")
                const input = win.activeFocusItem
                win.ensureFocusVisible(1)
                verify(win.parts.sidebar.activeFocus && !input.activeFocus)
                keyClick(Qt.Key_F, Qt.ControlModifier)
                verify(input.activeFocus && list.enabled && !win.overlayOpen)
                compare(list.searchText, "a")
                keyClick(Qt.Key_Tab)
                keyClick(Qt.Key_Tab)
                verify(list.viewSwitch.current.activeFocus)
                keyClick(Qt.Key_Backtab, Qt.ShiftModifier)
                compare(win.activeFocusItem.objectName, "closeSearch")
                keyClick(Qt.Key_Backtab, Qt.ShiftModifier)
                verify(input.activeFocus)
                keyClick(Qt.Key_Escape)
                verify(!list.searchOpen && list.activeFocus && !win.typing)
            }
        } finally {
            App.settings.reduceMotion = motion
            App.articles.searchQuery = ""
            windowsPreview = false
        }
    }

    function test_windowsCaptionHitTargets_data() {
        return [{tag: "wide", width: 844}, {tag: "narrow", width: 480}]
    }
    function test_windowsCaptionHitTargets(data) {
        const motion = App.settings.reduceMotion
        try {
            windowsPreview = true
            App.settings.reduceMotion = true
            const win = makeWin(data.width, true)
            activate(win)
            const list = win.parts.list
            function checkFrame(maximized) {
                const search = list.firstControl
                tryVerify(() => search.visible && search.enabled && search.width > 0)
                verify(within(search, list))
                compare(win.header.height, 0)
                verify(waitForPolish(win))
                const center = search.mapToItem(null, search.width / 2, search.height / 2)
                verify(!(win.flags & Qt.FramelessWindowHint))
                if (Qt.platform.os === "windows") {
                    const hits = TestSeed.captionHits(win, center)
                    compare(hits.maximized, maximized)
                    verify(hits.standardCaption)
                    for (const target of ["systemFrame", "minimize", "maximize", "close", "drag", "search"])
                        verify(hits[target], target + " at " + win.screen.devicePixelRatio + "x " + JSON.stringify(hits))
                    if (!maximized) verify(hits.resize)
                }
                return search
            }
            if (data.width === 480) {
                mouseClick(checkFrame(false))
                tryVerify(() => win.typing && list.searchOpen)
                keyClick("/")
                compare(list.searchText, "/")
                checkFrame(false)
                keyClick(Qt.Key_Escape)
                verify(list.activeFocus && !list.searchOpen)
                return
            }
            win.focusPane(3)
            mouseClick(checkFrame(false))
            tryVerify(() => list.searchOpen && win.typing && win.focusedPane === 2)
            keyClick("a")
            keyClick("/")
            const input = win.activeFocusItem
            if (Qt.platform.os === "windows") {
                win.showMaximized()
                tryCompare(win, "visibility", Window.Maximized)
                tryVerify(() => TestSeed.captionHits(win, input.mapToItem(null, 0, 0)).maximize)
                checkFrame(true)
                compare(win.activeFocusItem, input)
                compare(list.searchText, "a/")
                win.showNormal()
                tryCompare(win, "visibility", Window.Windowed)
                checkFrame(false)
                compare(win.activeFocusItem, input)
            }
            keyClick(Qt.Key_F, Qt.ControlModifier)
            compare(win.activeFocusItem, input)
            compare(input.selectedText, "a/")
            win.width = 480
            tryCompare(win, "width", 480)
            checkFrame(false)
            compare(win.activeFocusItem, input)
            compare(input.selectedText, "a/")
            win.width = 844
            tryCompare(win, "width", 844)
            checkFrame(false)
            compare(win.activeFocusItem, input)
            compare(input.selectedText, "a/")
            mouseClick(findChild(list, "exactSearch"))
            verify(App.articles.exactSearch && input.activeFocus)
            keyClick(Qt.Key_E, Qt.ControlModifier)
            verify(!App.articles.exactSearch)
            mouseClick(findChild(list, "closeSearch"))
            verify(list.activeFocus && !list.searchOpen && !win.typing)
            keyClick(Qt.Key_J)
            compare(win.currentArticleId, App.articles.articleIdAt(0))
        } finally {
            App.settings.reduceMotion = motion
            App.articles.exactSearch = false
            App.articles.searchQuery = ""
            windowsPreview = false
        }
    }

    function test_windowsSearchAcrossResize() {
        const motion = App.settings.reduceMotion
        try {
            windowsPreview = true
            App.settings.reduceMotion = true
            const win = makeWin(1280, true)
            activate(win)
            const list = win.parts.list
            const first = App.articles.articleIdAt(0)
            keyClick(Qt.Key_Slash)
            verify(list.searchOpen && win.typing)
            const input = win.activeFocusItem
            function activeSearchInputs(item = win.header ? win.header.parent : win.contentItem) {
                if (!item.visible || !item.enabled) return 0
                let count = item instanceof TextInput && item.Accessible.name === "Search" ? 1 : 0
                for (const child of item.children) count += activeSearchInputs(child)
                return count
            }
            for (const c of "trail/atlas") keyClick(c)
            keyClick(Qt.Key_E, Qt.ControlModifier)
            input.cursorPosition = 5
            for (const w of [1280, 1100, 1099, 700, 699, 480, 900, 700, 1280, 480]) {
                win.width = w
                tryCompare(win, "width", w)
                tryCompare(win, "mode", Style.modeFor(w))
                if (w === 900) verify(TestSeed.setTheme(false, 20))
                if (w === 1280 && Theme.textSize === 20) verify(TestSeed.setTheme(true, 12))
                verify(within(input, list))
                compare(win.header.height, 0)
                verify(waitForPolish(win))
                compare(win.parts.list.searchText, "trail/atlas")
                compare(App.articles.searchQuery, "trail/atlas")
                compare(App.articles.exactSearch, true)
                compare(activeSearchInputs(), 1)
                compare(win.activeFocusItem, input)
                compare(input.cursorPosition, 5)
                compare(win.focusedPane, 2)
                verify(list.enabled && input.visible && input.enabled && input.width > 40)
                verify(input.mapToItem(list, 0, 0).y >= 0)
                keyClick("/")
                compare(list.searchText, "trail//atlas")
                keyClick(Qt.Key_Backspace)
            }
            keyClick(Qt.Key_Escape)
            verify(!list.searchOpen && !win.typing && list.activeFocus)
            compare(activeSearchInputs(), 0)
            compare(win.visiblePanes(), [2])
            compare(App.articles.searchQuery, "")
            keyClick(Qt.Key_J)
            compare(win.currentArticleId, first)
            compare(win.focusedPane, 3)
        } finally {
            App.settings.reduceMotion = motion
            App.articles.exactSearch = false
            App.articles.searchQuery = ""
            TestSeed.setTheme(true, 12)
            windowsPreview = false
        }
    }

    function test_searchFocusSurvivesResize() {
        checkSearchResize([1100, 1099, 900, 700, 699, 480, 1280], false)
    }

    // At a simulated half scale a native pixel represents two logical pixels.
    // Exercise both sides of each boundary independently of the exact-width test.
    function test_searchFocusAtAdjacentWidths() {
        checkSearchResize([1100, 1098, 900, 700, 698, 480, 1280], true)
    }

    function checkSearchResize(widths, useCtrlF) {
        const win = makeWin(480, true)
        activate(win)
        const first = App.articles.articleIdAt(0)
        const second = App.articles.articleIdAt(1)
        win.parts.list.activate(0)
        win.width = 1280
        tryCompare(win, "mode", 3)
        readers.waitForDocument(win.parts.view)
        if (useCtrlF) keyClick(Qt.Key_F, Qt.ControlModifier)
        else keyClick(Qt.Key_Slash)
        tryVerify(() => win.active && win.typing)
        keyClick(Qt.Key_A)
        let query = "a"
        compare(win.parts.list.searchText, query)
        const input = win.activeFocusItem
        keyClick(Qt.Key_E, Qt.ControlModifier)
        for (const width of widths) {
            resizeReader(win, width)
            verify(input.activeFocus && win.visiblePanes().includes(2))
            verify(App.articles.exactSearch)
            compare(win.parts.list.searchText, query)
            keyClick(Qt.Key_B)
            query += "b"
            compare(win.parts.list.searchText, query)
        }
        keyClick(Qt.Key_E, Qt.ControlModifier)
        const exact = findChild(win.parts.list, "exactSearch")
        const initial = App.articles.exactSearch
        exact.Accessible.toggleAction()
        compare(App.articles.exactSearch, !initial)
        exact.Accessible.toggleAction()
        compare(App.articles.exactSearch, initial)
        keyClick(Qt.Key_Escape)
        verify(!win.typing)
        verify(win.parts.list.activeFocus)
        compare(win.currentArticleId, first)
        compare(win.parts.list.currentArticleId, first)
        keyClick(Qt.Key_J)
        compare(win.currentArticleId, second)
        compare(win.parts.list.currentArticleId, second)
    }

    function test_searchEscapeRestoresVisibleList() {
        const win = makeWin(480, true)
        activate(win)
        const list = win.parts.list
        keyClick(Qt.Key_Slash)
        verify(win.typing)
        list.searchText = "Alpha"
        tryVerify(() => App.articles.count > 0)
        list.activate(0)
        compare(win.visiblePanes(), [3])
        verify(list.searchOpen)
        keyClick(Qt.Key_Escape)
        verify(!list.searchOpen)
        compare(win.visiblePanes(), [2])
        verify(list.activeFocus)
        keyClick(Qt.Key_Tab)
        verify(within(win.activeFocusItem, list) || win.activeFocusItem === list.firstControl)
    }

    function test_accessiblePressRespectsModalLayers() {
        const win = makeWin(1280, true)
        activate(win)
        const unread = win.parts.list.viewSwitch.unread
        const settings = win.parts.settings
        const close = findItem(settings, c => c.label === "Close (Esc)", "children")
        settings.show()
        chooseServer(win, true)
        const cancel = findItem(win.contentItem, c => c.visible && c.label === "Cancel (Esc)", "children")
        verify(cancel && close)
        close.Accessible.pressAction()
        verify(settings.open)
        unread.Accessible.pressAction()
        compare(App.viewMode, 0)
        cancel.Accessible.pressAction()
        tryVerify(() => settings.activeFocus)
        unread.Accessible.pressAction()
        compare(App.viewMode, 0)
        for (const name of ["openSettings", "addSubscription", "refreshAll", "openSearch"]) {
            const action = findChild(win.contentItem, name) || findChild(win.header, name)
            verify(!action.enabled)
            action.Accessible.pressAction()
            verify(settings.open && !win.parts.list.searchOpen)
        }
        close.Accessible.pressAction()
        tryVerify(() => !win.modal && win.parts.list.activeFocus)
        unread.Accessible.pressAction()
        compare(App.viewMode, 1)
    }
    // L3: the Banner (z 40) drew above every modal, whose z only ordered them inside their container.
    function test_modalsDrawAboveTheBanner_data() {
        return [{tag: "host"}, {tag: "windows", windows: true}]
    }
    function test_modalsDrawAboveTheBanner(data) {
        try {
            if (data.windows) windowsPreview = true
            const win = makeWin(1400, true)
            const p = win.parts
            verify(p.settings.parent.z > win.banner.z)
            p.settings.show()
            win.banner.show("Sign-in expired for X", "Sign in again")
            tryCompare(win.banner, "y", 0)
            tryCompare(p.settings, "opacity", 1)
            // Use one point in the composited window. Cropping the content
            // item at logical bounds can sample the header on HiDPI screens.
            const sample = win.banner.mapToItem(null, win.banner.width / 2, 10)
            tryVerify(() => Qt.colorEqual(TestSeed.windowPixel(win, sample), Theme.background))
            p.settings.close()
            tryCompare(p.settings, "visible", false)
            tryVerify(() => Qt.colorEqual(TestSeed.windowPixel(win, sample), win.banner.color))
            win.banner.hide()
        } finally {
            windowsPreview = false
        }
    }
    // QD-02: the confirm handler treated "no account pending" as "mark all read", so a second
    // accept (double click on Confirm) after removing an account marked the whole view read.
    function test_confirmRunsItsActionOnce() {
        const win = makeWin(1400)
        const before = App.unreadCountInView(3, 0)
        verify(before > 0)
        win.parts.settings.removeAccount(987654)                // no such account: removal is a no-op
        compare(win.confirmAction, "removeAccount")
        win.confirmDialog.accepted()
        win.confirmDialog.accepted()
        compare(win.confirmAction, "")
        compare(App.unreadCountInView(3, 0), before)
        win.confirmDialog.close()
    }
    function test_coveredListDoesNotMarkScrolledRows() {
        bulkFeed = TestSeed.addFeedWithUnread(401)
        App.selectView(5, bulkFeed)
        const account = App.articles.accountIdAt(0)
        const before = App.markReadOnScroll(account)
        try {
            App.setMarkReadOnScroll(account, true)
            const win = makeWin(420, true)
            win.ensureFocusVisible(3)
            compare(win.visiblePanes(), [3])
            const lv = win.parts.list.children.find(c => c.model === App.articles)
            wait(600)
            lv.contentY = lv.originY + 50 * Style.rowHeight
            wait(600)
            compare(App.unreadCountInView(5, bulkFeed), 401)
            win.ensureFocusVisible(2)
            win.parts.settings.show()
            wait(600)
            lv.contentY = lv.originY + 100 * Style.rowHeight
            wait(600)
            compare(App.unreadCountInView(5, bulkFeed), 401)
            win.parts.settings.close()
        } finally {
            App.setMarkReadOnScroll(account, before)
        }
    }
    function test_undoToast_data() { return test_mixedConfirmation_data() }
    function test_undoToast(data) {
        const win = makeWin(480, true)
        activate(win)
        try {
            verify(TestSeed.setTheme(data.dark, data.size))
            bulkFeed = TestSeed.addFeedWithUnread(51)
            App.selectView(5, bulkFeed)
            keyClick(Qt.Key_A)
            keyClick(Qt.Key_Return)
            compare(App.unreadCountInView(5, bulkFeed), 0)
            const undo = findChild(win.contentItem, "undoMarkRead")
            verify(undo)
            tryVerify(() => undo.visible && undo.enabled)
            wait(Style.d(Style.toast) + 50)
            const pos = undo.mapToItem(win.contentItem, 0, 0)
            verify(pos.x >= 0 && pos.x + undo.width <= win.width)
            mouseClick(undo)
            compare(App.unreadCountInView(5, bulkFeed), 51)
            verify(!undo.enabled)
            keyClick(Qt.Key_J)
            compare(win.currentArticleId, App.articles.articleIdAt(0))
        } finally {
            TestSeed.setTheme(true, 12)
        }
    }
    function test_undoTargetsOnlyLatestMarkAfterClear() {
        const win = makeWin(900, true)
        activate(win)
        keyClick(Qt.Key_A)
        keyClick(Qt.Key_Return)
        const undo = findChild(win.contentItem, "undoMarkRead")
        tryVerify(() => undo.visible && undo.enabled)
        wait(Style.d(Style.toast) + 50)
        mousePress(undo)
        bulkFeed = TestSeed.addFeedWithUnread(4)
        App.selectView(5, bulkFeed)
        keyClick(Qt.Key_A)
        keyClick(Qt.Key_Return)
        mouseRelease(undo)
        compare(App.unreadCountInView(5, bulkFeed), 0)
        keyClick(Qt.Key_C)
        tryCompare(App.articles, "count", 0)
        keyClick(Qt.Key_Z, Qt.ControlModifier)
        tryCompare(App.articles, "count", 4)
        compare(App.unreadCountInView(5, bulkFeed), 4)
        keyClick(Qt.Key_Z, Qt.ControlModifier)
        App.selectView(3, 0)
        compare(App.unreadCountInView(3, 0), 4)
    }
    function test_undoRetryReplacesFailure() {
        const win = makeWin(900, true)
        activate(win)
        keyClick(Qt.Key_A)
        keyClick(Qt.Key_Return)
        const undo = findChild(win.contentItem, "undoMarkRead")
        const toast = undo.parent.parent
        App.markReadUndoFailed()
        verify(toast.text.includes("Try again"))
        verify(undo.enabled)
        keyClick(Qt.Key_Z, Qt.ControlModifier)
        compare(App.unreadCountInView(3, 0), 4)
        wait(Style.d(Style.toast) + 50)
        verify(!toast.shown)
    }
    function test_undoMarkReadDefersToSearch() {
        const win = makeWin(900, true)
        activate(win)
        compare(App.unreadCountInView(3, 0), 4)
        keyClick(Qt.Key_A)
        keyClick(Qt.Key_Return)
        compare(App.unreadCountInView(3, 0), 0)
        keyClick(Qt.Key_Slash)
        keyClick(Qt.Key_A)
        compare(App.articles.searchQuery, "a")
        keyClick(Qt.Key_Z, Qt.ControlModifier)
        compare(App.articles.searchQuery, "")
        compare(App.unreadCountInView(3, 0), 0)
        keyClick(Qt.Key_Escape)
        verify(win.keysEnabled)
        keyClick(Qt.Key_Z, Qt.ControlModifier)
        compare(App.unreadCountInView(3, 0), 4)
    }
    function test_markAllReadRefreshesOpenArticleOnce() {
        const win = makeWin(1400)
        bulkFeed = TestSeed.addFeedWithUnread(1201)
        App.selectView(5, bulkFeed)
        for (let i = 0; i < 6; ++i) App.articles.ensureRow(App.articles.count)
        compare(App.articles.count, 1201)
        win.parts.list.activate(2)
        const spy = createTemporaryQmlObject('import QtTest; SignalSpy { }', tc)
        spy.target = win.parts.view
        spy.signalName = "infoChanged"
        win.markAllRead()
        win.answerMarkAll(true)
        compare(App.unreadCountInView(5, bulkFeed), 0)
        compare(spy.count, 1)
    }
    function test_markAllReadConfirmationExcludesNewArrivals() {
        const win = makeWin(1400)
        bulkFeed = TestSeed.addFeedWithUnread(60)
        App.selectView(5, bulkFeed)
        win.markAllRead()
        compare(win.parts.list.markAllQuestion.count, 60)
        TestSeed.addFeedWithUnread(61) // same fetch timestamp, different IDs
        win.answerMarkAll(true)
        compare(App.unreadCountInView(5, bulkFeed), 1)
        compare(App.articles.data(App.articles.index(0, 0), Qt.UserRole + 2), "Bulk 60")
        verify(!App.articles.isReadAt(0))
    }
    // RILL-145: the button, A and the menu only ask. Enter marks what was counted, Escape nothing.
    function test_markAllReadAlwaysAsks_data() {
        return [{tag: "key"}, {tag: "button"}, {tag: "focused button"}, {tag: "menu"}]
    }
    function test_markAllReadAlwaysAsks(data) {
        const win = makeWin(1400, true)
        const list = win.parts.list, question = list.markAllQuestion, button = list.markAllButton
        activate(win)
        tryCompare(button, "visible", true)
        verify(button.label.includes("(A)"))
        list.activate(1)
        list.activate(2)
        const unread = App.unreadCountInView(3, 0)
        const start = () => {
            if (data.tag === "key") keyClick(Qt.Key_A)
            else if (data.tag === "button") mouseClick(button)
            else if (data.tag === "focused button") { button.forceActiveFocus(Qt.TabFocusReason); keyClick(Qt.Key_Return) }
            else menuItem(win, "Article", "Mark All as Read…").run()
        }
        start()
        verify(question.open && question.activeFocus && !win.modal)
        compare(question.count, unread)
        verify(!button.visible && !findChild(list, "openSearch").visible)
        compare(App.unreadCountInView(3, 0), unread)
        keyClick(Qt.Key_Escape)
        verify(!question.open)
        compare(App.unreadCountInView(3, 0), unread)
        verify(data.tag === "focused button" ? button.activeFocus : list.activeFocus)

        start()
        if (data.tag === "focused button") wait(1050)       // see test_markAllReadIgnoresSlips
        keyClick(Qt.Key_Return)
        verify(!question.open)
        compare(App.unreadCountInView(3, 0), 0)
        tryCompare(button, "visible", false)
        verify(list.activeFocus)
        keyClick(Qt.Key_J)
        compare(win.currentArticleId, App.articles.articleIdAt(3))
        keyClick(Qt.Key_Z, Qt.ControlModifier)
        compare(App.unreadCountInView(3, 0), unread)
        tryCompare(button, "visible", true)
    }
    function test_markAllReadAsksForOneArticle() {
        const win = makeWin(1400, true)
        activate(win)
        for (let row = 1; row < App.articles.count; ++row) App.setRead(App.articles.articleIdAt(row), true)
        App.setRead(App.articles.articleIdAt(0), false)
        keyClick(Qt.Key_A)
        compare(win.parts.list.markAllQuestion.count, 1)
        compare(App.unreadCountInView(3, 0), 1)
        keyClick(Qt.Key_Return)
        compare(App.unreadCountInView(3, 0), 0)
        keyClick(Qt.Key_A)
        verify(!win.parts.list.markAllQuestion.open)
    }
    // Pressing A again, holding it or Enter, and double-clicking the button are slips too.
    function test_markAllReadIgnoresSlips() {
        const win = makeWin(1400, true)
        const list = win.parts.list, question = list.markAllQuestion, button = list.markAllButton
        activate(win)
        keyClick(Qt.Key_A)
        keyClick(Qt.Key_A)
        for (const letter of ["a", "ф"]) TestSeed.repeatA(letter)
        verify(question.open)
        TestSeed.repeatKey(Qt.Key_Return)
        verify(question.open)
        compare(App.unreadCountInView(3, 0), 4)
        keyClick(Qt.Key_Escape)
        // Enter pressed twice on the button, which is how the keyboard double-clicks.
        button.forceActiveFocus(Qt.TabFocusReason)
        keyClick(Qt.Key_Return)
        keyClick(Qt.Key_Return)
        verify(question.open)
        compare(App.unreadCountInView(3, 0), 4)
        keyClick(Qt.Key_Escape)
        verify(!question.open && button.activeFocus)
        win.focusPane(2)
        keyClick(Qt.Key_A)
        // Space goes on reading: with no article open, to the first one.
        keyClick(Qt.Key_Space)
        verify(!question.open)
        compare(win.currentArticleId, App.articles.articleIdAt(0))
        compare(App.unreadCountInView(3, 0), 3)

        tryCompare(button, "visible", true)
        mouseDoubleClickSequence(button)
        verify(question.open)
        compare(App.unreadCountInView(3, 0), 3)
        const confirm = findChild(question, "confirmMarkAll")
        // Nor does a slower second click in the same place, from someone who was after Search beside it.
        wait(Application.styleHints.mouseDoubleClickInterval + 50)
        mouseClick(question, button.x + button.width / 2, question.height / 2)
        verify(question.open)
        compare(App.unreadCountInView(3, 0), 3)
        // Cancel needs no such wait.
        mouseClick(findChild(question, "cancelMarkAll"))
        verify(!question.open)
        mouseClick(button)
        wait(1050)
        mouseClick(confirm)
        verify(!question.open)
        compare(App.unreadCountInView(3, 0), 0)
    }
    // Another key takes the question back and does what it always does.
    function test_otherKeysTakeTheQuestionBack() {
        const win = makeWin(1400, true)
        const list = win.parts.list, question = list.markAllQuestion
        activate(win)
        list.activate(0)
        for (const pane of [2, 3]) {
            win.focusPane(pane)
            const row = list.currentIndex
            keyClick(Qt.Key_A)
            verify(question.open)
            keyClick(Qt.Key_J)
            verify(!question.open)
            compare(list.currentIndex, row + 1)
            compare(win.focusedPane, pane)
        }
        // The next Enter must not find an old question.
        keyClick(Qt.Key_Return)
        verify(App.unreadCountInView(3, 0) > 0)
        keyClick(Qt.Key_A)
        keyClick(Qt.Key_Slash)
        verify(!question.open && win.typing)
        keyClick(Qt.Key_Escape)
        keyClick(Qt.Key_A)
        keyClick(Qt.Key_N, Qt.ControlModifier)
        verify(!question.open && win.modal)
        keyClick(Qt.Key_Escape)
        verify(App.unreadCountInView(3, 0) > 0)
    }
    function test_questionButtonsFromTheKeyboard() {
        const win = makeWin(1400, true)
        const list = win.parts.list, question = list.markAllQuestion
        const cancel = findChild(question, "cancelMarkAll"), confirm = findChild(question, "confirmMarkAll")
        activate(win)
        verify(question.Accessible.name.length > 0)
        keyClick(Qt.Key_A)
        compare(question.Accessible.name, "Mark 4 unread articles as read?")
        keyClick(Qt.Key_Tab)
        verify(cancel.activeFocus)
        keyClick(Qt.Key_Tab)
        verify(confirm.activeFocus)
        keyClick(Qt.Key_Tab)
        verify(cancel.activeFocus)
        keyClick(Qt.Key_Tab, Qt.ShiftModifier)
        verify(confirm.activeFocus)
        keyClick(Qt.Key_Left)
        verify(cancel.activeFocus)
        keyClick(Qt.Key_Return)                    // Cancel has the focus, so Enter is its own
        verify(!question.open && list.activeFocus)
        compare(App.unreadCountInView(3, 0), 4)
        keyClick(Qt.Key_A)
        keyClick(Qt.Key_Right)
        verify(confirm.activeFocus)
        keyClick(Qt.Key_J)
        verify(!question.open)
        keyClick(Qt.Key_A)
        keyClick(Qt.Key_Right)
        keyClick(Qt.Key_Space)
        verify(!question.open && list.activeFocus)
        compare(App.unreadCountInView(3, 0), 0)
    }
    function test_questionEndsWithItsView_data() {
        return [{tag: "view", leave: win => App.selectView(5, bulkFeed)},
                {tag: "mode", leave: win => keyClick(Qt.Key_2, Qt.ControlModifier)},
                {tag: "search", leave: win => App.articles.searchQuery = "one"},
                {tag: "account", leave: win => App.accountFilter = App.accountDetails(App.feedDetails(bulkFeed).accountId).id},
                {tag: "one column", leave: win => { win.focusedPane = 3; win.width = 480 }},
                {tag: "click", leave: win => mouseClick(win.parts.list, 100, 200)},
                {tag: "right click", leave: win => {
                    mouseClick(win.parts.list, 100, 200, Qt.RightButton)
                    verify(!win.menuOpen && win.parts.view.activeFocus)
                }},
                // Before the first frame of the fade, when the scrim is still fully transparent.
                {tag: "click at once", leave: win => {
                    win.parts.list.markAllQuestion.answered(false)
                    tryVerify(() => !win.parts.list.markAllQuestion.visible)
                    wait(300)
                    win.markAllRead()
                    mousePress(win.parts.list, 100, 200)
                    mouseRelease(win.parts.list, 100, 200)
                }},
                {tag: "sidebar menu", leave: win => {
                    const row = win.parts.sidebar.currentItem
                    mouseClick(row, 40, row.height / 2, Qt.RightButton)
                    tryVerify(() => win.menuOpen)
                    keyClick(Qt.Key_Escape)
                    tryVerify(() => !win.menuOpen)
                    tryVerify(() => win.parts.view.activeFocus)
                }},
                {tag: "settings", leave: win => win.parts.settings.show()}]
    }
    function test_questionEndsWithItsView(data) {
        const win = makeWin(1400, true)
        const question = win.parts.list.markAllQuestion
        activate(win)
        bulkFeed = TestSeed.addFeedWithUnread(3)
        try {
            win.parts.list.activate(0)
            win.focusPane(3)
            const unread = App.unreadCountInView(3, 0)
            keyClick(Qt.Key_A)
            verify(question.open)
            data.leave(win)
            tryCompare(question, "open", false)
            verify(win.activeFocusItem && !question.holds(win.activeFocusItem))
            question.answered(true)
            App.articles.searchQuery = ""
            App.accountFilter = 0
            App.viewMode = 0
            compare(App.confirmMarkAllRead(), 0)
            App.selectView(3, 0)
            compare(App.unreadCountInView(3, 0), unread)
        } finally {
            App.articles.searchQuery = ""
            App.accountFilter = 0
            App.viewMode = 0
        }
    }
    function test_markAllReadInASearch() {
        const win = makeWin(1400, true)
        const list = win.parts.list, question = list.markAllQuestion, button = list.markAllButton
        activate(win)
        keyClick(Qt.Key_Slash)
        list.searchText = "alpha"
        const found = App.unreadCountInView(3, 0)
        verify(found > 0 && found < 4)
        tryCompare(button, "visible", true)
        mouseClick(button)
        compare(question.count, found)
        keyClick(Qt.Key_Escape)
        verify(win.typing && list.searchOpen)
        compare(list.searchText, "alpha")
        // Typing on goes into the field, also with the letter that asks elsewhere.
        list.searchText = "alph"
        tryCompare(button, "visible", true)
        mouseClick(button)
        verify(question.open)
        keyClick(Qt.Key_A)
        verify(!question.open && win.typing)
        compare(list.searchText, "alpha")
        tryCompare(button, "visible", true)
        mouseClick(button)
        for (const key of [Qt.Key_NumLock, Qt.Key_VolumeDown]) keyClick(key)
        verify(question.open)
        keyClick(Qt.Key_Return)
        verify(win.typing)
        compare(App.unreadCountInView(3, 0), 0)
        tryCompare(button, "visible", false)
        list.closeSearch()
        compare(App.unreadCountInView(3, 0), 4 - found)
    }
    // Where the list is not on screen, the question comes in a dialog, for any number.
    function test_markAllReadAsksInADialogWithoutTheList() {
        const win = makeWin(480, true)
        activate(win)
        win.parts.list.activate(0)
        compare(win.visiblePanes(), [3])
        for (const count of [3, 1]) {
            keyClick(Qt.Key_A)
            verify(win.confirmDialog.open && !win.parts.list.markAllQuestion.open)
            compare(win.confirmAction, "markAllRead")
            verify(win.confirmDialog.message.includes(count === 1 ? "the unread article" : "3 unread articles"))
            compare(App.unreadCountInView(3, 0), count)
            keyClick(Qt.Key_Escape)
            for (let row = 1; row < App.articles.count; ++row) App.setRead(App.articles.articleIdAt(row), row > 1)
        }
        // rill open and a notification can change the view behind the dialog.
        const feed = App.articleDetails(App.articles.articleIdAt(1)).feedId
        keyClick(Qt.Key_A)
        App.selectView(5, feed)
        verify(!win.confirmDialog.open)
        compare(App.confirmMarkAllRead(), 0)
        App.selectView(3, 0)
        win.parts.list.activate(0)
        keyClick(Qt.Key_A)
        keyClick(Qt.Key_Return)
        compare(App.unreadCountInView(3, 0), 0)
        compare(win.focusedPane, 3)
    }
    // Highlights (RILL-55): H and Shift+H reach the open saved article; Escape closes the list and
    // the next key acts on the pane that had focus.
    function test_highlightKeysInTheWindow() {
        const win = makeWin(1400, true)
        activate(win)
        const saved = TestSeed.saveLink("https://saved.example/highlighted", "Highlight me")
        try {
            verify(TestSeed.setSavedContent(saved, "<p>Some words worth keeping.</p><p>More words after them.</p>"))
            const dialog = findItem(win.contentItem, c => c.objectName === "highlightsDialog", "children")
            const view = win.parts.view
            win.currentArticleId = saved
            win.focusPane(2)
            tryVerify(() => view.highlights !== null, 15000)
            // Nothing selected: H says how.
            const toasts = []
            const record = m => toasts.push(m)
            App.toast.connect(record)
            keyClick(Qt.Key_H)
            tryVerify(() => toasts.length === 1)
            App.toast.disconnect(record)
            verify(!dialog.open)
            // A selection: H highlights it.
            let web = null
            ;(function find(it) { for (let i = 0; i < it.children.length && !web; ++i) { const c = it.children[i]; if (typeof c.loadHtml === "function") web = c; else find(c) } })(view)
            let done = false
            web.runJavaScript("(function(){const r=document.createRange();r.selectNodeContents(document.querySelector('.rill-body p'));"
                              + "getSelection().removeAllRanges();getSelection().addRange(r);return true})()", WebEngineScript.ApplicationWorld, () => done = true)
            tryVerify(() => done)
            keyClick(Qt.Key_H)
            tryVerify(() => view.highlights !== null && view.highlights.length === 1, 5000)
            compare(view.highlights[0].quote, "Some words worth keeping.")
            verify(!dialog.open)
            // Shift+H lists it; Escape closes the list and focus goes back to the list pane.
            keyClick(Qt.Key_H, Qt.ShiftModifier)
            tryVerify(() => dialog.open)
            compare(dialog.ordered.length, 1)
            keyClick(Qt.Key_E)
            verify(dialog.editingId !== null)
            keyClick(Qt.Key_Escape)
            tryVerify(() => !dialog.open)
            compare(App.highlights(saved)[0].note, "")              // Esc saved nothing
            compare(win.focusedPane, 2)
            verify(win.parts.list.activeFocus)
        } finally {
            win.currentArticleId = 0
            TestSeed.clearReadLater()
        }
    }
    // Read Later tags (RILL-54): G edits the open saved article's tags; spelling and case variants
    // land on one tag, a suggestion is picked with the arrows, and each change shows in the header.
    function test_tagSavedArticleFromKeyboard() {
        const win = makeWin(1400, true)
        activate(win)
        const saved = TestSeed.saveLink("https://saved.example/tagged", "Tag me")
        const other = TestSeed.saveLink("https://saved.example/other", "Already tagged")
        try {
            App.tagArticle(other, "Languages")
            const dialog = findItem(win.contentItem, c => c.objectName === "tagsDialog", "children")
            let feedArticle = 0
            for (let row = 0; row < App.articles.count && !feedArticle; ++row)
                if (App.articleDetails(App.articles.articleIdAt(row)).saved === false) feedArticle = App.articles.articleIdAt(row)
            verify(feedArticle > 0)
            win.currentArticleId = feedArticle                         // a feed article: no tags
            win.focusPane(2)
            tryVerify(() => win.parts.view.info.id !== undefined)
            verify(win.parts.view.info.saved !== true)
            const toasts = []
            const record = m => toasts.push(m)
            App.toast.connect(record)
            keyClick(Qt.Key_G)
            App.toast.disconnect(record)
            verify(!dialog.open)
            compare(toasts.length, 1)                                    // says how, instead of nothing
            verify(toasts[0].indexOf("Read Later") >= 0)

            win.currentArticleId = saved
            tryCompare(win.parts.view.info, "saved", true)
            keyClick(Qt.Key_G)
            tryVerify(() => dialog.open)
            const input = findItem(dialog, c => c.objectName === "tagInput", "children")
            verify(input.inputFocused)
            keyClick(Qt.Key_Space); keyClick(Qt.Key_R); keyClick(Qt.Key_U); keyClick(Qt.Key_S); keyClick(Qt.Key_T); keyClick(Qt.Key_Space)
            keyClick(Qt.Key_Return)
            tryCompare(dialog.current, "length", 1)
            compare(dialog.current[0].label, "rust")
            compare(input.text, "")
            input.text = "RUST"
            keyClick(Qt.Key_Return)
            compare(dialog.current.length, 1)                            // the same tag, not a second one
            compare(App.tags().length, 2)
            // Up/Down picks a suggestion; Enter adds it.
            input.text = "lang"
            compare(dialog.suggestions.length, 1)
            keyClick(Qt.Key_Down)
            compare(dialog.picked, 0)
            keyClick(Qt.Key_Return)
            tryCompare(dialog.current, "length", 2)
            compare(App.tagDetails(App.articleTags(other)[0].id).items, 2)
            const tags = findItem(win.contentItem, c => c.objectName === "articleTags", "children")
            tryVerify(() => tags.visible && tags.text.indexOf("Languages, rust") >= 0)
            // A tag's remove button takes it off this article only.
            const remove = findItem(dialog, c => c.objectName === "removeTag" && c.label.indexOf("“Languages”") >= 0, "children")
            remove.clicked()
            tryCompare(dialog.current, "length", 1)
            compare(App.articleTags(other).length, 1)
            verify(input.inputFocused)
            input.text = "   "
            keyClick(Qt.Key_Return)
            compare(dialog.current.length, 1)
            // The longest name fits the editor: its chip is cut short and the remove button stays in reach.
            input.text = "x".repeat(64)
            keyClick(Qt.Key_Return)
            tryCompare(dialog.current, "length", 2)
            const longChip = findItem(dialog, c => c.objectName === "tagChip" && c.label.length === 64, "children")
            const flow = longChip.parent
            verify(longChip.width <= flow.width)
            const longRemove = findItem(longChip, c => c.objectName === "removeTag", "children")
            verify(longRemove.mapToItem(flow, 0, 0).x + longRemove.width <= flow.width + 0.5)
            longRemove.clicked()
            tryCompare(dialog.current, "length", 1)
            keyClick(Qt.Key_Escape)
            tryVerify(() => !dialog.open)
            compare(win.focusedPane, 2)
            verify(win.parts.list.activeFocus)
            compare(App.articleDetails(saved).tags, ["rust"])
        } finally {
            win.currentArticleId = 0
            TestSeed.clearReadLater()
        }
    }
    function findItem(it, pred, prop) {
        if (pred(it)) return it
        const ch = it[prop || "children"] || []
        for (let i = 0; i < ch.length; ++i) { const r = findItem(ch[i], pred, prop); if (r) return r }
        return null
    }
    function within(it, ancestor) { for (; it; it = it.parent) if (it === ancestor) return true; return false }
    function texts(root, name) {
        const out = []
        ;(function walk(it) { if (it.objectName === name) out.push(it.text); for (let i = 0; i < it.children.length; ++i) walk(it.children[i]) })(root)
        return out
    }
    // Down/Up do what J/K do in the accounts, sidebar and list panes (the article pane scrolls instead).
    function test_arrowsMoveLikeJK() {
        const win = makeWin(1400, true)
        activate(win)
        const p = win.parts
        keyClick(Qt.Key_Down); compare(win.currentArticleId, App.articles.articleIdAt(0))
        keyClick(Qt.Key_Down); compare(win.currentArticleId, App.articles.articleIdAt(1))
        keyClick(Qt.Key_Up);   compare(win.currentArticleId, App.articles.articleIdAt(0))
        keyClick(Qt.Key_J);    const afterJ = win.currentArticleId
        keyClick(Qt.Key_Up);   keyClick(Qt.Key_Down); compare(win.currentArticleId, afterJ)
        win.focusPane(3)                                        // the article view: J/K still step articles
        keyClick(Qt.Key_J); compare(win.currentArticleId, App.articles.articleIdAt(2))
        keyClick(Qt.Key_K); compare(win.currentArticleId, App.articles.articleIdAt(1))
        win.focusPane(1)                                        // the sidebar: next / previous row
        const start = p.sidebar.currentRow
        keyClick(Qt.Key_Down); compare(p.sidebar.currentRow, App.sidebar.nextSelectableRow(start, 1))
        const viaArrow = p.sidebar.currentRow
        keyClick(Qt.Key_Up);   compare(p.sidebar.currentRow, start)
        keyClick(Qt.Key_J);    compare(p.sidebar.currentRow, viaArrow)
        keyClick(Qt.Key_K)
        compare(win.focusedPane, 1)                             // three-pane: browsing keeps focus in the sidebar
        win.toggleAccounts(); compare(win.focusedPane, 0)       // accounts: next / previous account
        const acc = p.accounts.currentRow
        keyClick(Qt.Key_Down); compare(p.accounts.currentRow, acc + 1)
        keyClick(Qt.Key_Up);   compare(p.accounts.currentRow, acc)
        win.toggleAccounts()
    }
    // Down/Up with the article pane focused scroll the article a line; they used to step the list
    // behind it while the article pane stayed highlighted.
    SignalSpy { id: lineSpy; signalName: "linesScrolled" }
    function test_arrowsScrollTheArticlePane() {
        const win = makeWin(1400, true)
        activate(win)
        const p = win.parts
        keyClick(Qt.Key_Down); keyClick(Qt.Key_Down)
        const id = win.currentArticleId; compare(id, App.articles.articleIdAt(1))
        lineSpy.clear(); lineSpy.target = p.view
        keyClick(Qt.Key_Return); compare(win.focusedPane, 3)                             // the rendered article (Right opens the web page)
        verify(!win.browserOpen)
        keyClick(Qt.Key_Down); keyClick(Qt.Key_Down); keyClick(Qt.Key_Up)
        compare(win.currentArticleId, id); compare(p.list.currentArticleId, id)
        compare(win.focusedPane, 3); verify(p.view.paneFocused)
        compare(lineSpy.count, 3)
        compare(lineSpy.signalArguments[0][0], 1); compare(lineSpy.signalArguments[2][0], -1)
        keyClick(Qt.Key_J); compare(win.currentArticleId, App.articles.articleIdAt(2))    // J/K still step articles
        compare(lineSpy.count, 3)
        keyClick(Qt.Key_Left); keyClick(Qt.Key_Down)                                      // back in the list: Down steps again
        compare(win.currentArticleId, App.articles.articleIdAt(3)); compare(lineSpy.count, 3)
    }
    // A click hands the article's web view focus (clicks in cross-site frames need it); Rill's
    // keys must still act on Rill, not the page.
    function test_keysStillWorkWithTheArticleViewFocused() {
        const win = makeWin(1400, true)
        activate(win)
        const p = win.parts
        keyClick(Qt.Key_Down)
        keyClick(Qt.Key_Return); compare(win.focusedPane, 3)
        const web = findItem(p.view, c => typeof c.loadHtml === "function", "children")
        verify(web); verify(web.activeFocusOnPress)
        web.forceActiveFocus(); tryVerify(() => web.activeFocus)
        lineSpy.clear(); lineSpy.target = p.view
        keyClick(Qt.Key_Down); compare(lineSpy.count, 1)
        const id = win.currentArticleId
        keyClick(Qt.Key_J); compare(win.currentArticleId, App.articles.articleIdAt(1)); verify(win.currentArticleId !== id)
        keyClick(Qt.Key_Left); compare(win.focusedPane, 2)
    }
    function test_arrowsAreInertWhileTypingInADialogOrAMenu() {
        const win = makeWin(1400, true)
        activate(win)
        const p = win.parts
        keyClick(Qt.Key_Down); const id = win.currentArticleId; verify(id > 0)
        keyClick(Qt.Key_Slash); verify(win.typing)             // the search field
        keyClick(Qt.Key_Down); keyClick(Qt.Key_Right); compare(win.currentArticleId, id); compare(win.focusedPane, 2)
        keyClick(Qt.Key_Escape); verify(!win.typing)
        win.confirmDialog.show()
        keyClick(Qt.Key_Down); keyClick(Qt.Key_Left); compare(win.currentArticleId, id); compare(win.focusedPane, 2)
        win.confirmDialog.close()
        const menu = findItem(p.sidebar, c => c.editable !== undefined && c.isFeed !== undefined, "data")
        menu.isFeed = true; menu.popup(10, 10); tryVerify(() => p.sidebar.menuOpen)
        keyClick(Qt.Key_Down); keyClick(Qt.Key_Left); compare(win.currentArticleId, id); compare(win.focusedPane, 2)
        menu.close(); tryVerify(() => !p.sidebar.menuOpen)
        keyClick(Qt.Key_Down); compare(win.currentArticleId, App.articles.articleIdAt(1))
    }
    function test_questionMarkTogglesTheShortcutsPopup() {
        const win = makeWin(1400, true)
        activate(win)
        const dlg = win.shortcutsDialog
        verify(!dlg.open)
        keyClick(Qt.Key_Question, Qt.ShiftModifier); verify(dlg.open)      // Shift+/ on most layouts
        verify(win.modal)
        keyClick(Qt.Key_Down); compare(win.currentArticleId, 0)            // arrows don't reach the panes behind it
        keyClick(Qt.Key_Question, Qt.ShiftModifier); verify(!dlg.open)
        keyClick(Qt.Key_Question); verify(dlg.open)
        keyClick(Qt.Key_Escape); verify(!dlg.open)
        compare(win.focusedPane, 2)
        keyClick(Qt.Key_Question); verify(dlg.open)
        mouseClick(win.contentItem, 5, 5); verify(!dlg.open)               // a click outside the card
        keyClick(Qt.Key_Slash); verify(win.typing)
        keyClick(Qt.Key_Question, Qt.ShiftModifier); verify(!dlg.open)    // typed into the search field instead
        compare(win.parts.list.searchText, "?")
        keyClick(Qt.Key_Escape)
        win.parts.settings.show()
        keyClick(Qt.Key_Question); verify(dlg.open)                       // above Settings too
        keyClick(Qt.Key_Escape); verify(!dlg.open); verify(win.parts.settings.open)
        win.parts.settings.close()
    }
    function test_keyboardHelpScrollsAboveSettings() {
        try {
            verify(TestSeed.setTheme(true, 20))
            const win = makeWin(480, true)
            win.height = 400
            activate(win)
            const page = win.parts.settings
            page.show()
            keyClick(Qt.Key_Tab)
            const opener = win.activeFocusItem
            keyClick(Qt.Key_Question)
            const help = win.shortcutsDialog
            tryCompare(help, "opacity", 1)
            const scroll = findChild(help, "dialogContent")
            verify(scroll)
            const headings = KeyMap.groups.map(group => group.title)
            compare(texts(help, "shortcutGroup"), headings)
            compare(texts(page, "shortcutGroup"), headings)
            // Each copy is readable on its own background.
            for (const [host, surface] of [[help, Theme.darkBackground], [page, Theme.background]])
                verify(Qt.colorEqual(findChild(host, "shortcutAction").surface, surface))
            const settingsY = findChild(page, "settingsContent").contentY
            keyClick(Qt.Key_PageDown)
            verify(scroll.contentY > 0)
            keyClick(Qt.Key_Home)
            compare(scroll.contentY, 0)
            keyClick(Qt.Key_Tab)
            const close = win.activeFocusItem
            compare(close.glyph, "Close")
            compare(scroll.contentY, 0) // reaching Close must not lose the place in the list
            verify(close.mapToItem(help, 0, 0).y >= 0 && close.mapToItem(help, 0, close.height).y <= help.height)
            keyClick(Qt.Key_End)
            verify(scroll.contentY >= scroll.contentHeight - scroll.height - 1)
            verify(close.activeFocus)
            keyClick(Qt.Key_Backtab)
            verify(close.activeFocus)
            keyClick(Qt.Key_Return)
            verify(!help.open && page.open && opener.activeFocus)
            compare(findChild(page, "settingsContent").contentY, settingsY)
            keyClick(Qt.Key_Escape)
            verify(win.parts.list.activeFocus)
        } finally {
            TestSeed.setTheme(true, 12)
        }
    }
    function test_shortcutsPopupAndSettingsListTheSameBindings() {
        const win = makeWin(1400)
        let expected = []
        for (const g of KeyMap.groups) expected = expected.concat(g.keys.map(k => KeyMap.label(k[0])))
        verify(expected.indexOf("?") >= 0)
        verify(expected.indexOf(KeyMap.label("Ctrl+1 / Ctrl+2 / Ctrl+3")) >= 0)
        verify(expected.indexOf("J / K or Down / Up") >= 0)
        win.shortcutsDialog.show()
        compare(texts(win.shortcutsDialog, "shortcutKey"), expected)
        win.shortcutsDialog.close()
        compare(texts(win.parts.settings, "shortcutKey"), expected)
    }
    property string shortcutsProfile: ""
    Binding { target: Style.desktop; property: "platform"; value: tc.shortcutsProfile; when: tc.shortcutsProfile !== "" }
    function test_shortcutsFitTheWindow_data() {
        const rows = []
        for (const profile of ["omarchy", "macos", "windows"])
            for (const [width, height, size, columns] of [[1280, 800, 12, 3], [900, 800, 12, 2], [480, 400, 12, 1], [480, 400, 20, 1]])
                rows.push({tag: profile + " " + width + " at " + size, profile, width, height, size, columns})
        return rows
    }
    function test_shortcutsFitTheWindow(data) {
        try {
            shortcutsProfile = data.profile
            verify(TestSeed.setTheme(true, data.size))
            const win = makeWin(data.width, true)
            win.height = data.height
            activate(win)
            const help = win.shortcutsDialog
            // The platform toolbars take some of the window's height.
            tryVerify(() => win.height === data.height && help.width === data.width && help.height <= data.height)
            help.show()
            tryCompare(help, "opacity", 1)
            waitForPolish(win)
            const scroll = findChild(help, "dialogContent")
            // A wide window shows every shortcut at once in the platform's own font. Here another platform's
            // profile gets this machine's font, and its height decides whether the list fits.
            const own = data.profile === (Qt.platform.os === "osx" ? "macos" : Qt.platform.os === "windows" ? "windows" : "omarchy")
            if (data.columns === 3 && own) verify(scroll.contentHeight <= scroll.height, scroll.contentHeight + " > " + scroll.height)
            const lefts = new Set()
            let rows = 0
            ;(function walk(item) {
                if (item.objectName === "shortcutRow") {
                    ++rows
                    const keys = findChild(item, "shortcutKey")
                    const action = findChild(item, "shortcutAction")
                    lefts.add(Math.round(item.mapToItem(scroll, 0, 0).x))
                    verify(keys.x >= 0 && keys.x + keys.width <= item.width + 1, keys.text + " is clipped")
                    verify(item.mapToItem(scroll, item.width, 0).x <= scroll.width + 1)
                    verify(action.width >= Style.fit(96) && !action.truncated && action.contentWidth <= action.width + 1, action.text)
                    verify(action.x + action.width <= keys.x || action.y + action.height <= keys.y, keys.text + " overlaps")
                    verify(Math.max(action.y + action.height, keys.y + keys.height) <= item.height)
                    compare(item.Accessible.name, keys.text + ": " + action.text)
                }
                for (const child of item.children) walk(child)
            })(help)
            compare(rows, KeyMap.groups.reduce((n, group) => n + group.keys.length, 0))
            compare(lefts.size, data.columns)
            keyClick(Qt.Key_End)
            verify(scroll.contentY >= scroll.contentHeight - scroll.height - 1)
        } finally {
            shortcutsProfile = ""
            TestSeed.setTheme(true, 12)
        }
    }
    // The separators stay outside the key caps, including beside the / key itself.
    function test_shortcutKeyCaps() {
        const win = makeWin(1280)
        win.shortcutsDialog.show()
        const caps = {}
        ;(function walk(item) {
            if (item.objectName === "shortcutKey")
                caps[item.text] = Array.from(item.children).filter(c => c.isKey).map(c => c.modelData)
            for (const child of item.children) walk(child)
        })(win.shortcutsDialog)
        const search = KeyMap.label("/ or Ctrl+F")
        compare(caps[search], ["/", KeyMap.label("Ctrl+F")])
        compare(caps["J / K or Down / Up"], ["J", "K", "Down", "Up"])
        compare(caps["?"], ["?"])
        win.shortcutsDialog.close()
    }
    // The Starred / Unread / All switch under the list, by click and by Ctrl+1/2/3.
    function test_viewSwitchSetsTheMode() {
        App.selectView(5, App.articleDetails(App.articles.articleIdAt(0)).feedId)
        const win = makeWin(1400, true)
        activate(win)
        compare(App.viewKind, 3)                                // the app opens on the top row
        const sw = win.parts.list.viewSwitch
        verify(sw.visible); verify(sw.height > 0)
        compare(sw.all.active, true)
        compare(sw.all.Accessible.role, Accessible.RadioButton)
        verify(sw.all.Accessible.checked)
        const title = () => App.sidebar.data(App.sidebar.index(0, 0), Qt.UserRole + 2)
        mouseClick(sw.unread)
        compare(App.viewMode, 1); compare(App.articles.count, 4); compare(title(), "All Unread")
        verify(sw.unread.active); verify(!sw.all.active)
        verify(sw.unread.Accessible.checked && !sw.all.Accessible.checked)
        mouseClick(sw.starred)
        compare(App.viewMode, 2); compare(App.articles.count, 0); compare(title(), "All Starred")
        mouseClick(sw.all)
        compare(App.viewMode, 0); compare(App.articles.count, 5); compare(title(), "All Articles")
        keyClick(Qt.Key_1, Qt.ControlModifier); compare(App.viewMode, 2)
        keyClick(Qt.Key_2, Qt.ControlModifier); compare(App.viewMode, 1)
        keyClick(Qt.Key_3, Qt.ControlModifier); compare(App.viewMode, 0)
        compare(App.settings.viewMode, 0)
    }
    // Startup: the top row of the remembered mode, highlighted, whether or not App was already there.
    function test_viewSwitchOpensOnTheHighlightedTopRow() {
        let win = makeWin(1400)
        compare(App.viewKind, 3); compare(win.parts.sidebar.currentRow, App.sidebar.rowForView(3, 0))
        App.viewMode = 1
        App.selectView(5, App.articleDetails(App.articles.articleIdAt(0)).feedId)
        win = makeWin(1400)
        compare(App.viewKind, 3); compare(App.viewMode, 1)
        compare(win.parts.sidebar.currentRow, App.sidebar.rowForView(3, 0))
        compare(App.sidebar.data(App.sidebar.index(win.parts.sidebar.currentRow, 0), Qt.UserRole + 2), "All Unread")
    }
    function test_viewSwitchKeepsAnOpenSearch() {
        const win = makeWin(1400, true)
        activate(win)
        keyClick(Qt.Key_Slash); verify(win.parts.list.searchOpen)
        win.parts.list.searchText = "Alpha"
        compare(App.articles.count, 3)
        keyClick(Qt.Key_2, Qt.ControlModifier)                 // Unread: "Alpha three" is read
        compare(App.viewMode, 1)
        verify(win.parts.list.searchOpen); compare(App.articles.searchQuery, "Alpha")
        compare(App.articles.count, 2)
        keyClick(Qt.Key_Escape)
    }
    function test_viewSwitchFollowsTheListInEveryLayout() {
        for (const w of [1400, 900, 600]) {
            const win = makeWin(w, true)
            const sw = win.parts.list.viewSwitch
            verify(sw.visible, "width " + w)
            compare(sw.y + sw.height, win.parts.list.height)
        }
    }
    // ---- browser view: Right from the list opens the article's web page (Reeder-style) ---------
    // Three-pane: the left panes slide out, the list slides to x 0 keeping its width, the article
    // pane takes the rest; Up/Down scroll the page, J/K follow the list, Left brings it all back.
    function test_rightOpensTheBrowserView() {
        const win = makeWin(1400, true)
        activate(win)
        const p = win.parts
        tryCompare(p.list, "x", 241)
        keyClick(Qt.Key_Down)
        const id = win.currentArticleId; verify(id > 0)
        keyClick(Qt.Key_Right)
        verify(p.view.browserOpen); verify(win.browserOpen)
        compare(win.focusedPane, 3); verify(p.view.activeFocus)
        compare(p.view.browserUrl, App.articleDetails(id).url)
        compare(win.visiblePanes(), [2, 3])
        tryCompare(p.list, "x", 0, 2000); compare(p.list.width, 320)
        tryCompare(p.view, "x", 321, 2000); tryCompare(p.view, "width", 1400 - 321, 2000)
        tryCompare(p.sidebar, "width", 0, 2000)
        verify(!win.sidebarCollapsed); verify(!App.settings.sidebarCollapsed)
        lineSpy.clear(); lineSpy.target = p.view
        keyClick(Qt.Key_Down); keyClick(Qt.Key_Up)
        compare(lineSpy.count, 2); compare(win.currentArticleId, id)
        keyClick(Qt.Key_J)                                      // the next article's page, same view
        const next = win.currentArticleId; verify(next !== id)
        verify(p.view.browserOpen); compare(win.focusedPane, 3)
        compare(p.view.browserUrl, App.articleDetails(next).url)
        keyClick(Qt.Key_Left)
        verify(!p.view.browserOpen); compare(win.focusedPane, 2); verify(p.list.activeFocus)
        compare(win.visiblePanes(), [1, 2, 3])
        tryCompare(p.sidebar, "width", 240, 2000); tryCompare(p.list, "x", 241, 2000)
        compare(win.currentArticleId, next)
    }
    function test_browserViewIsInstantWithReduceMotion() {
        const win = makeWin(1400, true)
        const p = win.parts
        tryCompare(p.list, "x", 241)
        const motion = App.settings.reduceMotion
        try {
            App.settings.reduceMotion = true
            p.list.activate(0)
            win.moveFocus(1)
            verify(win.browserOpen)
            wait(30)
            compare(p.list.x, 0); compare(p.view.x, 321)
            win.moveFocus(-1)
            wait(30)
            compare(p.list.x, 241)
        } finally {
            App.settings.reduceMotion = motion
        }
    }
    // Opening and closing never touch the persisted sidebar/accounts state; a collapsed sidebar stays so.
    function test_browserRestoresTheLeftPanes() {
        const win = makeWin(1400)
        const p = win.parts
        win.sidebarCollapsed = true
        p.list.activate(0)
        win.moveFocus(1); verify(win.browserOpen)
        compare(win.visiblePanes(), [2, 3])
        win.moveFocus(-1); verify(!win.browserOpen)
        verify(win.sidebarCollapsed); verify(App.settings.sidebarCollapsed)
        compare(win.visiblePanes(), [2, 3])
        win.sidebarCollapsed = false
        win.moveFocus(1); verify(win.browserOpen)
        win.moveFocus(-1)
        verify(!win.sidebarCollapsed); verify(!App.settings.sidebarCollapsed); verify(!win.accountsVisible)
        compare(win.visiblePanes(), [1, 2, 3])
    }
    // Without an article, or with one that has no web link, Right keeps focusing the article pane.
    function test_rightWithoutAWebLinkFocusesTheArticle() {
        const win = makeWin(1400)
        win.moveFocus(1)
        verify(!win.browserOpen); compare(win.focusedPane, 3)
        win.moveFocus(-1); compare(win.focusedPane, 2)
        const id = TestSeed.addArticle("Linkless", "<p>x</p>", "")
        bulkFeed = App.articleDetails(id).feedId
        win.currentArticleId = id
        win.moveFocus(1)
        verify(!win.browserOpen); compare(win.focusedPane, 3)
    }
    // Enter reaches the rendered article from the list; Right is the web page.
    function test_returnFocusesTheRenderedArticle() {
        const win = makeWin(1400, true)
        activate(win)
        keyClick(Qt.Key_Return); compare(win.focusedPane, 2)   // nothing open yet
        keyClick(Qt.Key_Down)
        keyClick(Qt.Key_Return)
        compare(win.focusedPane, 3); verify(!win.browserOpen)
        keyClick(Qt.Key_Left); compare(win.focusedPane, 2)
    }
    function test_escapeClosesTheBrowserAfterDialogs() {
        const win = makeWin(1400, true)
        activate(win)
        keyClick(Qt.Key_Down); keyClick(Qt.Key_Right); verify(win.browserOpen)
        keyClick(Qt.Key_Question); verify(win.shortcutsDialog.open)
        keyClick(Qt.Key_Escape)
        verify(!win.shortcutsDialog.open); verify(win.browserOpen); compare(win.focusedPane, 3)
        keyClick(Qt.Key_Escape)
        verify(!win.browserOpen); compare(win.focusedPane, 2); verify(win.parts.list.activeFocus)
    }
    // A list click loads that article's page; keyboard focus stays on the page, as does a click in it.
    function test_clicksKeepTheBrowserFocused() {
        const win = makeWin(1400, true)
        activate(win)
        const p = win.parts
        keyClick(Qt.Key_Down); keyClick(Qt.Key_Right)
        tryCompare(p.list, "x", 0, 2000); tryCompare(p.view, "x", 321, 2000)
        mouseClick(win.contentItem, 100, rowCenter(win, 2))                                // the third row
        compare(win.currentArticleId, App.articles.articleIdAt(2))
        verify(win.browserOpen); compare(win.focusedPane, 3)
        compare(p.view.browserUrl, App.articleDetails(App.articles.articleIdAt(2)).url)
        verify(p.view.browser !== null)
        mouseClick(win.contentItem, 900, 400)                   // inside the page: it takes focus,
        verify(within(win.activeFocusItem, p.view))             // still in the article pane, and keys stay Rill's
        lineSpy.clear(); lineSpy.target = p.view
        keyClick(Qt.Key_Down); compare(lineSpy.count, 1)
        keyClick(Qt.Key_Left); verify(!win.browserOpen)
    }
    // T closes the page into the Reader View; focus stays on the article pane.
    function test_tClosesTheBrowserIntoReaderView() {
        const win = makeWin(1400, true)
        activate(win)
        keyClick(Qt.Key_Down); keyClick(Qt.Key_Right); verify(win.browserOpen)
        keyClick(Qt.Key_T)
        verify(!win.browserOpen); compare(win.focusedPane, 3)
        compare(win.visiblePanes(), [1, 2, 3])
    }
    function test_viewChangeClosesTheBrowser() {
        const win = makeWin(1400)
        win.parts.list.activate(0)
        win.moveFocus(1); verify(win.browserOpen)
        App.selectView(3, 0)
        verify(!win.browserOpen); compare(win.focusedPane, 2)
        win.parts.list.activate(0)
        win.moveFocus(1); verify(win.browserOpen)
        App.viewMode = 1
        verify(!win.browserOpen); compare(win.focusedPane, 2)
    }
    // Overlay: the page replaces the article content in place; nothing slides.
    function test_browserInOverlayMode() {
        const win = makeWin(900)
        const p = win.parts
        p.list.activate(0)
        win.moveFocus(1)
        verify(win.browserOpen); compare(win.focusedPane, 3); verify(!win.overlayOpen)
        compare(win.visiblePanes(), [2, 3])
        compare(p.panes.paneX(2), 0); compare(p.panes.paneX(3), 321)
        win.moveFocus(-1)
        verify(!win.browserOpen); compare(win.focusedPane, 2); verify(!win.overlayOpen)
    }
    // Stack: Right from the list pushes the page, Left (or Escape, or the edge swipe) pops back.
    function test_browserInStackMode() {
        const win = makeWin(600)
        win.showArticle(App.articles.articleIdAt(0))
        verify(win.popStack()); compare(win.stackDepth, 2)
        win.moveFocus(1)
        verify(win.browserOpen); compare(win.stackDepth, 3); compare(win.focusedPane, 3)
        win.moveFocus(-1)
        verify(!win.browserOpen); compare(win.stackDepth, 2); compare(win.focusedPane, 2)
        win.moveFocus(1); verify(win.browserOpen)
        verify(win.popStack())
        verify(!win.browserOpen); compare(win.stackDepth, 2)
        win.moveFocus(1); verify(win.browserOpen)
        win.parts.view.popRequested()
        verify(!win.browserOpen); compare(win.stackDepth, 2); compare(win.focusedPane, 2)
    }
    function test_shortcutsDescribeTheBrowserView() {
        const rows = KeyMap.groups.reduce((all, g) => all.concat(g.keys), [])
        const hint = k => (rows.find(r => r[0] === k) || [k, ""])[1]
        verify(hint("Right").indexOf("web page") >= 0)
        verify(hint("Down / Up").indexOf("web page") >= 0)
        verify(hint("Left or Escape").indexOf("web page") >= 0)
        verify(hint("Enter").indexOf("article") >= 0)
    }
    // L4: persisted widths could squeeze the article pane below Style.articleMin (even negative).
    function test_articlePaneKeepsItsMinimumWidth() {
        App.settings.accountsWidth = 260; App.settings.sidebarWidth = 360; App.settings.listWidth = 480
        const win = makeWin(1100, true)                         // shown: a hidden window gets no resize events
        win.accountsVisible = true
        const p = win.parts
        compare(p.panes.paneW(3), Style.articleMin)
        tryCompare(p.view, "width", Style.articleMin, 2000)
        tryCompare(p.view, "x", 1100 - Style.articleMin, 2000)
        win.width = 1600                                        // room again: the persisted widths come back
        tryCompare(p.panes, "listW", 480)
        compare(p.panes.accountsW, 260); compare(p.panes.sidebarW, 360)
        verify(p.panes.paneW(3) >= Style.articleMin)
        win.accountsVisible = false
    }
}
