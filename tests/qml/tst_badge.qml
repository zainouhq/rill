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
        tryCompare(badge, "shownText", "")             // after the last frame: tryCompare takes 0.00001 for 0
        compare(badge.scale, 0)
        badge.value = 3
        tryCompare(badge, "shownText", "3")
    }
    function test_quickChangesDoNotQueue() {
        badge.value = 128
        tryCompare(badge, "rolling", false); compare(badge.shownText, "128")
        const spy = createTemporaryObject(spyComp, tc, { target: badge })
        badge.value = 127
        verify(badge.rolling)
        badge.value = 126
        badge.value = 99
        compare(badge.shownText, "99")
        tryCompare(badge, "rolling", false)
        compare(spy.count, 2)                    // one roll: started, then stopped
        compare(badge.shownText, "99")
    }
    function test_zeroKeepsDigitsWhileScalingAway() {
        badge.value = 3
        tryCompare(badge, "scale", 1); tryCompare(badge, "rolling", false)
        badge.value = 0
        verify(badge.scale > 0); compare(badge.shownText, "3")
        tryCompare(badge, "shownText", "")
        compare(badge.scale, 0)
        // Coming back before it is gone shows the new count.
        badge.value = 4
        tryCompare(badge, "scale", 1)
        badge.value = 0
        badge.value = 5
        tryCompare(badge, "scale", 1); tryCompare(badge, "rolling", false)
        compare(badge.shownText, "5")
    }
    function test_reduceMotionChangesAtOnce() {
        badge.value = 8
        tryCompare(badge, "scale", 1); tryCompare(badge, "rolling", false)
        const before = Style.reduceMotion
        Style.reduceMotion = true
        try {
            badge.value = 7
            verify(!badge.rolling); compare(badge.shownText, "7")
            badge.value = 0
            compare(badge.scale, 0); compare(badge.shownText, "")
        } finally { Style.reduceMotion = before }
    }
    Component { id: spyComp; SignalSpy { signalName: "rollingChanged" } }
}
