import QtQuick
import QtTest
import QtWebEngine
import Rill

// From the repo root, after building with tests (omit -platform offscreen on macOS):
// mkdir -p build/desktop && RILL_CAPTURE_DIR="$PWD/build/desktop" QT_SCALE_FACTOR=1 \
//   QTWEBENGINE_CHROMIUM_FLAGS="--no-sandbox --disable-gpu" build/verify/tests/qml/tst_qml \
//   -platform offscreen -input tests/qml/tst_desktop_capture.qml
// Normal test runs exercise the same window and assertions without writing images.
TestCase {
    id: tc
    name: "DesktopCapture"
    when: windowShown
    Component { id: reader; Main { visible: true } }

    property int account: 0
    property int interval
    property bool motion
    function initTestCase() {
        interval = App.settings.refreshIntervalMinutes
        motion = App.settings.reduceMotion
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
        TestSeed.clearDesktopLibrary(account)
        App.settings.refreshIntervalMinutes = interval
        App.settings.reduceMotion = motion
        tryCompare(App.articles, "count", 5)
    }

    function appearance(dark, size) {
        verify(TestSeed.writeDesktopTheme(dark, size))
        tryCompare(Theme, "omarchy", true)
        tryCompare(Theme, "dark", dark)
        tryCompare(Theme, "textSize", size)
    }
    function checkReader(win, id, pane) {
        const view = win.parts.view
        const list = win.parts.list
        const web = view.scrollTarget()
        tryVerify(() => view.renderedKey === view.renderKey && !view.settling
                  && view.shownDocument !== "" && !web.loading, 10000)
        compare(win.currentArticleId, id)
        compare(view.info.id, id)
        compare(list.currentArticleId, id)
        compare(list.currentIndex, 0)
        const rows = Array.from(list.children).find(child => child.model === App.articles)
        tryVerify(() => rows.currentItem && rows.currentItem.selected)
        compare(rows.currentItem.model.articleId, id)
        compare(rows.currentItem.height, Style.rowHeight)
        compare(win.focusedPane, pane)
        tryCompare(pane === 2 ? list : view, "activeFocus", true)
        compare(win.color, Theme.background)
        compare(list.color, Theme.background)
        compare(view.color, Theme.background)
        let page
        web.runJavaScript("[document.images[0].naturalWidth, getComputedStyle(document.documentElement).colorScheme]",
                          WebEngineScript.ApplicationWorld, value => { page = value })
        tryVerify(() => page !== undefined)
        compare(page[0], 960)
        compare(page[1], Theme.dark ? "dark" : "light")
    }
    function checkReachable(win, button) {
        verify(button.visible && button.enabled)
        const bounds = button.mapToItem(win.contentItem, 0, 0, button.width, button.height)
        verify(bounds.x >= 0 && bounds.y >= 0)
        verify(bounds.x + bounds.width <= win.width && bounds.y + bounds.height <= win.height)
        verify(bounds.width >= 24 && bounds.height >= 24)
    }
    function capture(win, name) {
        const dir = TestSeed.captureDir()
        if (!dir) return
        const image = grabImage(win.contentItem)
        image.save(dir + "/" + name + ".png")
    }
    function test_desktopCapture() {
        appearance(false, 12)
        const lead = App.articles.articleIdAt(0)
        const next = App.articles.articleIdAt(1)
        const story = App.articleDetails(lead)
        compare(story.title, "A river in the high meadows")
        compare(story.feedTitle, "North Country")
        compare(Style.relativeTime(story.publishedAt), "6m")
        compare(App.articleDetails(App.articles.articleIdAt(9)).summary, "")
        verify(App.articleDetails(App.articles.articleIdAt(10)).title.length > 100)
        const win = createTemporaryObject(reader, tc, {width: 1280, height: 800})
        verify(win)
        win.parts.view.browserLoads = false
        win.requestActivate()
        tryVerify(() => win.active)
        verify(Style.reduceMotion)
        keyClick(Qt.Key_J)
        checkReader(win, lead, 2)
        compare(Style.rowHeight, 84)
        capture(win, "light-1280x800")
        appearance(true, 12)
        checkReader(win, lead, 2)
        capture(win, "dark-1280x800")
        appearance(true, 20)
        checkReader(win, lead, 2)
        compare(Style.rowHeight, 140)
        capture(win, "large-1280x800")
        appearance(true, 12)
        win.width = 900
        tryCompare(win, "mode", 2)
        checkReader(win, lead, 2)
        capture(win, "two-900x800")
        win.width = 480
        win.height = 400
        tryCompare(win, "mode", 1)
        checkReader(win, lead, 2)
        capture(win, "list-480x400")
        keyClick(Qt.Key_Return)
        checkReader(win, lead, 3)
        capture(win, "reader-480x400")

        appearance(true, 9)
        checkReader(win, lead, 3)
        compare(Style.rowHeight, 84)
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
        verify(!App.syncing)
    }
}
