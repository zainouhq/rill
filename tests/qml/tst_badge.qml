import QtQuick
import QtTest
import Rill

TestCase {
    id: tc
    name: "Badge"
    when: windowShown
    width: 200; height: 100

    Badge { id: badge; value: 0 }
    Component { id: boundComp; Badge { value: tc.seeded } }
    property int seeded: 42

    function test_hiddenAtZeroShownAboveZero() {
        compare(badge.value, 0)
        tryCompare(badge, "scale", 0)
        badge.value = 5
        tryCompare(badge, "scale", 1)
        tryCompare(badge, "shownText", "5")
    }
    function test_rollsToNewValue() {
        badge.value = 5
        tryCompare(badge, "shownText", "5")
        badge.value = 12
        tryCompare(badge, "shownText", "12", 2000)
        badge.value = 0
        tryCompare(badge, "scale", 0, 2000)
    }
    function test_noRollOnCreation() {
        // A delegate's badge gets its first value from a binding while it is being created: show it, don't roll n→n.
        const b = createTemporaryObject(boundComp, tc)
        compare(b.shownText, "42"); verify(!b.rolling)
        wait(30); verify(!b.rolling); compare(b.shownText, "42")
        tc.seeded = 43
        verify(b.rolling); tryCompare(b, "shownText", "43")
    }
    function test_hideThenShowStartsEmpty() {
        badge.value = 7
        tryCompare(badge, "shownText", "7")
        badge.value = 0
        tryCompare(badge, "scale", 0)
        compare(badge.shownText, "")
        badge.value = 3
        tryCompare(badge, "shownText", "3")
    }
}
