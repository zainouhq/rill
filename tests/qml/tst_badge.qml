import QtQuick
import QtTest
import Rill

TestCase {
    name: "Badge"
    when: windowShown
    width: 200; height: 100

    Badge { id: badge; value: 0 }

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
}
