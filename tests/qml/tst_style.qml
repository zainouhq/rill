import QtQuick
import QtTest
import Rill

TestCase {
    name: "Style"
    function test_modeBoundaries() {
        compare(Style.modeFor(1100), 3)
        compare(Style.modeFor(1099), 2)
        compare(Style.modeFor(700), 2)
        compare(Style.modeFor(699), 1)
    }
    function test_reduceMotionZeroesDurations() {
        Style.reduceMotion = false
        compare(Style.d(300), 300)
        Style.reduceMotion = true
        compare(Style.d(300), 0)
        Style.reduceMotion = false
    }
    function test_curvesAreBezierSplines() {
        compare(Style.easeOutQuint.length, 6)
        compare(Style.easeOutQuint[0], 0.23)
        compare(Style.almostLinear[1], 0.5)
        verify(Style.paneSlide <= 350 && Style.articleIn <= 350 && Style.fade <= 350)
    }
    function test_relativeTime() {
        const now = Date.now() / 1000
        compare(Style.relativeTime(now - 10), "now")
        compare(Style.relativeTime(now - 120), "2m")
        compare(Style.relativeTime(now - 7200), "2h")
        compare(Style.relativeTime(now - 86400 * 3), "3d")
        compare(Style.relativeTime(0), "")
    }
    // L9: relative timestamps re-evaluate every minute instead of freezing at their first value.
    function test_relativeTimeBindingsTick() {
        const t = createTemporaryQmlObject('import QtQuick; import Rill; Text { property real at: 0; text: Style.relativeTime(at) }', this)
        t.at = Date.now() / 1000 - 59.8
        compare(t.text, "now")
        wait(300)
        Style.minuteTick++                              // what the minute timer does
        compare(t.text, "1m")
    }
}
