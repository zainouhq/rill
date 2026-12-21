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
    Component { id: reader; Main { visible: true } }
    property string preview: ""
    Binding { target: Style.desktop; property: "platform"; value: tc.preview; when: tc.preview !== "" }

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
    function listRows(win) {
        return Array.from(win.parts.list.children).find(child => child.model === App.articles)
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
        const rows = listRows(win)
        tryVerify(() => rows.currentItem && rows.currentItem.selected)
        compare(rows.currentItem.model.articleId, id)
        compare(rows.currentItem.height, Style.rowHeight)
        compare(win.focusedPane, pane)
        const focused = pane === 2 ? list : view
        tryCompare(focused, "activeFocus", true)
        if (pane === 2) {
            const edge = findChild(rows.currentItem, "storyEdge")
            verify(edge && edge.active)
            compare(edge.width, Style.desktop.rowEdge)
            compare(edge.height, rows.currentItem.height)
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
    function capture(win, name, width = 1280, height = 800) {
        compare(win.width, width)
        compare(win.height, height)
        verify(TestSeed.capture(win, name + "-" + width + "x" + height), "Could not capture " + name)
    }
    function test_desktopCapture() {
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
        const win = createTemporaryObject(reader, tc, {width: 1280, height: 800})
        verify(win)
        win.parts.view.browserLoads = false
        win.requestActivate()
        tryVerify(() => win.active)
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
        checkReader(win, lead, 2)
        const rows = listRows(win)
        tryVerify(() => rows.itemAtIndex(8) && rows.itemAtIndex(8).y + rows.itemAtIndex(8).height <= rows.contentY + rows.height)
        compare(rows.y, 49)
        compare(rows.height, 9 * 79)
        capture(win, "dark")
        for (const platform of ["macos", "windows"]) {
            preview = platform
            checkReader(win, lead, 2)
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
        verify(!App.syncing)
    }
}
