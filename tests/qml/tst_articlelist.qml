import QtQuick
import QtTest
import Rill

TestCase {
    id: tc
    name: "ArticleList"
    when: windowShown
    visible: true
    width: 400; height: 600

    Component { id: comp; ArticleList { width: 360; height: 600 } }
    Component { id: shortComp; ArticleList { width: 360; height: 300 } }
    ReaderWindows { id: readers; testCase: tc }
    ListFrames { id: frames; testCase: tc }

    function listView(l) {
        for (let i = 0; i < l.children.length; ++i) if (l.children[i].model === App.articles) return l.children[i]
        return null
    }

    // QtQuickTest runs test functions in alphabetical order, not declaration order, and
    // App's models wrap one Store shared by the whole test binary: activating a row
    // permanently marks it read. Restore the fixed seed's read/starred state before every
    // test so each function's exact row/count assertions hold regardless of what earlier
    // tests (in this file or another) did.
    function init() { TestSeed.resetArticles(); App.viewMode = 0; App.selectView(3, 0); tryCompare(App.articles, "count", 5) }   // All
    property int bulkFeed: 0
    function cleanup() {
        frames.stop()
        TestSeed.clearReadLater()
        // Removing the current article can enqueue one last reader update.
        if (bulkFeed > 0) { App.selectView(3, 0); TestSeed.removeFeed(bulkFeed); bulkFeed = 0 }
        if (readers.windows.length) {
            readers.closeAll()
            // Return shortcut delivery to Quick Test's original window.
            tc.Window.window.requestActivate()
            tryCompare(tc.Window.window, "active", true)
        }
    }

    function test_seedIsVisibleNewestFirst() {
        const l = createTemporaryObject(comp, tc); verify(l)
        compare(App.articles.count, 5)
        compare(App.articleDetails(App.articles.articleIdAt(0)).title, "Alpha one")
        compare(App.articleDetails(App.articles.articleIdAt(1)).title, "Beta one")
    }

    property bool windowsPreview: false
    Binding { target: Style.desktop; property: "platform"; value: "windows"; when: tc.windowsPreview }
    function test_windowsSelection() {
        const motion = Style.reduceMotion
        try {
            windowsPreview = true
            Style.reduceMotion = true
            const pane = createTemporaryObject(comp, tc, {paneFocused: true})
            pane.forceActiveFocus()
            pane.activate(0)
            const id = App.articles.articleIdAt(0)
            const rows = listView(pane)
            tryVerify(() => rows.currentItem && rows.currentItem.focused)
            for (const dark of [false, true]) {
                verify(TestSeed.setTheme(dark, 12))
                const row = rows.currentItem
                const edge = findChild(row, "storyEdge")
                const fill = edge.parent.children.find(c => c instanceof Rectangle && c.radius === 5)
                verify(!!edge && !!fill && edge.active)
                compare(row.height, Math.max(81, Style.desktop.rowTextHeight + 12))
                compare(fill.radius, 5)
                compare(fill.color, Theme.withAlpha(Theme.foreground, 0.14))
                compare(edge.width, 3)
                compare(edge.x, fill.x)
                verify(edge.x > 0 && edge.height > 0 && edge.height < row.height)
                const title = findChild(row, "storyTitle")
                compare(title.font.family, Theme.systemFontFamily)
                compare(title.font.pixelSize, 14)
                compare(findChild(row, "storySource").font.pixelSize, 12)
                compare(findChild(row, "storySummary").font.pixelSize, 13)
                compare(row.model.articleId, id)
                pane.paneFocused = false
                verify(!edge.active && row.selected)
                pane.paneFocused = true
                verify(edge.active && row.selected)
            }
            pane.next()
            compare(pane.currentArticleId, App.articles.articleIdAt(1))
        } finally {
            Style.reduceMotion = motion
            TestSeed.setTheme(true, 12)
            windowsPreview = false
        }
    }

    function test_labeledModes_data() {
        return [9, 12, 20].map(size => ({tag: String(size), size}))
    }
    function test_labeledModes(data) {
        try {
            verify(TestSeed.setTheme(true, data.size))
            const pane = createTemporaryObject(comp, tc, {width: 260})
            const bar = pane.viewSwitch
            tryVerify(() => bar.all.x >= bar.unread.x + bar.unread.width)
            let edge = 0
            for (const [button, text, mode] of [[bar.starred, "Starred", 2], [bar.unread, "Unread", 1], [bar.all, "All", 0]]) {
                verify(button.Accessible.name.startsWith(text))
                const content = button.children.find(child => child instanceof Row)
                const label = content.children.find(child => child.text === text)
                verify(!!label, text)
                compare(label.visible, button.active)
                const x = button.mapToItem(bar, 0, 0).x
                verify(x >= edge)
                edge = x + button.width
                verify(edge <= bar.width)
                button.forceActiveFocus()
                keyClick(Qt.Key_Return)
                compare(App.viewMode, mode)
                verify(button.active && button.Accessible.checked)
                verify(waitForPolish(tc.Window.window))
                verify(label.visible && !label.truncated && label.paintedWidth <= label.width + 1)
                verify(content.width <= button.width && label.paintedHeight <= button.height)
            }
            bar.starred.Accessible.toggleAction()
            compare(App.viewMode, 2)
            bar.unread.Accessible.toggleAction()
            compare(App.viewMode, 1)
            bar.all.Accessible.toggleAction()
            compare(App.viewMode, 0)
        } finally {
            TestSeed.setTheme(true, 12)
        }
    }
    function test_activateMarksReadAndEmits() {
        const l = createTemporaryObject(comp, tc); verify(l)
        const spy = createTemporaryQmlObject('import QtTest; SignalSpy { }', tc)
        spy.target = l; spy.signalName = "articleActivated"
        l.activate(1)
        compare(spy.count, 1)
        compare(l.currentArticleId, App.articles.articleIdAt(1))
        verify(App.articles.isReadAt(1))
        l.toggleRead(); verify(!App.articles.isReadAt(1))
        l.next(); compare(App.articles.rowForArticle(l.currentArticleId), 2)
        l.previous(); compare(App.articles.rowForArticle(l.currentArticleId), 1)
    }
    function test_nextUnreadSkipsReadRows() {
        const l = createTemporaryObject(comp, tc); verify(l)
        l.activate(0)                                   // row 0 read now
        l.nextUnread()
        const row = App.articles.rowForArticle(l.currentArticleId)
        verify(row > 0); verify(App.articles.isReadAt(row))   // activation marks it read
    }
    function test_clearHidesReadRows() {
        // L1: an unqualified ViewTransition.index in the remove transition's PauseAnimation was -1,
        // so every clear warned about a negative duration (and had no stagger).
        failOnWarning(/PauseAnimation/)
        App.viewMode = 1                                // Unread: 4 rows (Alpha three is read)
        tryCompare(App.articles, "count", 4)
        const l = createTemporaryObject(comp, tc); verify(l)
        l.activate(0)                                   // sticky: still 4 rows after reading one
        compare(App.articles.count, 4)
        l.clearRead()
        tryCompare(App.articles, "count", 3)
        compare(App.articles.rowForArticle(l.currentArticleId), -1)
    }
    function test_starToggleRoundTrips() {
        const l = createTemporaryObject(comp, tc); verify(l)
        l.activate(2)
        l.toggleStar(); verify(App.articleDetails(l.currentArticleId).isStarred)
        l.toggleStar(); verify(!App.articleDetails(l.currentArticleId).isStarred)
    }

    // M5: a background sync that changes the set of rows kept resetting the list to the top.
    function test_backgroundUpdateKeepsScrollPosition() {
        bulkFeed = TestSeed.addFeedWithUnread(30)
        App.selectView(3, 0)                            // All: 5 seeded rows on top, then 30 older bulk rows
        tryCompare(App.articles, "count", 35)
        const l = createTemporaryObject(shortComp, tc); verify(l)
        const lv = listView(l); verify(lv)
        lv.contentY = lv.originY + Style.rowHeight * 20 + 30
        const anchorId = App.articles.articleIdAt(20)
        const top = () => { const y = lv.contentY - lv.originY; return [App.articles.articleIdAt(Math.floor(y / Style.rowHeight)), Math.round(y % Style.rowHeight)] }
        TestSeed.addFeedWithUnread(31)                  // one new bulk article lands above the viewport
        tryCompare(App.articles, "count", 36)
        tryVerify(() => top()[0] === anchorId, 1000, "first visible row moved: " + top())
        compare(top()[1], 30)
        App.viewMode = 1                                // a different view still starts at the top
        tryCompare(App.articles, "count", 35)
        compare(lv.contentY, lv.originY)
    }
    function test_deepSelectionAfterSearchAndRefresh() {
        bulkFeed = TestSeed.addFeedWithUnread(601)
        App.selectView(5, bulkFeed)
        const pane = createTemporaryObject(shortComp, tc)
        const lv = listView(pane)
        lv.positionViewAtEnd()
        tryCompare(App.articles, "count", 400)
        pane.activate(301)
        const selected = pane.currentArticleId
        const adjacent = App.articles.articleIdAt(302)
        pane.focusSearch()
        pane.searchText = "alpha"
        compare(App.articles.count, 0)
        pane.closeSearch()
        pane.next()
        compare(pane.currentArticleId, adjacent)
        pane.previous()
        compare(pane.currentArticleId, selected)
        lv.contentY = lv.originY + 300 * Style.rowHeight + 13
        const anchor = App.articles.articleIdAt(300)
        TestSeed.addFeedWithUnread(1601)
        wait(300)
        verify(App.articles.count <= 600)
        const y = lv.contentY - lv.originY
        compare(App.articles.articleIdAt(Math.floor(y / Style.rowHeight)), anchor)
        compare(Math.round(y % Style.rowHeight), 13)
        compare(App.articles.articleIdAt(lv.currentIndex), selected)
        pane.next()
        compare(pane.currentArticleId, adjacent)
    }

    function test_prependAtTopKeepsUnreadAndPagesBackToNewest() {
        bulkFeed = TestSeed.addFeedWithUnread(601)
        App.viewMode = 1
        App.selectView(5, bulkFeed)
        const account = App.articles.accountIdAt(0)
        const before = App.markReadOnScroll(account)
        try {
            App.setMarkReadOnScroll(account, true)
            const pane = createTemporaryObject(shortComp, tc)
            const lv = listView(pane)
            pane.activate(0)
            const selected = pane.currentArticleId
            wait(350)
            compare(lv.contentY, lv.originY)
            TestSeed.addFeedWithUnread(1601)
            wait(1200) // include the scroll debounce after any highlight motion
            compare(App.unreadCountInView(5, bulkFeed), 1600)
            compare(App.articles.articleIdAt(lv.currentIndex), selected)
            compare(lv.contentY - lv.originY, 200 * Style.rowHeight)
            for (let i = 0; i < 4; ++i) {
                const count = App.articles.count
                lv.contentY = lv.originY + 3 * Style.rowHeight
                wait(100)
                lv.flick(0, 1200)
                tryCompare(App.articles, "count", count + 200)
                lv.cancelFlick()
                wait(350)
            }
            compare(App.articleDetails(App.articles.articleIdAt(0)).title, "Bulk 1600")
            compare(App.articles.articleIdAt(lv.currentIndex), selected)
        } finally {
            App.setMarkReadOnScroll(account, before)
        }
    }

    // RILL-108: the viewport moved by the new row at once while the rows slid there, so they left and came back.
    function test_savingKeepsRowsStill_data() {
        const cases = [
            {tag: "top", selected: 0, y: 0},
            {tag: "second", selected: 1, y: 0},
            {tag: "part-row", selected: 1, y: 0.4},
            {tag: "one-row-down", selected: 2, y: 1},
            {tag: "middle", selected: 21, y: 20.3},
            {tag: "end", selected: 44, y: 99},
            {tag: "nothing-selected", selected: -1, y: 0},
            {tag: "selection-out-of-view", selected: 21, y: 0},
            {tag: "below-future-article", selected: 1, y: 0, future: true},
            {tag: "unread", selected: 0, y: 0, mode: 1},
            {tag: "read-later", selected: 0, y: 0, view: 2},
            {tag: "saved-before", selected: 0, y: 0, again: 3},
            {tag: "saved-before-nothing-selected", selected: -1, y: 0, again: 3},
            {tag: "saved-before-above-selection", selected: 2, y: 0.3, again: 1},
            {tag: "saved-before-selected-out-of-view", selected: 3, y: 0, again: 3, view: 2},
            {tag: "saved-before-middle", selected: 21, y: 20.3, again: 3},
        ]
        const withMotion = still => cases.map(c => Object.assign({}, c, {tag: c.tag + (still ? "-reduced" : ""), still}))
        const early = cases.map(c => Object.assign({}, c, {tag: c.tag + "-early-frame", still: false, early: true}))
        return withMotion(false).concat(withMotion(true), early)
    }
    function test_savingKeepsRowsStill(data) {
        const motion = Style.reduceMotion
        const url = i => "https://example.test/saved/" + i
        let fixture = 0
        try {
            Style.reduceMotion = data.still
            bulkFeed = TestSeed.addFeedWithUnread(40)
            if (data.again !== undefined || data.view) for (let i = 9; i >= 0; --i) TestSeed.saveLink(url(i), "Saved " + i)
            if (data.future) {
                const tomorrow = Math.floor(Date.now() / 1000) + 86400
                fixture = App.articleDetails(TestSeed.addArticle("Tomorrow", "<p>Text</p>", "https://example.test/ahead", tomorrow)).feedId
            }
            if (data.mode) App.viewMode = data.mode
            if (data.view) App.selectView(data.view, 0)
            const pane = createTemporaryObject(shortComp, tc)
            const rows = listView(pane)
            pane.forceActiveFocus()
            if (data.selected >= 0) pane.activate(data.selected)
            rows.forceLayout()
            const count = App.articles.count
            const ahead = App.articles.articleIdAt(0)
            rows.contentY = rows.originY + Math.min(Math.round(data.y * Style.rowHeight), count * Style.rowHeight - rows.height)
            const again = data.again === undefined ? 0 : App.articles.articleIdAt(data.again)
            const place = data.future ? 1 : 0
            const above = Array.from({length: again ? data.again + 1 : 0}, (_, row) => App.articles.articleIdAt(row))
            const link = again ? App.articleDetails(again).url : "https://example.test/new-page"
            const before = frames.start(rows)
            verify(Object.keys(before.at).length > 2)
            compare(before.selected === null, data.selected < 0 || data.tag.includes("out-of-view"))
            verify(App.addReadLater(link))
            if (data.early) frames.nextFrameNow()
            compare(App.articles.count, count + (again ? 0 : 1))
            compare(App.articleDetails(App.articles.articleIdAt(place)).url, link)
            frames.waitForFrames(10)
            // A copy that leaves the rows in view lets the ones above it close the gap.
            const gap = before.at[again] === undefined ? [] : above
            // The article above the saved copy makes way for it.
            frames.verifyStill(before, data.future ? [ahead] : gap)
            compare(pane.currentArticleId, data.selected < 0 ? 0 : App.articles.articleIdAt(rows.currentIndex))
            verify(pane.activeFocus)
        } finally {
            Style.reduceMotion = motion
            if (fixture) TestSeed.removeFeed(fixture)
        }
    }

    // The rows make room for an arrival only while nothing is selected or the list cannot scroll.
    // They slide there from their places and never pass the other way.
    function test_arrivalsKeepOrShiftRows_data() {
        const cases = [
            {tag: "selected", selected: 0, y: 0, still: true},
            {tag: "selected-early-frame", selected: 0, y: 0, still: true, early: true},
            {tag: "part-row", selected: -1, y: 0.4, still: true},
            {tag: "middle", selected: 21, y: 20.3, still: true},
            {tag: "nothing-selected", selected: -1, y: 0, still: false},
            {tag: "short-list", selected: 1, y: 0, still: false, few: true},
            {tag: "short-list-early-frame", selected: 1, y: 0, still: false, few: true, early: true},
            {tag: "short-list-save", selected: 1, y: 0, still: false, few: true, save: true},
            {tag: "short-list-save-early-frame", selected: 1, y: 0, still: false, few: true, save: true, early: true},
        ]
        const withMotion = reduced => cases.map(c => Object.assign({}, c, {tag: c.tag + (reduced ? "-reduced" : ""), reduced}))
        return withMotion(false).concat(withMotion(true))
    }
    function test_arrivalsKeepOrShiftRows(data) {
        const motion = Style.reduceMotion
        try {
            Style.reduceMotion = data.reduced
            if (!data.few) bulkFeed = TestSeed.addFeedWithUnread(40)
            const pane = createTemporaryObject(comp, tc, {height: data.few ? 700 : 300})
            const rows = listView(pane)
            if (data.selected >= 0) pane.activate(data.selected)
            rows.forceLayout()
            rows.contentY = rows.originY + Math.round(data.y * Style.rowHeight)
            const before = frames.start(rows)
            const first = App.articles.articleIdAt(0)
            if (data.save) verify(App.addReadLater("https://example.test/new-page"))
            else verify(TestSeed.saveLink("https://example.test/arrival", "Arrival") > 0)    // no save of this window's
            if (data.early) frames.nextFrameNow()
            compare(App.articles.rowForArticle(first), 1)
            if (!data.still) {
                // The slide starts from the old places. With Reduce motion the rows are at the new ones at once.
                rows.forceLayout()
                compare(frames.shown().at[first], before.at[first] + (data.reduced ? Style.rowHeight : 0))
            }
            frames.waitForFrames(10)
            if (data.still) { frames.verifyStill(before); return }
            tryVerify(() => frames.shown().at[first] === before.at[first] + Style.rowHeight)
            compare(rows.contentY, rows.originY)
            verify(frames.shown().at[App.articles.articleIdAt(0)] === 0)
            compare(String(frames.shown().selected), String(before.selected))
            for (const frame of frames.recorded)
                for (const id in before.at)
                    if (frame.at[id] !== undefined) verify(frame.at[id] >= before.at[id], id + " went up to " + frame.at[id])
        } finally {
            Style.reduceMotion = motion
        }
    }

    // A refresh can add rows in several places at once. Together they overflow a list that had room for the first.
    function test_arrivalsInShortListStayUnread() {
        const account = App.articles.accountIdAt(0)
        const marking = App.markReadOnScroll(account)
        let fixture = 0
        try {
            App.setMarkReadOnScroll(account, true)
            const pane = createTemporaryObject(comp, tc, {height: 600})
            const rows = listView(pane)
            const timer = findChild(rows, "scrollMark")
            const [top, selected] = [App.articles.articleIdAt(0), App.articles.articleIdAt(1)]
            pane.activate(1)
            const before = frames.start(rows)
            fixture = TestSeed.addFeedAround(1700000300, 1700000251, 9)     // one above the top row, nine below it
            compare(App.articles.rowForArticle(top), 1)
            compare(App.articles.rowForArticle(selected), 11)
            tryVerify(() => rows.contentY - rows.originY === Style.rowHeight)
            frames.waitForFrames(10)
            tryCompare(timer, "running", false)             // read-on-scroll has run
            compare(rows.contentY - rows.originY, Style.rowHeight)
            compare(frames.shown().at[top], before.at[top])
            verify(!App.articleDetails(top).isRead)
            compare(App.unreadCountInView(5, fixture), 10)
        } finally {
            App.setMarkReadOnScroll(account, marking)
            if (fixture) TestSeed.removeFeed(fixture)
        }
    }

    function test_savingBelowFutureArticleKeepsItUnread() {
        const account = App.articles.accountIdAt(0)
        const marking = App.markReadOnScroll(account)
        bulkFeed = TestSeed.addFeedWithUnread(40)
        const ahead = TestSeed.addArticle("Tomorrow", "<p>Text</p>", "https://example.test/ahead", Math.floor(Date.now() / 1000) + 86400)
        const fixture = App.articleDetails(ahead).feedId
        try {
            App.setMarkReadOnScroll(account, true)
            const pane = createTemporaryObject(shortComp, tc)
            const rows = listView(pane)
            const timer = findChild(rows, "scrollMark")
            pane.activate(1)
            frames.start(rows)
            frames.waitForFrames(2)                         // the rows in view are noted
            tryCompare(timer, "running", false)
            verify(App.addReadLater("https://example.test/new-page"))
            tryVerify(() => rows.contentY - rows.originY === Style.rowHeight)
            tryCompare(timer, "running", false)             // read-on-scroll has run
            verify(!App.articleDetails(ahead).isRead)
        } finally {
            App.setMarkReadOnScroll(account, marking)
            TestSeed.removeFeed(fixture)
        }
    }

    // The saved article itself moves to the top of Read Later. The list goes there with it.
    function test_savingSelectedLinkAgainFollowsIt() {
        for (let i = 19; i >= 0; --i) TestSeed.saveLink("https://example.test/saved/" + i, "Saved " + i)
        App.selectView(2, 0)
        const pane = createTemporaryObject(shortComp, tc)
        const rows = listView(pane)
        pane.activate(12)
        const id = pane.currentArticleId
        rows.forceLayout()
        rows.contentY = rows.originY + 11 * Style.rowHeight
        verify(App.addReadLater(App.articleDetails(id).url))
        compare(App.articles.rowForArticle(id), 0)
        frames.start(rows)
        frames.waitForFrames(10)
        compare(frames.shown().at[id], 0)
        compare(String(frames.shown().selected), String(id))
        compare(pane.currentArticleId, id)
    }

    // Saved again, a link moves from the rows on screen to above them. That is not scrolling past it.
    function test_savingAgainKeepsItUnread() {
        bulkFeed = TestSeed.addFeedWithUnread(40)
        for (let i = 9; i >= 0; --i) TestSeed.saveLink("https://example.test/saved/" + i, "Saved " + i)
        const account = App.articles.accountIdAt(0)
        const marking = App.markReadOnScroll(account)
        try {
            App.setMarkReadOnScroll(account, true)
            const pane = createTemporaryObject(shortComp, tc)
            const rows = listView(pane)
            const timer = findChild(rows, "scrollMark")
            pane.activate(0)
            frames.start(rows)
            frames.waitForFrames(2)                         // the rows in view are noted
            tryCompare(timer, "running", false)
            const copy = App.articles.articleIdAt(1)
            verify(App.addReadLater(App.articleDetails(copy).url))
            compare(App.articles.rowForArticle(copy), 0)
            tryVerify(() => rows.contentY - rows.originY === Style.rowHeight)
            tryCompare(timer, "running", false)             // read-on-scroll has run
            verify(!App.articleDetails(copy).isRead)
        } finally {
            App.setMarkReadOnScroll(account, marking)
        }
    }

    function test_navigateAfterBackfillSeparatesOpenArticleFromViewport() {
        const adjacent = TestSeed.addArticle("Oldest", "<p>Text</p>", "https://example.test/1")
        const selected = TestSeed.addArticle("Open story", "<p>Text</p>", "https://example.test/2")
        const fixture = App.articleDetails(selected).feedId
        const account = App.articles.accountIdAt(0)
        const before = App.markReadOnScroll(account)
        try {
            const pane = createTemporaryObject(shortComp, tc)
            const lv = listView(pane)
            pane.activate(5)
            compare(pane.currentArticleId, selected)
            wait(500)
            lv.contentY = lv.originY + 3 * Style.rowHeight + 13
            wait(100)
            const anchor = App.articles.articleIdAt(3)
            App.setMarkReadOnScroll(account, true)
            bulkFeed = TestSeed.addFeedWithUnread(500)
            wait(700)
            compare(lv.contentY - lv.originY, 3 * Style.rowHeight + 13)
            compare(App.articles.articleIdAt(3), anchor)
            compare(pane.currentArticleId, selected)
            pane.next()
            compare(pane.currentArticleId, adjacent)
            wait(1000)
            compare(App.unreadCountInView(5, bulkFeed), 500)
            pane.previous()
            compare(pane.currentArticleId, selected)
            pane.previous()
            compare(App.articleDetails(pane.currentArticleId).title, "Bulk 0")
        } finally {
            App.setMarkReadOnScroll(account, before)
            TestSeed.removeFeed(fixture)
        }
    }

    function test_previousAcrossRestoredFilterBoundary() {
        bulkFeed = TestSeed.addFeedWithUnread(601)
        App.selectView(5, bulkFeed)
        const pane = createTemporaryObject(shortComp, tc)
        const lv = listView(pane)
        lv.positionViewAtEnd()
        tryCompare(App.articles, "count", 400)
        pane.activate(301)
        const selected = pane.currentArticleId
        const adjacent = App.articles.articleIdAt(300)
        const precedingPage = App.articles.articleIdAt(101)
        pane.toggleRead()
        App.viewMode = 1
        compare(App.articles.articleIdAt(lv.currentIndex), selected)
        pane.previous()
        compare(pane.currentArticleId, adjacent)
        pane.activate(0)
        tryCompare(lv, "contentY", lv.originY)
        const account = App.articles.accountIdAt(0)
        const before = App.markReadOnScroll(account)
        try {
            App.setMarkReadOnScroll(account, true)
            const unread = App.unreadCountInView(5, bulkFeed)
            pane.previous()
            compare(pane.currentArticleId, precedingPage)
            tryVerify(() => {
                const y = lv.currentIndex * Style.rowHeight - (lv.contentY - lv.originY)
                return y >= 0 && y < lv.height
            })
            wait(800)
            compare(App.articles.articleIdAt(lv.currentIndex), precedingPage)
            compare(App.unreadCountInView(5, bulkFeed), unread - 1)
        } finally {
            App.setMarkReadOnScroll(account, before)
        }
    }

    function test_densityPreservesAnchorAndReadState() {
        const account = App.articles.accountIdAt(0)
        const marking = App.markReadOnScroll(account)
        const fontBefore = App.settings.readingFont
        try {
            App.setMarkReadOnScroll(account, false)
            const win = readers.create(1280, 800, true)
            readers.activate(win)
            bulkFeed = TestSeed.addFeedWithUnread(1776)
            App.viewMode = 1
            App.selectView(5, bulkFeed)
            const rows = listView(win.parts.list)
            for (let i = 200; i < 1400; i += 200) App.articles.ensureRow(i)
            compare(App.articles.count, 1400)
            rows.positionViewAtIndex(1280, ListView.Beginning)
            rows.contentY += 31
            const selectedId = App.articles.articleIdAt(1285)
            mouseClick(rows.itemAtIndex(1285))
            compare(win.currentArticleId, selectedId)
            // Finish the initial jump before enabling read-on-scroll.
            tryCompare(findChild(rows, "scrollMark"), "running", false)
            App.setMarkReadOnScroll(account, true)
            TestSeed.addFeedWithUnread(1976)
            tryCompare(rows, "currentIndex", 1485)

            function topRow() { return rows.indexAt(10, rows.contentY) }
            function topArticleId() { return App.articles.articleIdAt(topRow()) }
            function offset() { return rows.contentY - rows.itemAtIndex(topRow()).y }
            function unreadIds() {
                const ids = []
                for (let i = 0; i < App.articles.count; ++i)
                    if (!App.articles.isReadAt(i)) ids.push(App.articles.articleIdAt(i))
                return ids
            }
            function scrollOnce() {
                const first = topRow()
                const unread = unreadIds()
                mouseWheel(rows, 80, 120, 0, -360)
                tryVerify(() => topRow() > first)
                tryVerify(() => App.articles.isReadAt(first))
                const passed = []
                for (let i = first; i < topRow(); ++i) passed.push(App.articles.articleIdAt(i))
                compare(unreadIds(), unread.filter(id => !passed.includes(id)))
            }
            tryCompare(rows, "count", 1600)
            tryVerify(() => topRow() === 1480 && offset() === 31)
            scrollOnce()
            const beforeId = topArticleId()
            let beforeOffset = offset()
            const beforeUnread = unreadIds()
            const count = App.unreadCountInView(5, bulkFeed)
            compare(App.settings.compactList, false)
            keyClick(Qt.Key_Comma, Qt.ControlModifier)
            tryCompare(win.parts.settings, "open", true)
            for (let i = 0; i < 20 && win.activeFocusItem.glyph !== "Standard"; ++i) keyClick(Qt.Key_Tab)
            compare(win.activeFocusItem.glyph, "Standard")
            keyClick(Qt.Key_Right)
            compare(win.activeFocusItem.glyph, "Ultra-compact")
            tryCompare(App.settings, "compactList", true)
            keyClick(Qt.Key_Escape)
            tryCompare(win.parts.settings, "visible", false)
            tryCompare(win.parts.list, "activeFocus", true)
            for (const size of [12, 20, 12]) {
                verify(TestSeed.setTheme(size === 12, size))
                wait(650) // include a complete read-on-scroll debounce after each reflow
                compare(rows.currentItem.height, Style.rowHeight)
                verify(rows.currentItem.height < Style.desktop.standardRowHeight)
                compare(topArticleId(), beforeId)
                beforeOffset = Math.min(beforeOffset, Style.rowHeight - 1)
                compare(offset(), beforeOffset)
                compare(win.currentArticleId, selectedId)
                verify(rows.currentItem.selected)
                compare(unreadIds(), beforeUnread)
                compare(App.unreadCountInView(5, bulkFeed), count)
                compare(App.settings.readingFont, fontBefore)
            }
            scrollOnce()
            const next = App.articles.articleIdAt(1486)
            keyClick(Qt.Key_J)
            compare(win.currentArticleId, next)
            readers.waitForDocument(win.parts.view)
            compare(win.parts.view.info.id, next)
        } finally {
            App.setMarkReadOnScroll(account, marking)
            if (App.settings.compactList) App.settings.compactList = false
            TestSeed.setTheme(true, 12)
        }
    }

    function test_densityReplacesVisibleReadRange() {
        bulkFeed = TestSeed.addFeedWithUnread(120)
        App.selectView(5, bulkFeed)
        const account = App.articles.accountIdAt(0)
        const marking = App.markReadOnScroll(account)
        try {
            App.settings.compactList = true
            App.setMarkReadOnScroll(account, true)
            const pane = createTemporaryObject(shortComp, tc)
            const rows = listView(pane)
            verify(waitForRendering(rows))
            verify(rows.itemAtIndex(4).y < rows.contentY + rows.height)
            App.settings.compactList = false
            verify(waitForRendering(rows))
            compare(rows.indexAt(10, rows.contentY + rows.height - 1), 2)
            // Jump before a debounce could clear the former compact viewport.
            rows.positionViewAtIndex(40, ListView.Beginning)
            // A second resize must retain the real jump still awaiting its debounce.
            App.settings.compactList = true
            tryVerify(() => App.articles.isReadAt(2))
            verify(!App.articles.isReadAt(3) && !App.articles.isReadAt(4))
            compare(App.unreadCountInView(5, bulkFeed), 117)
        } finally {
            App.setMarkReadOnScroll(account, marking)
            App.settings.compactList = false
        }
    }

    function test_densityAnchorAcrossRemovalAndNewSearch() {
        bulkFeed = TestSeed.addFeedWithUnread(120)
        App.selectView(5, bulkFeed)
        const account = App.articles.accountIdAt(0)
        const marking = App.markReadOnScroll(account)
        const motion = Style.reduceMotion
        try {
            Style.reduceMotion = true
            App.setMarkReadOnScroll(account, false)
            const pane = createTemporaryObject(shortComp, tc)
            const rows = listView(pane)
            rows.positionViewAtIndex(53, ListView.Beginning)
            rows.contentY += 13
            tryCompare(findChild(rows, "scrollMark"), "running", false)
            App.setMarkReadOnScroll(account, true)
            const successor = App.articles.articleIdAt(54)
            App.settings.compactList = true
            verify(TestSeed.removeArticle(App.articles.articleIdAt(53)))
            wait(650)
            compare(App.unreadCountInView(5, bulkFeed), 119)
            const first = rows.indexAt(10, rows.contentY)
            compare(App.articles.articleIdAt(first), successor)
            compare(rows.contentY - rows.itemAtIndex(first).y, 13)
            App.settings.compactList = false
            pane.focusSearch()
            pane.searchText = "Bulk"
            wait(650)
            compare(rows.contentY, rows.originY)
            compare(App.unreadCountInView(5, bulkFeed), 119)
        } finally {
            App.articles.searchQuery = ""
            App.setMarkReadOnScroll(account, marking)
            App.settings.compactList = false
            Style.reduceMotion = motion
        }
    }

    function test_densityAnchorBeyondSafeInteger() {
        const id = "9007199254740993"
        bulkFeed = TestSeed.addFeedWithUnread(1)
        let fixture = 0
        try {
            for (let i = 0; i < 6; ++i) {
                const older = TestSeed.addArticle("Older " + i, "<p>Body</p>", "https://example.test/older/" + i)
                fixture = App.articleDetails(older).feedId
            }
            verify(fixture > 0)
            // Assign the 64-bit key last so new fixture IDs stay in the safe range.
            verify(TestSeed.seedLargeArticleId(bulkFeed, id))
            const pane = createTemporaryObject(shortComp, tc)
            const rows = listView(pane)
            compare(App.articles.articleIdAt(5), id)
            pane.activate(5)
            rows.positionViewAtIndex(5, ListView.Beginning)
            rows.contentY += 13
            App.settings.compactList = true
            tryVerify(() => rows.currentItem && rows.contentY - rows.currentItem.y === 13 && rows.currentItem.height === Style.rowHeight)
            compare(rows.currentItem.model.articleId, id)
            verify(rows.currentItem.selected)
            pane.next()
            compare(pane.currentArticleId, App.articles.articleIdAt(6))
            verify(waitForRendering(rows))
        } finally {
            App.settings.compactList = false
            App.selectView(5, bulkFeed)
            if (fixture) TestSeed.removeFeed(fixture)
        }
    }

    function test_pagedRefresh_data() {
        return [{tag: "dark-small", dark: true, size: 12}, {tag: "light-large", dark: false, size: 20}]
    }
    function test_pagedRefresh(data) {
        bulkFeed = TestSeed.addFeedWithUnread(601)
        App.selectView(5, bulkFeed)
        const account = App.articles.accountIdAt(0)
        const before = App.markReadOnScroll(account)
        const motion = Style.reduceMotion
        try {
            verify(TestSeed.setTheme(data.dark, data.size))
            Style.reduceMotion = data.dark
            App.setMarkReadOnScroll(account, true)
            const pane = createTemporaryObject(shortComp, tc, {width: 270})
            const lv = listView(pane)
            pane.forceActiveFocus()
            compare(App.articles.count, 200)
            lv.positionViewAtEnd()
            tryCompare(App.articles, "count", 400)
            pane.activate(301)
            const selected = pane.currentArticleId
            const next = App.articles.articleIdAt(302)
            lv.contentY = lv.originY + 300 * Style.rowHeight + 13
            const anchor = App.articles.articleIdAt(300)
            TestSeed.addFeedWithUnread(602)
            tryCompare(App.articles, "count", 401)
            wait(650)
            compare(App.articles.articleIdAt(lv.currentIndex), selected)
            compare(Math.round(lv.contentY - lv.originY), 301 * Style.rowHeight + 13)
            compare(App.articles.articleIdAt(301), anchor)
            verify(!App.articles.isReadAt(0), "unseen arrival")
            verify(!App.articles.isReadAt(90), "skipped over by a jump")
            verify(pane.activeFocus)
            pane.next()
            compare(pane.currentArticleId, next)
            lv.contentY = lv.originY + 303 * Style.rowHeight
            tryVerify(() => App.articleDetails(anchor).isRead)
            verify(!App.articles.isReadAt(0))
            lv.positionViewAtEnd()
            App.articles.searchQuery = "alpha"
            wait(550)
            compare(App.articles.count, 0)
            App.articles.searchQuery = ""
            tryCompare(App.articles, "count", 200)
            verify(!App.articles.isReadAt(0))
        } finally {
            App.setMarkReadOnScroll(account, before)
            Style.reduceMotion = motion
            TestSeed.setTheme(true, 12)
        }
    }

    function searchDisplayCases() {
        return [ {tag: "light12", dark: false, size: 12}, {tag: "dark12", dark: true, size: 12},
                 {tag: "light20", dark: false, size: 20}, {tag: "dark20", dark: true, size: 20} ]
    }
    // RILL-145: both answers stay whole and apart in the narrowest list, with large text and many articles.
    Binding { id: profile; target: Style.desktop; property: "platform"; when: value !== "" ; value: "" }
    function test_markAllQuestionFits_data() {
        const cases = []
        for (const platform of ["omarchy", "macos", "windows"])
            for (const display of searchDisplayCases()) cases.push(Object.assign({}, display, {tag: platform + "-" + display.tag, platform}))
        return cases
    }
    function test_markAllQuestionFits(data) {
        const pane = createTemporaryObject(comp, tc)
        try {
            profile.value = data.platform
            verify(TestSeed.setTheme(data.dark, data.size))
            const question = pane.markAllQuestion
            const cancel = findChild(question, "cancelMarkAll"), confirm = findChild(question, "confirmMarkAll")
            const title = findChild(pane, "viewTitle"), button = pane.markAllButton
            tryCompare(button, "visible", true)
            for (const width of [200, 240, 260, 360, 480]) {
                pane.width = width
                const search = findChild(pane, "openSearch")
                verify(title.x + title.width <= button.x && button.x + button.width <= search.x)
                for (const count of [1, 12, 123456]) {
                    question.ask(count)
                    verify(cancel.x >= 0 && cancel.x + cancel.width < confirm.x)
                    verify(confirm.x + confirm.width <= question.width)
                    compare(cancel.height, confirm.height)
                    compare(cancel.font.family, confirm.font.family)
                    compare(cancel.font.weight, confirm.font.weight)
                    for (const choice of [cancel, confirm]) {
                        verify(choice.y >= 0 && choice.y + choice.height <= question.height)
                        const text = choice.glyph ? choice.implicitWidth : 0
                        const icon = choice.iconSource.toString() && choice.textBesideIcon ? question.iconSize : 0
                        verify(text + icon <= choice.width, width + "px, " + count + ", " + choice.label)
                    }
                    verify(confirm.glyph.includes(count) && confirm.font.pixelSize >= 9)
                    verify(Style.contrast(confirm.textColor, Theme.accent) >= 3)
                    question.close()
                }
            }
        } finally {
            profile.value = ""
            TestSeed.setTheme(true, 12)
        }
    }
    function test_refreshRetry_data() {
        const cases = []
        for (const display of searchDisplayCases())
            for (const recovery of ["mouse", "keyboard", "background"])
                cases.push({tag: display.tag + "-" + recovery, dark: display.dark, size: display.size, recovery})
        return cases
    }
    function test_refreshRetry(data) {
        const pane = createTemporaryObject(comp, tc, {width: 240})
        const list = listView(pane)
        try {
            verify(TestSeed.setTheme(data.dark, data.size))
            pane.focusSearch()
            pane.searchText = "alphx"
            compare(App.articles.count, 3)
            pane.activate(0)
            const selected = pane.currentArticleId
            const next = App.articles.articleIdAt(1)
            verify(TestSeed.setVocabularyUnavailable(true))
            App.articles.reload()
            verify(App.articles.loadFailed)
            compare(App.articles.count, 3)
            compare(App.articles.articleIdAt(0), selected)
            const retry = findChild(pane, "retryRefresh")
            verify(retry && retry.visible, "Retained search results need a visible retry action")
            verify(retry.mapToItem(pane, 0, 0).y >= list.y + list.height)
            verify(retry.mapToItem(pane, retry.width, 0).x <= pane.width)
            mouseClick(retry)
            verify(App.articles.loadFailed)
            verify(retry.visible)
            verify(TestSeed.setVocabularyUnavailable(false))
            if (data.recovery === "mouse") {
                mouseClick(retry)
                verify(!App.articles.loadFailed)
                keyClick(Qt.Key_Backspace)
                compare(pane.searchText, "alph")
            } else {
                retry.forceActiveFocus()
                if (data.recovery === "background") App.articles.reload()
                else keyClick(Qt.Key_Return)
                verify(!retry.activeFocus)
                verify(pane.activeFocus)
            }
            verify(!App.articles.loadFailed)
            verify(!retry.visible)
            compare(pane.currentArticleId, selected)
            compare(App.articles.count, 3)
            pane.next()
            compare(pane.currentArticleId, next)
        } finally {
            TestSeed.setVocabularyUnavailable(false)
            pane.closeSearch()
            TestSeed.setTheme(true, 12)
        }
    }

    function test_exactSearch_data() { return searchDisplayCases() }
    function test_exactSearch(data) {
        const pane = createTemporaryObject(comp, tc, {width: 240})
        try {
            verify(TestSeed.setTheme(data.dark, data.size))
            pane.focusSearch()
            pane.searchText = "alp"
            compare(App.articles.count, 3)
            keyClick(Qt.Key_E, Qt.ControlModifier)
            compare(App.articles.exactSearch, true)
            TestSeed.repeatExactShortcut()
            compare(App.articles.exactSearch, true)
            compare(App.articles.count, 0)
            keyClick(Qt.Key_H); keyClick(Qt.Key_A)
            compare(App.articles.count, 3)
            const button = findChild(pane, "exactSearch")
            verify(button.label.includes(KeyMap.label("Ctrl+E")))
            verify(button.width < pane.width / 2)
            tryVerify(() => button.parent.height >= button.height)
            mouseClick(button)
            compare(App.articles.exactSearch, false)
            keyClick(Qt.Key_Backspace)
            compare(App.articles.searchQuery, "alph")
            compare(App.articles.count, 3)
            keyClick(Qt.Key_Escape)
            verify(pane.activeFocus)
        } finally {
            pane.closeSearch()
            App.articles.exactSearch = false
            TestSeed.setTheme(true, 12)
        }
    }

    // H3: closing the search field gave the focus back; a collapsed field neither keeps focus nor queries.
    function test_closedSearchReleasesFocus() {
        const l = createTemporaryObject(comp, tc); verify(l)
        l.focusSearch()
        verify(l.searchOpen)
        l.searchText = "alpha"
        compare(App.articles.searchQuery, "alpha")
        l.closeSearch()
        verify(!l.searchOpen); verify(l.activeFocus)
        compare(App.articles.searchQuery, "")
        l.searchText = "j"                              // e.g. a stray keystroke: no hidden query
        compare(App.articles.searchQuery, "")
        l.searchText = ""
    }

    // RILL-40: the article menu. Seed in All: Alpha one, Beta one, Alpha two, Alpha three (read), Beta two.
    function menuState(menu) {
        return JSON.stringify([menu.articleId, menu.aboveCount, menu.belowCount, menu.canGoToFeed, menu.canCopySite,
                               menu.canCopyFeed, menu.canRefresh, menu.feedTitle])
    }
    function menuItem(menu, name) {
        for (let i = 0; i < menu.count; ++i) if (menu.itemAt(i).objectName === name) return menu.itemAt(i)
        return null
    }
    function test_contextMenuFromKeyboardAndMouse() {
        const l = createTemporaryObject(comp, tc); verify(l)
        const menu = l.contextMenu; verify(menu)
        l.activate(1)                                   // Beta one, read now
        l.forceActiveFocus()
        keyClick(Qt.Key_F10, Qt.ShiftModifier)
        tryCompare(menu, "opened", true)
        verify(l.menuOpen)
        compare(menu.articleId, App.articles.articleIdAt(1))
        compare(menu.aboveCount, 1)                     // Alpha one
        compare(menu.belowCount, 2)                     // Alpha two and Beta two
        verify(menu.canGoToFeed); verify(menu.canCopyFeed); verify(!menu.canCopySite)   // the harness has no local provider to refresh
        const keyboard = menuState(menu)
        menu.close(); tryCompare(menu, "opened", false)
        const row = listView(l).itemAtIndex(1)
        mouseClick(row, row.width / 2, row.height / 2, Qt.RightButton)
        tryCompare(menu, "opened", true)
        compare(menuState(menu), keyboard)
        menu.close(); tryCompare(menu, "opened", false)
        l.forceActiveFocus()
        keyClick(Qt.Key_Menu)
        tryCompare(menu, "opened", true)
        compare(menuState(menu), keyboard)
        menu.close(); tryCompare(menu, "opened", false)
    }
    function test_contextMenuActsOnItsRowAfterSelectionMoves() {
        const l = createTemporaryObject(comp, tc); verify(l)
        const menu = l.contextMenu
        l.activate(0)                                   // Alpha one, read now
        const row = listView(l).itemAtIndex(2)          // Alpha two
        const target = App.articles.articleIdAt(2)
        mouseClick(row, row.width / 2, row.height / 2, Qt.RightButton)
        tryCompare(menu, "opened", true)
        compare(menu.articleId, target)
        compare(menu.aboveCount, 1)                     // Beta one
        compare(menu.belowCount, 1)                     // Beta two; Alpha three is read already
        l.activate(1)                                   // the selection moves while the menu is open: Beta one read
        const below = menuItem(menu, "markBelow"); verify(below); verify(below.enabled)
        below.triggered()
        tryCompare(menu, "opened", false)
        verify(!App.articles.isReadAt(2))               // the row the menu was opened on stays as it was
        verify(App.articles.isReadAt(3)); verify(App.articles.isReadAt(4))
        compare(App.undoMarkRead(), 1)
        verify(!App.articles.isReadAt(4)); verify(App.articles.isReadAt(3))
        // Nothing unread above any more: the item is there but disabled.
        mouseClick(row, row.width / 2, row.height / 2, Qt.RightButton)
        tryCompare(menu, "opened", true)
        compare(menu.aboveCount, 0)
        verify(!menuItem(menu, "markAbove").enabled)
        menu.close(); tryCompare(menu, "opened", false)
    }
    // Go to feed from a row that is not open opens the feed as the sidebar would: nothing is selected that the
    // article pane does not show, and nothing is marked read.
    function test_contextMenuGoesToFeed() {
        const l = createTemporaryObject(comp, tc); verify(l)
        const menu = l.contextMenu
        l.activate(0)                                   // Alpha one is open
        const row = listView(l).itemAtIndex(4)          // Beta two, unread and not open
        const target = App.articles.articleIdAt(4)
        mouseClick(row, row.width / 2, row.height / 2, Qt.RightButton)
        tryCompare(menu, "opened", true)
        const feed = menu.feedId
        menuItem(menu, "goToFeed").triggered()
        tryCompare(App, "viewKind", 5)
        compare(App.viewId, feed)
        compare(listView(l).currentIndex, -1)
        compare(l.currentArticleId, 0)
        verify(App.articles.rowForArticle(target) >= 0)
        verify(!App.articleDetails(target).isRead)
    }
    // In Unread, the mode Rill starts in, the article was read by opening it: it stays listed and selected in its
    // feed, and K moves on from it.
    function test_contextMenuGoesToFeedInUnread() {
        App.viewMode = 1
        tryCompare(App.articles, "count", 4)            // Alpha one, Beta one, Alpha two, Beta two
        const l = createTemporaryObject(comp, tc); verify(l)
        const menu = l.contextMenu
        l.activate(2)                                   // Alpha two, read now
        const target = l.currentArticleId
        const row = listView(l).itemAtIndex(2)
        mouseClick(row, row.width / 2, row.height / 2, Qt.RightButton)
        tryCompare(menu, "opened", true)
        menuItem(menu, "goToFeed").triggered()
        tryCompare(App, "viewKind", 5)
        compare(App.viewMode, 1)
        compare(l.currentArticleId, target)
        compare(App.articles.articleIdAt(listView(l).currentIndex), target)
        verify(App.articleDetails(target).isRead)
        l.previous()                                    // the next key: Alpha one, above it
        compare(App.articleDetails(l.currentArticleId).title, "Alpha one")
    }
}
