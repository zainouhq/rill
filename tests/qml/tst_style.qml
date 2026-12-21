import QtQuick
import QtTest
import Rill

TestCase {
    id: tc
    name: "Style"
    Component { id: desktop; DesktopStyle {} }
    function profile(platform) {
        return createTemporaryObject(desktop, tc, {platform: platform})
    }
    function test_desktopProfiles() {
        compare(Style.modeFor(699), 1)
        compare(Style.modeFor(700), 2)
        compare(Style.modeFor(1099), 2)
        compare(Style.modeFor(1100), 3)

        const omarchy = profile("omarchy")
        const mac = profile("macos")
        const windows = profile("windows")
        const generic = profile("unknown")
        compare(omarchy.selectionRadius, 0)
        compare(mac.selectionRadius, 9)
        compare(windows.selectionRadius, 5)
        compare(generic.selectionRadius, 0)
        compare(omarchy.uiFamily, Theme.fontFamily)
        compare(generic.uiFamily, omarchy.uiFamily)
        compare(mac.uiFamily, Theme.systemFontFamily)
        compare(windows.uiFamily, mac.uiFamily)
        compare(mac.selectionFill, Theme.selection)
        compare(windows.selectionFill, Theme.withAlpha(Theme.accent, 0.18))
        compare(omarchy.selectionFill, Theme.selection)
        compare(generic.selectionFill, Theme.withAlpha(Theme.foreground, 0.18))
        compare(Style.rowHeight, Style.desktop.standardRowHeight)
        for (const style of [omarchy, mac, windows, generic]) {
            verify(style.uiFamily.length > 0)
            compare(style.readingFamily, Theme.readingFontFamily)
            verify(style.focusWidth > 0)
            verify(style.selectionFill.a > 0)
        }
    }
    function test_liveProfiles() {
        const mac = profile("macos")
        const omarchy = profile("omarchy")
        const defaultFont = App.settings.readingFont
        const ui = mac.uiFamily
        try {
            App.settings.readingFont = "Literata"
            compare(mac.readingFamily, "Literata")
            compare(omarchy.readingFamily, "Literata")
            compare(mac.uiFamily, ui)
            const selected = String(mac.selectionFill)
            verify(TestSeed.setTheme(false, 20))
            verify(String(mac.selectionFill) !== selected)
            compare(mac.selectionFill, Theme.selection)
            compare(omarchy.standardRowHeight, 132)
            compare(Style.rowHeight, Style.desktop.macOS ? 145 : Style.desktop.windows ? 135 : 132)
            verify(TestSeed.setTheme(true, 9))
            compare(omarchy.standardRowHeight, 79)
            compare(Style.px(12), 9)
            compare(Style.fit(28), 28)
            compare(mac.readingFamily, "Literata")
        } finally {
            App.settings.readingFont = defaultFont
            TestSeed.setTheme(true, 12)
        }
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
