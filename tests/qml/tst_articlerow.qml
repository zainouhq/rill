import QtQuick
import QtTest
import Rill

TestCase {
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
}
