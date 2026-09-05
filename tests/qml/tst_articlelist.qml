import QtQuick
import QtTest
import Rill

TestCase {
    id: tc
    name: "ArticleList"
    when: windowShown
    width: 400; height: 600

    Component { id: comp; ArticleList { width: 360; height: 600 } }

    // QtQuickTest runs test functions in alphabetical order, not declaration order, and
    // App's models wrap one Store shared by the whole test binary: activating a row
    // permanently marks it read. Restore the fixed seed's read/starred state before every
    // test so each function's exact row/count assertions hold regardless of what earlier
    // tests (in this file or another) did.
    function init() { TestSeed.resetArticles(); App.selectView(3, 0); tryCompare(App.articles, "count", 5) }   // All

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
        App.selectView(0, 0)                            // Unread: 4 rows (Alpha three is read)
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
}
