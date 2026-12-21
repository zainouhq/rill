import QtQuick
import QtTest
import QtWebEngine
import Rill

// From the repo root, after building with tests (omit -platform offscreen on macOS):
// RILL_CAPTURE_DIR="$PWD/build/desktop" QT_SCALE_FACTOR=1 \
//   QTWEBENGINE_CHROMIUM_FLAGS="--no-sandbox --disable-gpu" build/verify/tests/qml/tst_qml \
//   -platform offscreen -input tests/qml/tst_desktop_capture.qml
// Normal test runs exercise the same window and assertions without writing images.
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
    property bool fallbackDark
    function initTestCase() {
        interval = App.settings.refreshIntervalMinutes
        motion = App.settings.reduceMotion
        fallbackDark = Theme.dark
        App.settings.refreshIntervalMinutes = 0
        App.settings.reduceMotion = true
        account = TestSeed.addDesktopLibrary()
        verify(account > 0)
        App.accountFilter = account
        App.viewMode = 1
        App.selectView(3, 0)
        tryCompare(App.articles, "count", 12)
        App.setStarred(App.articles.articleIdAt(1), true)
        App.setStarred(App.articles.articleIdAt(5), true)
    }
    function cleanupTestCase() {
        App.accountFilter = 0
        App.viewMode = 0
        App.selectView(3, 0)
        TestSeed.clearDesktopLibrary(account, fallbackDark)
        App.settings.refreshIntervalMinutes = interval
        App.settings.reduceMotion = motion
        tryCompare(App.articles, "count", 5)
        tryCompare(tc, "readerWindow", null)
        verify(!Theme.omarchy)
        compare(Theme.dark, fallbackDark)
        compare(Theme.textSize, 12)
    }
    function cleanup() {
        preview = ""
        readers.closeAll()
    }

    function appearance(dark, size) {
        verify(TestSeed.writeDesktopTheme(dark, size))
        tryCompare(Theme, "omarchy", true)
        tryCompare(Theme, "dark", dark)
        tryCompare(Theme, "textSize", size)
    }
    property int sample: 0
    function samplePage(web, exposed) {
        const tag = "rill-capture-" + (++sample) + ":"
        web.runJavaScript(`(() => {
            const report = () => document.title = "${tag}" + JSON.stringify([
                document.images[0]?.naturalWidth, getComputedStyle(document.documentElement).colorScheme,
                innerWidth, innerHeight])
            if (${exposed}) requestAnimationFrame(() => requestAnimationFrame(report))
            else report()
        })()`, WebEngineScript.ApplicationWorld)
        return tag
    }
    function checkPage(web, exposed) {
        if (exposed) tryVerify(() => Math.abs(web.contentsSize.width - web.width) <= 1)
        // A font change can resize just the header. Chromium can paint the
        // previous viewport even after the document and its width have settled.
        let tag = samplePage(web, exposed)
        let page
        tryVerify(() => {
            if (!web.title.startsWith(tag)) return false
            page = JSON.parse(web.title.slice(tag.length))
            if (!exposed || (Math.abs(page[2] - web.width) <= 1 && Math.abs(page[3] - web.height) <= 1))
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
            const edge = findChild(rows.currentItem, "storyEdge")
            verify(edge && edge.active)
            compare(edge.width, Style.desktop.rowEdge)
            if (Style.desktop.windows)
                verify(edge.height > 0 && Math.abs(2 * edge.y + edge.height - rows.currentItem.height) <= 1)
            else compare(edge.height, rows.currentItem.height)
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
        const bounds = button.mapToItem(win.contentItem, 0, 0, button.width, button.height)
        verify(bounds.x >= 0 && bounds.y >= 0)
        verify(bounds.x + bounds.width <= win.width && bounds.y + bounds.height <= win.height)
        verify(bounds.width >= 24 && bounds.height >= 24)
    }
    function checkProfileText(win) {
        const list = win.parts.list
        const search = findChild(list, "exactSearch").parent
        const input = Array.from(search.children).find(child => child instanceof TextInput)
        const entry = findChild(list.contextMenu, "goToFeed")
        const toolbar = findChild(win.parts.view, "articleToolbar")
        const status = Array.from(toolbar.children).find(child => child instanceof Text)
        for (const label of [input, findChild(search, "exactSearch"), entry.contentItem, status,
                             findChild(list, "retryRefresh"), findChild(win.parts.view, "loadImagesOnce")])
            compare(label.font.family, Style.desktop.uiFamily)
    }
    function capture(win, name, width = 1280, height = 800) {
        compare(win.width, width)
        compare(win.height, height)
        verify(TestSeed.capture(win, name + "-" + width + "x" + height), "Could not capture " + name)
    }
    function checkCompact(win, lead) {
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
            if (Style.desktop.platform === "omarchy") capture(win, "compact")
        } finally {
            App.settings.compactList = false
        }
    }
    function test_desktopCapture() {
        failOnWarning(/Sidebar.qml:.*Binding loop detected for property "width"/)
        // Exercise the host profile before installing the synthetic Omarchy theme.
        verify(TestSeed.setTheme(false, 12))
        verify(!Theme.omarchy)
        compare(Style.desktop.platform, Qt.platform.os === "osx" ? "macos" : Qt.platform.os)
        const lead = App.articles.articleIdAt(0)
        const next = App.articles.articleIdAt(1)
        const story = App.articleDetails(lead)
        compare(story.title, "A river in the high meadows")
        compare(story.feedTitle, "North Country")
        compare(Style.relativeTime(story.publishedAt), "6m")
        compare(App.articleDetails(App.articles.articleIdAt(9)).summary, "")
        verify(App.articleDetails(App.articles.articleIdAt(10)).title.length > 100)
        const win = readers.create(1280, 800, true)
        readerWindow = win
        readers.activate(win)
        tryCompare(win.parts.list, "activeFocus", true)
        verify(Style.reduceMotion)
        keyClick(Qt.Key_J)
        checkReader(win, lead, 2)
        capture(win, "system-light")
        verify(TestSeed.setTheme(true, 12))
        checkReader(win, lead, 2)
        capture(win, "system-dark")
        appearance(false, 12)
        checkReader(win, lead, 2)
        compare(Style.desktop.platform, "omarchy")
        compare(Style.rowHeight, 79)
        capture(win, "light")
        appearance(true, 12)
        const rows = checkReader(win, lead, 2)
        tryVerify(() => rows.itemAtIndex(8) && rows.itemAtIndex(8).y + rows.itemAtIndex(8).height <= rows.contentY + rows.height)
        compare(rows.y, 49)
        compare(rows.height, 9 * 79)
        capture(win, "dark")
        // Keep the illustrated story open while showing the longest rows.
        rows.positionViewAtEnd()
        tryVerify(() => rows.atYEnd && rows.itemAtIndex(11))
        const last = rows.itemAtIndex(11)
        verify(last.model.title.length > 100 && !last.model.summary)
        verify(last.y >= rows.contentY && last.y + last.height <= rows.contentY + rows.height)
        capture(win, "stories")
        rows.positionViewAtBeginning()
        tryVerify(() => rows.atYBeginning)
        checkCompact(win, lead)
        for (const platform of ["macos", "windows"]) {
            preview = platform
            checkReader(win, lead, 2)
            checkProfileText(win)
            checkCompact(win, lead)
        }
        preview = ""
        compare(Style.desktop.platform, "omarchy")
        appearance(true, 20)
        checkReader(win, lead, 2)
        compare(Style.rowHeight, 132)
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
        compare(Style.rowHeight, 79)
        const toolbar = findChild(win.parts.view, "articleToolbar")
        for (const group of toolbar.children) {
            for (const button of group.children) {
                if (!button.label || !button.visible) continue
                checkReachable(win, button)
                if (button.label === "Star (S)") mouseClick(button)
            }
        }
        tryVerify(() => App.articleDetails(lead).isStarred)
        keyClick(Qt.Key_S)
        verify(!App.articleDetails(lead).isStarred)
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
