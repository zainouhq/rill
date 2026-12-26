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

    // Exercise tall localized dates even if the host uses Latin month names.
    property string sampleDate: ""
    Binding {
        target: testCase.findChild(row, "storyTime")
        property: "text"
        value: testCase.sampleDate
        when: testCase.sampleDate !== ""
    }
    function init() { reads = 0; stars = 0 }

    function test_titleAndMetadata_data() {
        const cases = []
        for (const size of [9, 12, 16, 20])
            for (const compact of [false, true])
                cases.push({tag: (compact ? "compact-" : "standard-") + size, size, compact})
        return cases
    }
    function test_titleAndMetadata(data) {
        const original = row.model
        try {
            testCase.visible = true
            verify(TestSeed.setTheme(data.size <= 12, data.size))
            App.settings.compactList = data.compact
            row.width = 260
            const title = findChild(row, "storyTitle")
            const source = findChild(row, "storySource")
            const summary = findChild(row, "storySummary")
            const star = findChild(row, "storyStar")
            const time = findChild(row, "storyTime")
            verify(title && source && summary && star && time)
            verify(title.font.weight >= Font.DemiBold)
            compare(summary.visible, !data.compact)
            const shortHeight = row.height
            const sourceWidth = source.width
            row.model = Object.assign({}, original, {summary: ""})
            verify(!summary.visible)
            compare(row.height, shortHeight)
            row.model = Object.assign({}, original, {feedTitle: "A very long feed name ".repeat(5) + "\nSecond\nThird\nFourth",
                title: "Long title ".repeat(15), isStarred: true, publishedAt: 1700000000})
            compare(row.height, shortHeight)
            compare(source.lineCount, 1)
            compare(title.lineCount, data.compact ? 1 : 2)
            verify(!summary.visible)
            verify(title.mapToItem(row, 0, title.paintedHeight).y < row.height)
            verify(time.text.length > 0 && !time.truncated)
            verify(waitForRendering(row))
            verify(data.compact ? title.mapToItem(time, 0, title.paintedHeight).y <= 0
                                : time.mapToItem(title, 0, time.paintedHeight).y <= 0,
                   "The localized date overlaps the title")
            verify(time.mapToItem(row, 0, time.paintedHeight).y <= row.height)
            verify(source.width > 0 && source.width <= sourceWidth)
            verify(source.mapToItem(star, source.width, 0).x <= 0)
            verify(star.mapToItem(time, star.width, 0).x <= 0)
            verify(time.mapToItem(row, time.width, 0).x < row.width)
            const reserved = source.width
            row.model = Object.assign({}, row.model, {isStarred: false})
            compare(source.width, reserved)

            // A fallback font can have taller line boxes than the UI font.
            for (const [locale, sample] of [["my_MM", "မြန်မာစာ"], ["bo_CN", "བོད་ཡིག་"]]) {
                if (data.compact)
                    sampleDate = new Date(1700000000000).toLocaleDateString(Qt.locale(locale), "MMM d")
                for (const text of [sample, sample.repeat(20)]) {
                    row.model = Object.assign({}, original, {feedTitle: sample, title: text, summary: sample})
                    verify(waitForRendering(row))
                    compare(row.height, shortHeight)
                    if (text !== sample) compare(title.lineCount, data.compact ? 1 : 2)
                    if (data.compact) {
                        compare(time.text, sampleDate)
                        verify(title.mapToItem(time, 0, title.paintedHeight).y <= 0)
                        verify(time.mapToItem(row, 0, time.paintedHeight).y <= row.height)
                    }
                    let bottom = 0
                    for (const part of data.compact ? [title, source] : [source, title, summary]) {
                        if (!part.visible) continue
                        const top = part.mapToItem(row, 0, 0).y
                        verify(top >= bottom, part.objectName + " overlaps the previous line")
                        bottom = top + part.paintedHeight
                    }
                    verify(bottom <= row.height)
                }
            }
        } finally {
            row.width = 320
            row.model = original
            sampleDate = ""
            App.settings.compactList = false
            TestSeed.setTheme(true, 12)
            testCase.visible = false
        }
    }
    function test_generatedLightPalette() {
        const original = row.model
        const dark = Theme.dark
        const motion = Style.reduceMotion
        try {
            // Generated Solarized Light has no separate metadata or bright text tokens.
            const palette = 'accent = "#268bd2"\nselection = "#eee8d5"\nbackground = "#fdf6e3"\nforeground = "#657b83"\n'
            verify(TestSeed.writeTempFile("colors.toml", palette).length > 0)
            verify(TestSeed.setTheme(false, 12))
            Style.reduceMotion = true
            row.model = Object.assign({}, original, {isRead: true, publishedAt: 1700000000})
            row.selected = true
            for (const focused of [true, false]) {
                row.paneFocused = focused
                const bg = Style.luminance(row.surface)
                for (const name of ["storySource", "storyTime", "storySummary", "storyTitle"]) {
                    const fg = Style.luminance(findChild(row, name).color)
                    const ratio = (Math.max(bg, fg) + 0.05) / (Math.min(bg, fg) + 0.05)
                    verify(ratio >= 4.5, name + " contrast " + ratio)
                }
            }
        } finally {
            row.selected = row.paneFocused = false
            row.model = original
            Style.reduceMotion = motion
            TestSeed.clearDesktopLibrary(0, dark)
        }
    }

    // Without a dot, gray text and dimmed pictures are what tells a read story from an unread one.
    function test_readRowsFade_data() {
        const palette = (accent, selection, background, foreground) =>
            `accent = "${accent}"\nselection = "${selection}"\nbackground = "${background}"\nforeground = "${foreground}"\nbright_foreground = "${foreground}"\n`
        return [
            { tag: "dark", dark: true, colors: "" }, { tag: "light", dark: false, colors: "" },
            // These palettes use one color for normal and bright text.
            { tag: "rose-pine", dark: false, colors: palette("#56949f", "#dfdad9", "#faf4ed", "#575279") },
            { tag: "everforest", dark: true, colors: palette("#7fbbb3", "#475258", "#2d353b", "#d3c6aa") }]
    }
    function test_readRowsFade(data) {
        const original = row.model
        const dark = Theme.dark
        const motion = Style.reduceMotion
        const names = ["storySource", "storyTime", "storySummary", "storyTitle"]
        try {
            if (data.colors) verify(TestSeed.writeTempFile("colors.toml", data.colors).length > 0)
            verify(TestSeed.setTheme(data.dark, 12))
            Style.reduceMotion = true
            const icon = findChild(row, "storyFeedIcon")
            for (const [selected, focused] of [[false, false], [true, false], [true, true]]) {
                row.selected = selected
                row.paneFocused = focused
                row.model = Object.assign({}, original, {isRead: false, publishedAt: 1700000000})
                compare(row.readness, 0)
                compare(icon.opacity, 1)
                const unread = Style.contrast(findChild(row, "storyTitle").color, row.surface)
                row.model = Object.assign({}, row.model, {isRead: true})
                compare(row.readness, 1)
                verify(icon.opacity < 0.7)
                for (const name of names) {
                    const ratio = Style.contrast(findChild(row, name).color, row.surface)
                    verify(ratio >= 4.5, name + " contrast " + ratio)
                    verify(ratio < 4.8, name + " is not faded: " + ratio)
                }
                if (!selected) verify(unread / 4.5 > 1.4, "Read and unread titles look alike: " + unread)
            }
        } finally {
            row.selected = row.paneFocused = false
            row.model = original
            Style.reduceMotion = motion
            TestSeed.clearDesktopLibrary(0, dark)
        }
    }
    function test_markingReadFadesAndBack() {
        const original = row.model
        try {
            row.model = Object.assign({}, original, {isRead: true})
            tryVerify(() => row.readness > 0 && row.readness < 1)
            row.model = original                    // marked unread again halfway
            tryCompare(row, "readness", 0)
            verify(Qt.colorEqual(findChild(row, "storyTitle").color, Theme.brightForeground))
        } finally { row.model = original }
    }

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
            row.width = 340                         // room for the word beside a date at 20 px
            const tag = findChild(row, "hiddenTag")
            verify(!tag.visible)
            row.model = Object.assign({}, original, {hiddenByRule: true, isStarred: true, publishedAt: 1700000000,
                                          feedTitle: "A feed with a long name that has to elide"})
            verify(tag.visible)
            const feedTitle = tag.parent.children[0]
            verify(feedTitle.width + tag.width + 6 <= tag.parent.width + 1)
            verify(tag.text.indexOf("Hidden") >= 0)
            row.width = Style.listMin
            verify(feedTitle.width >= Style.px(36))
            verify(tag.visible && tag.Accessible.name === "Hidden")
            verify(tag.x >= feedTitle.width && tag.x + tag.width <= findChild(row, "storyStar").x)
        } finally {
            row.width = 320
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
