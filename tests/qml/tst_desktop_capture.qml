import QtQuick
import QtTest
import QtWebEngine
import Rill

// See docs/desktop-ui-verification.md for native captures. Without RILL_CAPTURE_DIR
// the same windows and assertions run without writing images.
TestCase {
    id: tc
    name: "DesktopCapture"
    when: windowShown
    ReaderWindows { id: readers; testCase: tc }
    property Main readerWindow
    property string preview: ""
    Binding { target: Style.desktop; property: "platform"; value: tc.preview; when: tc.preview !== "" }

    property int account: 0
    property int interval
    property bool motion
    property bool compact
    property bool fallbackDark
    property bool systemTheme
    function initTestCase() {
        interval = App.settings.refreshIntervalMinutes
        motion = App.settings.reduceMotion
        compact = App.settings.compactList
        fallbackDark = Theme.dark
        App.settings.refreshIntervalMinutes = 0
        App.settings.reduceMotion = true
        App.settings.compactList = false
        TestSeed.setSeedSubscriptions(false)
    }
    // Removing the open story or changing the theme can queue new WebEngine
    // work. Wait for Quick Test to destroy the previous window first.
    function resetLibrary() {
        tryCompare(tc, "readerWindow", null)
        App.accountFilter = 0
        TestSeed.clearDesktopLibrary(account, fallbackDark)
        account = 0
    }
    function init() {
        resetLibrary()
        App.viewMode = 1
        App.selectView(3, 0)
        tryCompare(App.articles, "count", 0)
        verify(App.showWelcome)
    }
    function cleanupTestCase() {
        resetLibrary()
        TestSeed.setSeedSubscriptions(true)
        App.viewMode = 0
        App.selectView(3, 0)
        App.settings.refreshIntervalMinutes = interval
        App.settings.reduceMotion = motion
        App.settings.compactList = compact
        tryCompare(App.articles, "count", 5)
        verify(!Theme.omarchy)
        compare(Theme.dark, fallbackDark)
        compare(Theme.textSize, 12)
    }
    function cleanup() {
        preview = ""
        readers.closeAll()
    }

    function appearance(dark, size) {
        if (systemTheme) verify(TestSeed.setTheme(dark, size))
        else verify(TestSeed.writeDesktopTheme(dark, size))
        tryCompare(Theme, "omarchy", !systemTheme)
        tryCompare(Theme, "dark", dark)
        tryCompare(Theme, "textSize", size)
    }
    function test_settingsCategories() {
        const win = readers.create(1280, 800, true)
        readers.activate(win)
        const page = win.parts.settings
        const largest = [1810, 2000]
        // macOS and Windows keep a window on its screen. Leave room for the title bar and the system's own bars.
        if (["cocoa", "windows"].includes(Qt.platform.pluginName)) {
            largest[0] = Math.min(largest[0], win.Screen.width)
            largest[1] = Math.min(largest[1], win.Screen.height - 200)
        }
        for (const dark of [false, true]) {
            verify(TestSeed.setTheme(dark, 20))
            for (const [w, h] of [largest, [1280, 800], [480, 400]]) {
                win.width = w
                win.height = h
                tryCompare(page, "width", w)
                page.show()
                tryCompare(page, "opacity", 1)
                const accounts = findChild(page, "settingsAccounts")
                accounts.Accessible.pressAction()
                tryVerify(() => findChild(page, "accountsSection").visible)
                waitForRendering(page)
                capture(win, "accounts-" + (dark ? "dark" : "light"), w, h)
                page.close()
            }
        }
        for (const profile of ["omarchy", "macos", "windows"]) {
            preview = profile
            for (const width of [1280, 480]) {
                win.width = width
                tryCompare(page, "width", width)
                page.show()
                waitForRendering(page)
                const reading = findChild(page, "settingsReading")
                mouseClick(reading)
                compare(win.activeFocusItem.glyph, "Editorial", profile + " at " + width)
                keyClick(Qt.Key_PageDown, Qt.ControlModifier)
                compare(win.activeFocusItem.objectName, "remoteImages")
                if (width === 480) {
                    mouseClick(findChild(page, "settingsBack"))
                    compare(win.activeFocusItem.glyph, "Images & storage")
                    keyClick(Qt.Key_Return)
                    compare(win.activeFocusItem.objectName, "remoteImages")
                }
                keyClick(Qt.Key_Escape)
                verify(!page.open)
            }
        }
        preview = ""
        verify(TestSeed.setTheme(true, 12))
    }
    property int sample: 0
    function samplePage(web, exposed) {
        const tag = "rill-capture-" + (++sample) + ":"
        web.runJavaScript(`(() => {
            const report = () => document.title = "${tag}" + JSON.stringify([
                document.images[0]?.naturalWidth, getComputedStyle(document.documentElement).colorScheme,
                visualViewport.width, visualViewport.height])
            if (${exposed}) requestAnimationFrame(() => requestAnimationFrame(report))
            else report()
        })()`, WebEngineScript.ApplicationWorld)
        return tag
    }
    function checkPage(web, exposed) {
        // Qt 6.9 can paint a 480 px item as 481.6 CSS px at 125%. Match
        // device pixels before integer CSS rounding, allowing one per edge.
        const dpr = web.Screen.devicePixelRatio
        function viewportMatches(css, logical) {
            const rendered = css * web.zoomFactor
            if (Number.isInteger(dpr)) return Math.abs(rendered - logical) <= 1
            return Math.abs(Math.round(rendered * dpr) - Math.ceil(logical * dpr)) <= 2
        }
        if (exposed) tryVerify(() => viewportMatches(web.contentsSize.width, web.width))
        // A font change can resize just the header. Chromium can paint the
        // previous viewport even after the document and its width have settled.
        let tag = samplePage(web, exposed)
        let page
        tryVerify(() => {
            if (!web.title.startsWith(tag)) return false
            page = JSON.parse(web.title.slice(tag.length))
            if (!exposed || (viewportMatches(page[2], web.width) && viewportMatches(page[3], web.height)))
                return true
            tag = samplePage(web, exposed)
            return false
        }, 5000, "Waiting for a painted page matching the reader viewport")
        compare(page[0], 960)
        compare(page[1], Theme.dark ? "dark" : "light")
    }
    function checkReader(win, id, pane) {
        const view = win.parts.view
        const list = win.parts.list
        readers.waitForDocument(view)
        checkPage(view.scrollTarget(), win.visiblePanes().includes(3))
        compare(win.currentArticleId, id)
        compare(view.info.id, id)
        compare(list.currentArticleId, id)
        compare(list.currentIndex, 0)
        const rows = Array.from(list.children).find(child => child.model === App.articles)
        tryVerify(() => rows.currentItem && rows.currentItem.selected)
        compare(rows.currentItem.model.articleId, id)
        compare(rows.currentItem.height, Style.rowHeight)
        compare(win.focusedPane, pane)
        const focused = pane === 2 ? list : view
        tryCompare(win, "active", true)
        tryCompare(focused, "activeFocus", true)
        if (pane === 2) {
            const row = rows.currentItem
            const edge = findChild(row, "storyEdge")
            verify(edge && edge.active)
            compare(edge.width, Style.desktop.rowEdge)
            if (Style.desktop.windows)
                verify(edge.height > 0 && Math.abs(2 * edge.y + edge.height - row.height) <= 1)
            else compare(edge.height, row.height)
            verify(row.focused && row.surface !== Theme.background)
            for (const name of ["storySource", "storyTitle", "storyTime"]) {
                const ink = Style.luminance(findChild(row, name).color)
                const paper = Style.luminance(row.surface)
                verify((Math.max(ink, paper) + 0.05) / (Math.min(ink, paper) + 0.05) >= 4.5, name)
            }
        } else {
            const inset = Array.from(focused.children).find(child => child instanceof FocusInset)
            verify(inset && inset.active)
            compare(inset.height, Style.desktop.focusWidth)
        }
        compare(win.color, Theme.background)
        compare(win.font.family, Style.desktop.uiFamily)
        compare(win.font.pixelSize, Style.px(13))
        compare(list.color, Theme.background)
        compare(view.color, Theme.background)
        return rows
    }
    function checkReachable(win, button) {
        verify(button.visible && button.enabled)
        // The Mac toolbar lives above ApplicationWindow.contentItem.
        const bounds = button.mapToItem(null, 0, 0, button.width, button.height)
        verify(bounds.x >= 0 && bounds.y >= 0)
        verify(bounds.x + bounds.width <= win.width && bounds.y + bounds.height <= win.height)
        verify(bounds.width >= 24 && bounds.height >= 24)
    }
    function checkStoryButtons(win, lead) {
        const buttons = []
        function visit(item) {
            for (const child of item.children) {
                if (!child.visible) continue
                if (child instanceof ToolButton) {
                    checkReachable(win, child)
                    verify(child.Accessible.name.length > 0)
                    buttons.push(child)
                } else visit(child)
            }
        }
        visit(win.parts.view.toolbar)
        // Windows places Mark in a slot inside the right-hand command group.
        verify(buttons.some(button => button.label === "Mark unread (M)"))
        const star = buttons.find(button => button.label === "Star (S)")
        verify(star && !star.Accessible.checked)
        mouseClick(star)
        tryVerify(() => star.Accessible.checked && App.articleDetails(lead).isStarred)
        keyClick(Qt.Key_S)
        verify(!star.Accessible.checked && !App.articleDetails(lead).isStarred)
    }
    function checkProfileText(win) {
        const list = win.parts.list
        const search = findChild(list, "exactSearch").parent
        const input = Array.from(search.children).find(child => child instanceof TextInput)
        const entry = findChild(list.contextMenu, "goToFeed")
        const toolbar = win.parts.view.toolbar
        const status = Array.from(toolbar.children).find(child => child instanceof Text)
        for (const label of [input, findChild(search, "exactSearch"), entry.contentItem, status,
                             findChild(list, "retryRefresh"), findChild(win.parts.view, "loadImagesOnce")])
            compare(label.font.family, Style.desktop.uiFamily)
    }
    function capture(win, name, width = 1280, height = 800) {
        compare(win.width, width)
        compare(win.height, height)
        compare(preview, "")
        const file = (systemTheme ? "system-" : "") + name + "-" + width + "x" + height
        verify(TestSeed.capture(win, file, Style.desktop.platform), "Could not capture " + file)
    }
    function checkStandard(rows) {
        // Count only rows fully inside the viewport.
        const platform = Style.desktop.platform
        const expected = platform === "macos" ? 7 : platform === "windows" ? 8 : 9
        if (platform === "omarchy") {
            compare(Style.rowHeight, 79)
            compare(rows.y, 49)
            compare(rows.height, 9 * 79)
        }
        if (!preview) compare(Math.floor(rows.height / Style.rowHeight), expected)
        tryVerify(() => rows.itemAtIndex(expected - 1) !== null)
        for (let i = 0; i < expected; ++i) {
            const row = rows.itemAtIndex(i)
            verify(row && row.y >= rows.contentY && row.y + row.height <= rows.contentY + rows.height)
        }
    }
    function checkCompact(win, lead, name) {
        try {
            const document = win.parts.view.renderGeneration
            App.settings.compactList = true
            const rows = checkReader(win, lead, 2)
            compare(win.parts.view.renderGeneration, document)
            if (Style.desktop.platform === "omarchy") compare(Style.rowHeight, 47)
            verify(Style.rowHeight >= 47 && Style.rowHeight < Style.desktop.standardRowHeight)
            verify(findChild(win.contentItem, "shortcutHints").visible)
            tryVerify(() => rows.itemAtIndex(11) && rows.itemAtIndex(11).y + Style.rowHeight <= rows.contentY + rows.height)
            for (let i = 0; i < 12; ++i) {
                const row = rows.itemAtIndex(i)
                verify(row && row.y >= rows.contentY && row.y + row.height <= rows.contentY + rows.height)
                const title = findChild(row, "storyTitle")
                const source = findChild(row, "storySource")
                const time = findChild(row, "storyTime")
                compare(title.lineCount, 1)
                verify(title.visible && source.visible && time.visible && !time.truncated)
                verify(!findChild(row, "storySummary").visible)
                verify(title.mapToItem(source, 0, title.paintedHeight).y <= 0)
                verify(source.mapToItem(row, 0, source.paintedHeight).y < row.height)
            }
            if (name) capture(win, name)
        } finally {
            App.settings.compactList = false
        }
    }
    function test_desktopCapture_data() {
        return [{tag: "system", system: true}, {tag: "omarchy", system: false}]
    }
    function test_desktopCapture(data) {
        failOnWarning(/Sidebar.qml:.*Binding loop detected for property "width"/)
        systemTheme = data.system
        appearance(false, 12)
        const host = Qt.platform.os === "osx" ? "macos" : Qt.platform.os
        compare(Style.desktop.platform, systemTheme ? host : "omarchy")
        const win = readers.create(1280, 800, true)
        readerWindow = win
        readers.activate(win)
        tryCompare(findChild(win.contentItem, "welcomeSubscribe"), "activeFocus", true)
        verify(Style.reduceMotion && !App.syncing)
        verify(win.welcome)
        for (const name of ["welcomeSubscribe", "welcomeImport", "welcomeConnect"]) {
            const action = findChild(win.contentItem, name)
            checkReachable(win, action)
            verify(action.Accessible.name.length > 0)
        }
        capture(win, "empty")
        win.width = win.minimumWidth
        win.height = win.minimumHeight
        appearance(false, 20)
        const welcome = findChild(win.contentItem, "firstLaunch")
        tryCompare(welcome, "width", 480)
        tryCompare(welcome, "height", 400)
        tryVerify(() => welcome.contentHeight <= welcome.height)
        checkReachable(win, findChild(welcome, "welcomeSettings"))
        capture(win, "empty", 480, 400)
        appearance(false, 12)
        win.width = 1280
        win.height = 800
        tryCompare(welcome, "width", 1280)
        tryCompare(welcome, "height", 800)

        account = TestSeed.addDesktopLibrary()
        verify(account > 0)
        App.accountFilter = account
        tryCompare(App.articles, "count", 12)
        App.setStarred(App.articles.articleIdAt(1), true)
        App.setStarred(App.articles.articleIdAt(5), true)
        const lead = App.articles.articleIdAt(0)
        const next = App.articles.articleIdAt(1)
        const story = App.articleDetails(lead)
        compare(story.title, "A river in the high meadows")
        compare(story.feedTitle, "North Country")
        compare(Style.relativeTime(story.publishedAt), "6m")
        compare(App.articleDetails(App.articles.articleIdAt(9)).summary, "")
        verify(App.articleDetails(App.articles.articleIdAt(10)).title.length > 100)
        keyClick(Qt.Key_J)
        checkStandard(checkReader(win, lead, 2))
        capture(win, "light")
        checkCompact(win, lead, "compact-light")
        appearance(true, 12)
        const rows = checkReader(win, lead, 2)
        checkStandard(rows)
        capture(win, "dark")
        keyClick(Qt.Key_Comma, Qt.ControlModifier)
        tryVerify(() => win.parts.settings.open && win.parts.settings.activeFocus)
        capture(win, "settings")
        keyClick(Qt.Key_Escape)
        tryVerify(() => !win.modal && win.parts.list.activeFocus)
        keyClick(Qt.Key_Question)
        tryVerify(() => win.shortcutsDialog.open && win.shortcutsDialog.opacity === 1)
        capture(win, "shortcuts")
        keyClick(Qt.Key_Escape)
        tryVerify(() => !win.modal && win.parts.list.activeFocus)
        // Keep the illustrated story open while showing the longest rows.
        rows.positionViewAtEnd()
        tryVerify(() => rows.atYEnd && rows.itemAtIndex(11))
        const last = rows.itemAtIndex(11)
        verify(last.model.title.length > 100 && !last.model.summary)
        verify(last.y >= rows.contentY && last.y + last.height <= rows.contentY + rows.height)
        capture(win, "stories")
        rows.positionViewAtBeginning()
        tryVerify(() => rows.atYBeginning)
        checkCompact(win, lead, "compact")
        if (!systemTheme) {
            for (const platform of ["macos", "windows"]) {
                preview = platform
                checkStandard(checkReader(win, lead, 2))
                checkProfileText(win)
                checkCompact(win, lead)
                checkStoryButtons(win, lead)
            }
            preview = ""
            compare(Style.desktop.platform, "omarchy")
        }
        appearance(true, 20)
        checkReader(win, lead, 2)
        if (!systemTheme) compare(Style.rowHeight, 132)
        capture(win, "large")
        appearance(true, 12)
        win.width = 900
        tryCompare(win, "mode", 2)
        checkReader(win, lead, 2)
        capture(win, "two", 900, 800)
        win.width = 480
        win.height = 400
        tryCompare(win, "mode", 1)
        checkReader(win, lead, 2)
        capture(win, "list", 480, 400)
        keyClick(Qt.Key_Return)
        checkReader(win, lead, 3)
        capture(win, "reader", 480, 400)

        appearance(true, 9)
        checkReader(win, lead, 3)
        if (!systemTheme) compare(Style.rowHeight, 79)
        checkStoryButtons(win, lead)
        keyClick(Qt.Key_Escape)
        checkReader(win, lead, 2)
        keyClick(Qt.Key_J)
        compare(win.currentArticleId, next)
        verify(App.articleDetails(next).isStarred)
        keyClick(Qt.Key_Escape)
        const modes = win.parts.list.viewSwitch
        for (const button of [modes.starred, modes.unread, modes.all]) checkReachable(win, button)
        mouseClick(modes.all)
        compare(App.viewMode, 0)
        compare(App.articles.count, 12)
        compare(win.parts.list.currentArticleId, next)
        const third = App.articles.articleIdAt(2)
        keyClick(Qt.Key_J)
        compare(win.currentArticleId, third)
        verify(!App.syncing)
    }
}
