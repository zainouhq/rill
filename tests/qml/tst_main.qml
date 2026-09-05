import QtQuick
import QtTest
import Rill

TestCase {
    id: tc
    name: "Main"
    when: windowShown
    width: 200; height: 200

    Component { id: mainComp; Main { visible: false } }

    function makeWin(w) {
        const win = createTemporaryObject(mainComp, tc, { width: w, height: 700 })
        verify(win)
        win.accountsVisible = false
        win.sidebarCollapsed = false
        win.overlayOpen = false
        win.currentArticleId = 0
        win.focusedPane = 2
        return win
    }

    function test_threePaneDefault() {
        const win = makeWin(1400)
        compare(win.mode, 3)
        compare(win.visiblePanes(), [1, 2, 3])
        compare(win.focusedPane, 2)
    }
    function test_arrowsWalkVisiblePanesAndClamp() {
        const win = makeWin(1400)
        win.moveFocus(-1); compare(win.focusedPane, 1)
        win.moveFocus(-1); compare(win.focusedPane, 1)            // accounts hidden: clamps at the sidebar
        win.moveFocus(1); win.moveFocus(1); compare(win.focusedPane, 3)
        win.moveFocus(1); compare(win.focusedPane, 3)
    }
    function test_accountsToggleShowsFirstPaneAndPersists() {
        const win = makeWin(1400)
        win.toggleAccounts()
        compare(win.visiblePanes(), [0, 1, 2, 3])
        compare(win.focusedPane, 0)
        compare(App.settings.accountsVisible, true)
        win.toggleAccounts()
        compare(win.visiblePanes(), [1, 2, 3])
        compare(App.settings.accountsVisible, false)
    }
    function test_sidebarCollapseHidesSecondPane() {
        const win = makeWin(1400)
        win.sidebarCollapsed = true
        compare(win.visiblePanes(), [2, 3])
        compare(App.settings.sidebarCollapsed, true)
        win.sidebarCollapsed = false
    }
    function test_overlayModeSlidesSidebarInFromTheLeft() {
        const win = makeWin(900)
        compare(win.mode, 2)
        compare(win.visiblePanes(), [2, 3])
        win.moveFocus(-1)
        verify(win.overlayOpen); compare(win.focusedPane, 1)
        win.moveFocus(1)
        verify(!win.overlayOpen); compare(win.focusedPane, 2)
        win.moveFocus(-1); verify(win.overlayOpen)
        verify(win.popStack()); verify(!win.overlayOpen)
    }
    function test_stackModePushesAndPops() {
        const win = makeWin(600)
        compare(win.mode, 1)
        compare(win.visiblePanes(), [2])
        win.showArticle(App.articles.articleIdAt(0))
        compare(win.visiblePanes(), [3]); compare(win.focusedPane, 3)
        verify(win.popStack()); compare(win.visiblePanes(), [2])
        verify(win.popStack()); compare(win.visiblePanes(), [1])
        verify(!win.popStack()); compare(win.visiblePanes(), [1])   // accounts hidden: already at the bottom of the stack
    }
    function test_resizeAcrossBoundaryReflows() {
        const win = makeWin(1400)
        win.width = 900; compare(win.mode, 2); compare(win.visiblePanes(), [2, 3])
        win.width = 600; compare(win.mode, 1); compare(win.visiblePanes(), [2])
        win.width = 1400; compare(win.mode, 3); compare(win.visiblePanes(), [1, 2, 3])
    }
    function test_confirmPendingRemoveResetBeforeMarkAllRead() {
        const win = makeWin(1400)
        const feedId = TestSeed.addFeedWithUnread(60)
        App.selectView(5, feedId)                        // ViewKind::Feed; 60 unread > 50 threshold
        win.confirmDialog.pendingRemove = 42
        win.markAllRead()
        compare(win.confirmDialog.pendingRemove, 0)
        verify(win.confirmDialog.open)
        win.confirmDialog.close()
        TestSeed.removeFeed(feedId)
    }
}
