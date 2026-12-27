import QtQuick
import QtTest
import Rill

TestCase {
    id: tc
    name: "Badge"
    when: windowShown
    width: 200; height: 100

    property int count: 42
    Badge { id: badge; value: tc.count }

    function test_updatesImmediately() {
        compare(badge.text, "42")
        tc.count = 128
        compare(badge.text, "128")
        tc.count = 127
        compare(badge.text, "127")
        tc.count = 9
        compare(badge.text, "9")
        tc.count = 10
        compare(badge.text, "10")
        tc.count = 0
        compare(badge.text, "")
        tc.count = 3
        compare(badge.text, "3")
        compare(badge.scale, 1)
    }
}
