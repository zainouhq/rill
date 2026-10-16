import QtQuick
import QtTest
import Rill

TestCase {
    id: tc
    name: "ArticleList"
    when: windowShown
    width: 400; height: 600

    Component { id: comp; ArticleList { width: 360; height: 600 } }
    Component { id: shortComp; ArticleList { width: 360; height: 300 } }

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
    function cleanup() { if (bulkFeed > 0) { App.selectView(3, 0); TestSeed.removeFeed(bulkFeed); bulkFeed = 0 } }

    function test_seedIsVisibleNewestFirst() {
        const l = createTemporaryObject(comp, tc); verify(l)
        compare(App.articles.count, 5)
        compare(App.articleDetails(App.articles.articleIdAt(0)).title, "Alpha one")
        compare(App.articleDetails(App.articles.articleIdAt(1)).title, "Beta one")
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
}
