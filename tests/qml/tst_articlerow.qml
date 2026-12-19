import QtQuick
import QtTest
import Rill

TestCase {
    id: testCase
    name: "ArticleRow"
    when: windowShown
    width: 320; height: 100

    property int reads: 0
    property int stars: 0
    ArticleRow {
        id: row
        width: 320
        index: 0
        model: ({ articleId: 1, title: "Title", highlightedTitle: "", feedTitle: "Feed", author: "", publishedAt: 0, summary: "Sum", isRead: false, isStarred: false, url: "", feedId: 1, accountId: 1 })
        onReadToggled: reads++
        onStarToggled: stars++
    }

    function init() { reads = 0; stars = 0 }
    function test_unsupportedSwipesStayClosed() {
        const account = TestSeed.addRemoteAccount() // unknown provider
        const original = row.model
        try {
            row.wheelActive = true
            row.model = Object.assign({}, original, {accountId: account})
            compare(row.swipeOffset(90), 0)
            compare(row.swipeOffset(-90), 0)
            row.model = original
            compare(row.swipeOffset(90), 90)
            compare(row.swipeOffset(-90), -90)
        } finally {
            row.wheelActive = false
            row.model = original
            TestSeed.removeAccount(account)
        }
    }
    function test_hiddenTagFollowsRole_data() { return [{ tag: "dark-small", dark: true, size: 12 }, { tag: "light-large", dark: false, size: 20 }] }
    function test_hiddenTagFollowsRole(data) {
        const original = row.model
        try {
            testCase.visible = true                 // effective visibility needs a visible ancestor
            verify(TestSeed.setTheme(data.dark, data.size))
            const tag = findChild(row, "hiddenTag")
            verify(!tag.visible)
            row.model = Object.assign({}, original, {hiddenByRule: true, feedTitle: "A feed with a long name that has to elide"})
            verify(tag.visible)
            const feedTitle = tag.parent.children[0]
            verify(feedTitle.width + tag.width + 6 <= tag.parent.width + 1)
            verify(tag.text.indexOf("Hidden") >= 0)
        } finally {
            testCase.visible = false
            row.model = original
            TestSeed.setTheme(true, 12)
        }
    }
    function test_actionThresholds() {
        compare(row.actionFor(10), "")
        compare(row.actionFor(63), "")
        compare(row.actionFor(64), "read")
        compare(row.actionFor(-64), "star")
        compare(row.actionFor(-200), "star")
    }
    function test_finishDragEmitsAndSnapsBack() {
        row.finishDrag(80)
        compare(reads, 1); compare(stars, 0)
        tryCompare(row, "offset", 0, 2000)
        row.finishDrag(-80)
        compare(stars, 1)
        tryCompare(row, "offset", 0, 2000)
        row.finishDrag(20)
        compare(reads, 1); compare(stars, 1)
    }
    function test_revealProgress() {
        row.offset = 32
        fuzzyCompare(row.revealProgress, 0.5, 0.01)
        row.offset = -64
        fuzzyCompare(row.revealProgress, 1.0, 0.01)
        row.offset = 0
    }
    function test_wheelActiveSkipsSpringLag() {
        // While a wheel-driven swipe is in flight the content's x must track the offset exactly,
        // not lag behind through the drag-release spring (which only applies once the finger/wheel
        // gesture has ended).
        row.wheelActive = true
        row.offset = 40
        compare(row.contentX, 40)
        row.wheelActive = false
        row.offset = 0
    }
    // App L14: only the escaped, highlighted search title is rich text; a raw title never is.
    function test_rawTitleIsPlainText() {
        const r = createTemporaryQmlObject('import Rill; ArticleRow { width: 320; index: 0; model: ({ articleId: 2, title: "<img src=x>T", highlightedTitle: "", feedTitle: "<b>F</b>", author: "", publishedAt: 0, summary: "<i>S</i>", isRead: false, isStarred: false, url: "", feedId: 1, accountId: 1 }) }', this)
        const texts = []
        ;(function walk(it) { for (let i = 0; i < it.children.length; ++i) { const c = it.children[i]; if (c.textFormat !== undefined && /[<]/.test(c.text)) texts.push(c); walk(c) } })(r)
        compare(texts.length, 3)
        for (const t of texts) compare(t.textFormat, Text.PlainText)
        r.model = ({ articleId: 2, title: "T", highlightedTitle: "<b>T</b>", feedTitle: "F", author: "", publishedAt: 0, summary: "", isRead: false, isStarred: false, url: "", feedId: 1, accountId: 1 })
        compare(texts[1].textFormat, Text.StyledText)
    }
}
