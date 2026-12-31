import QtQuick
import QtTest
import Rill

// Read Later sync in the window (RILL-58): setting it up from the keyboard, what the footer says when it
// needs the person, the recovered notes, and a page whose text is still on its way. With RILL_CAPTURE_DIR
// the steps are written as images too.
TestCase {
    id: tc
    name: "ReadLaterSync"
    when: windowShown
    width: 200; height: 200

    ReaderWindows { id: readers; testCase: tc }
    SignalSpy { id: notesSpy; target: App.readLater; signalName: "notesChanged" }

    property var server
    property bool motion

    function initTestCase() { motion = App.settings.reduceMotion }
    function init() {
        server = TestSeed.davServer()
        App.viewMode = 0
        App.selectView(3, 0)
    }
    function cleanup() {
        while (App.readLater.notes.length) {
            const note = App.readLater.notes[0]
            compare(App.readLater.dismissNote(note.url, note.id, note.key), "")
        }
        App.readLater.disconnectLocation()
        tryCompare(App.readLater.status, "state", "off")
        App.settings.reduceMotion = motion
        TestSeed.setTheme(true, 12)
        TestSeed.clearReadLater()
        App.selectView(3, 0)                            // the tests after these start from all articles
        TestSeed.takeCopies()
        readers.closeAll()
    }

    function open(w, h) {
        const win = readers.create(w, h, true)
        readers.activate(win)
        return win
    }
    function section(win) { return findChild(win.parts.settings, "syncSettings") }
    function named(win, name) { return findChild(win.parts.settings, name) }
    function dialogOf(win) { return findChild(win, "syncDialog") }
    function inside(item, ancestor) { for (let p = item; p; p = p.parent) if (p === ancestor) return true; return false }
    function state() { return App.readLater.status.state }
    // Without the dialog, for the tests that begin with a connection.
    function connectNow() {
        App.readLater.connectTo(server.endpoint, server.username, server.password)
        tryVerify(() => state() === "idle", 20000)
    }
    function syncNow() {
        App.readLater.syncNow()
        tryVerify(() => state() !== "syncing", 20000)
    }
    // Every shown text and button of `item` lies inside it, whatever the width and the text size.
    function fits(item, area, what) {
        const walk = child => {
            if (!child.visible) return
            if (child.text !== undefined && child.contentWidth !== undefined && child.text !== "" || child.glyph) {
                const x = child.mapToItem(area, 0, 0).x
                const width = child.contentWidth !== undefined ? Math.min(child.contentWidth, child.width) : child.width
                verify(x >= -0.5 && x + width <= area.width + 0.5, what + ": " + (child.glyph || child.text) + " from " + x + " to " + (x + width) + " of " + area.width)
                if (child.contentWidth !== undefined && child.elide === Text.ElideNone)
                    verify(child.contentWidth <= child.width + 1, what + ": " + child.text + " needs " + child.contentWidth + ", has " + child.width)
            }
            for (const c of child.children) walk(c)
        }
        walk(item)
    }
    function shot(win, name) {
        // Not in the middle of a fade.
        const shown = [win.parts.settings, dialogOf(win)].filter(d => d.visible)
        tryVerify(() => shown.every(d => d.opacity === (d.open ? 1 : 0)))
        waitForRendering(win.contentItem)
        verify(TestSeed.capture(win, "sync-" + name + "-" + (Theme.dark ? "dark" : "light") + "-" + win.width, "sync"))
    }

    // ---- setting it up ---------------------------------------------------------------------------

    function test_setUpFromTheKeyboard_data() {
        return [{ tag: "wide-dark", w: 1280, h: 860, dark: true, size: 12 }, { tag: "wide-light", w: 1280, h: 860, dark: false, size: 12 },
                { tag: "narrow-dark-large", w: 480, h: 600, dark: true, size: 20, still: true },
                { tag: "narrow-light", w: 480, h: 640, dark: false, size: 12, still: true }]
    }
    function test_setUpFromTheKeyboard(data) {
        verify(TestSeed.setTheme(data.dark, data.size))
        App.settings.reduceMotion = !!data.still
        verify(TestSeed.saveLink("https://example.test/kept", "A page to keep"))
        const win = open(data.w, data.h)
        const page = win.parts.settings, dlg = dialogOf(win)
        page.showSync()
        tryCompare(page, "opacity", 1)
        compare(win.activeFocusItem.objectName, "syncSetUp")
        fits(section(win), section(win), "off")
        shot(win, "off")

        keyClick(Qt.Key_Return)
        tryCompare(dlg, "opacity", 1)
        const address = findChild(dlg, "syncAddress"), user = findChild(dlg, "syncUser"), password = findChild(dlg, "syncPassword")
        verify(inside(win.activeFocusItem, address))
        address.text = server.endpoint
        keyClick(Qt.Key_Tab)
        verify(inside(win.activeFocusItem, user))
        for (const c of server.username) keyClick(c)
        keyClick(Qt.Key_Tab)
        verify(inside(win.activeFocusItem, password))
        for (const c of "wrong") keyClick(c)
        const preview = findChild(dlg, "syncPreview"), feedback = findChild(dlg, "syncFeedback")
        verify(!preview.visible)
        keyClick(Qt.Key_Return)
        tryVerify(() => !dlg.busy && feedback.text !== "", 20000)
        verify(inside(win.activeFocusItem, password))
        verify(password.feedback.indexOf(feedback.text) >= 0 && password.feedback.indexOf("app password") > 0, password.feedback)
        shot(win, "wrong-password")

        password.text = server.password
        compare(feedback.text, "")
        keyClick(Qt.Key_Return)
        tryVerify(() => preview.visible, 20000)
        verify(preview.Accessible.name.indexOf("1 link saved here") === 0, preview.Accessible.name)
        compare(win.activeFocusItem.objectName, "syncSubmit")
        compare(TestSeed.davFiles(), 0)                 // only looked at
        compare(state(), "off")
        shot(win, "preview")

        keyClick(Qt.Key_Return)
        tryVerify(() => !dlg.visible && state() === "idle", 20000)
        verify(TestSeed.davFiles() > 0)
        verify(page.open)
        tryVerify(() => inside(win.activeFocusItem, section(win)))
        const line = Array.from(section(win).children).find(c => c.visible && c.label === "Sync is on")
        verify(line.hint.indexOf(server.username + " at http") === 0 && line.hint.indexOf("Last synced ") > 0
               && line.hint.indexOf("All changes are sent") > 0, line.hint)
        fits(section(win), section(win), "on")
        shot(win, "on")

        // An error, as it looks in Settings.
        TestSeed.setDavOffline(true)
        named(win, "syncNow").forceActiveFocus()
        keyClick(Qt.Key_Space)
        tryVerify(() => state() === "waiting", 20000)
        const problem = named(win, "syncProblem")
        verify(problem.visible && problem.Accessible.name.indexOf("Check your connection") > 0, problem.Accessible.name)
        compare(win.activeFocusItem.objectName, "syncNow")
        fits(section(win), section(win), "failed")
        shot(win, "error")
    }
    // Esc ends a request that goes on, and nothing is left of it.
    function test_cancelWhileConnecting() {
        const win = open(1000, 700), dlg = dialogOf(win)
        win.parts.settings.showSync()
        keyClick(Qt.Key_Return)
        tryCompare(dlg, "opacity", 1)
        findChild(dlg, "syncAddress").text = server.endpoint
        findChild(dlg, "syncUser").text = server.username
        findChild(dlg, "syncPassword").text = server.password
        dlg.submit()
        tryVerify(() => dlg.preview !== null, 20000)
        dlg.submit()
        verify(dlg.busy)
        keyClick(Qt.Key_Escape)
        tryVerify(() => !dlg.visible)
        wait(100)
        compare(state(), "off")
        verify(!App.readLater.status.connected)
        compare(findChild(dlg, "syncPassword").text, "")
        // Another address after a preview is previewed again.
        keyClick(Qt.Key_Return)
        tryCompare(dlg, "opacity", 1)
        compare(dlg.preview, null)
    }

    // ---- what the footer says --------------------------------------------------------------------

    function test_escapeLeavesTheNotice_data() {
        return [{ tag: "wide", w: 1280 }, { tag: "narrow", w: 480 }, { tag: "search", w: 1280, search: true }]
    }
    function test_escapeLeavesTheNotice(data) {
        connectNow()
        const win = open(data.w, 700)
        const notice = findChild(win.contentItem, "syncNotice"), list = win.parts.list
        TestSeed.setDavPassword("changed")
        syncNow()
        verify(notice.visible)
        if (data.search) win.openSearch()
        list.forceActiveFocus()
        const pane = win.focusedPane
        for (let i = 0; i < 12 && !notice.activeFocus; ++i) keyClick(Qt.Key_Tab)
        verify(notice.activeFocus)
        const from = win.focusedPane
        if (data.w === 480) compare(from, pane)
        keyClick(Qt.Key_Escape)
        verify(!notice.activeFocus)
        compare(win.focusedPane, from)
        compare(win.activeFocusItem, [win.parts.accounts, win.parts.sidebar, list, win.parts.view][from])
        compare(list.searchOpen, !!data.search)
    }
    function test_aFailureIsNoticedWithoutInterrupting_data() { return [{ tag: "wide", w: 1280 }, { tag: "narrow", w: 480 }] }
    function test_aFailureIsNoticedWithoutInterrupting(data) {
        connectNow()
        const win = open(data.w, 700)
        const notice = findChild(win.contentItem, "syncNotice"), list = win.parts.list
        list.forceActiveFocus()
        const focused = win.activeFocusItem
        verify(!notice.visible)
        TestSeed.setDavPassword("changed")
        syncNow()
        compare(state(), "signIn")
        verify(notice.visible && notice.text === "Read Later sync: sign in again", notice.text)
        compare(win.activeFocusItem, focused)
        verify(!win.modal)
        const left = notice.mapToItem(win.contentItem, 0, 0).x
        verify(left >= 0 && left + notice.width <= win.width)
        shot(win, "notice")
        const requests = TestSeed.davRequests()

        mouseClick(notice)
        tryVerify(() => win.parts.settings.open)
        compare(win.activeFocusItem.objectName, "syncSignIn")
        keyClick(Qt.Key_Return)
        const dlg = dialogOf(win)
        tryCompare(dlg, "opacity", 1)
        verify(dlg.again && !findChild(dlg, "syncAddress").enabled)
        verify(inside(win.activeFocusItem, findChild(dlg, "syncPassword")))
        compare(TestSeed.davRequests(), requests)       // nothing was tried meanwhile
        for (const c of "changed") keyClick(c)
        keyClick(Qt.Key_Return)
        tryVerify(() => !dlg.visible && state() === "idle", 20000)
        verify(!notice.visible)
        tryVerify(() => inside(win.activeFocusItem, section(win)))
    }
    function test_disconnectAsksAndStops() {
        connectNow()
        TestSeed.setDavOffline(true)
        verify(TestSeed.saveLink("https://example.test/unsent", "Unsent"))
        syncNow()
        TestSeed.setDavOffline(false)
        const win = open(1000, 700)
        win.parts.settings.showSync()
        tryVerify(() => App.readLater.status.unsent > 0)
        named(win, "syncDisconnect").forceActiveFocus()
        keyClick(Qt.Key_Return)
        const confirm = win.confirmDialog
        tryVerify(() => confirm.open)
        verify(/not been sent yet/.test(confirm.message), confirm.message)
        keyClick(Qt.Key_Escape)
        tryVerify(() => !confirm.visible)
        verify(App.readLater.status.connected)
        compare(win.activeFocusItem.objectName, "syncDisconnect")
        keyClick(Qt.Key_Return)
        tryVerify(() => confirm.open)
        keyClick(Qt.Key_Return)
        tryVerify(() => !confirm.visible)
        compare(state(), "off")
        const requests = TestSeed.davRequests()
        compare(win.activeFocusItem.objectName, "syncSetUp")
        App.readLater.syncNow()
        wait(100)                                       // nothing is meant to happen
        compare(TestSeed.davRequests(), requests)
        verify(App.articles.count > 0)
    }

    // ---- recovered notes -------------------------------------------------------------------------

    function test_recoveredNotesStayUntilDismissed_data() {
        return [{ tag: "wide-dark", w: 1280, dark: true, size: 12 }, { tag: "narrow-light-large", w: 480, dark: false, size: 20 }]
    }
    function test_recoveredNotesStayUntilDismissed(data) {
        verify(TestSeed.setTheme(data.dark, data.size))
        const url = "https://example.test/deleted/" + data.tag + "/a-rather-long-address-without-any-place-to-break-it-in-two"
        const long = "A long note. ".repeat(120)
        verify(TestSeed.addRecoveredNotes(url, ["The first note", long, "The third note"]))
        tryVerify(() => App.readLater.notes.length === 3, 20000)
        const win = open(data.w, 900)
        const notice = findChild(win.contentItem, "syncNotice")
        compare(notice.text, "3 recovered notes")
        notice.forceActiveFocus()
        keyClick(Qt.Key_Return)
        tryVerify(() => win.parts.settings.open)
        tryCompare(notice, "visible", false)            // seen
        const rows = () => Array.from(section(win).children).filter(c => c.objectName === "recoveredNote")
        compare(rows().length, 3)
        fits(section(win), section(win), "notes")
        const texts = rows().map(r => r.text)
        for (const text of ["The first note", long, "The third note"]) verify(texts.includes(text))
        const second = rows()[texts.indexOf(long)]
        const more = second.buttons[0]
        verify(more.visible && !rows()[texts.indexOf("The first note")].buttons[0].visible)
        const height = second.height
        more.forceActiveFocus()
        keyClick(Qt.Key_Return)
        tryVerify(() => second.height > height)
        keyClick(Qt.Key_Return)
        tryCompare(second, "height", height)
        shot(win, "notes")

        // Copying keeps the note. Dismissing asks, and the focus goes on to the next one.
        second.buttons[1].forceActiveFocus()
        keyClick(Qt.Key_Return)
        const copy = TestSeed.takeCopies()
        compare(copy.length, 1)
        verify(copy[0].indexOf(long.trim()) > 0 && copy[0].indexOf(url) > 0)
        compare(App.readLater.notes.length, 3)
        const confirm = win.confirmDialog
        rows()[0].buttons[2].forceActiveFocus()
        keyClick(Qt.Key_Return)
        tryVerify(() => confirm.open)
        keyClick(Qt.Key_Escape)
        tryVerify(() => !confirm.visible)
        compare(App.readLater.notes.length, 3)
        for (let left = 2; left >= 0; --left) {
            compare(win.activeFocusItem, rows()[0].buttons[2])
            keyClick(Qt.Key_Return)
            tryVerify(() => confirm.open)
            keyClick(Qt.Key_Return)
            tryVerify(() => !confirm.visible)
            compare(rows().length, left)
            tryVerify(() => inside(win.activeFocusItem, section(win)))
        }
        verify(!named(win, "recoveredHeading").visible)
    }
    // Another note that arrives rebuilds the list under the person's hands.
    function test_newNotesKeepTheFocus() {
        verify(TestSeed.addRecoveredNotes("https://example.test/deleted/first", ["One", "Two"]))
        tryVerify(() => App.readLater.notes.length === 2, 20000)
        const win = open(1000, 700)
        win.parts.settings.showSync()
        const rows = () => Array.from(section(win).children).filter(c => c.objectName === "recoveredNote")
        rows()[1].buttons[1].forceActiveFocus()
        verify(TestSeed.addRecoveredNotes("https://example.test/deleted/second", ["Three"]))
        tryVerify(() => rows().length === 3, 20000)
        tryVerify(() => win.activeFocusItem === rows()[1].buttons[1])
        tryCompare(App.readLater, "notice", "")         // looked at while it arrived
    }

    // The footer named something more urgent, or the notes are below the window's edge: they are announced
    // until the person has been where they are.
    function test_notesBelowTheEdgeAreNotSeenYet() {
        verify(TestSeed.addRecoveredNotes("https://example.test/deleted/below", ["Not read yet"]))
        tryVerify(() => App.readLater.notes.length === 1, 20000)
        connectNow()
        const win = open(480, 480), notice = findChild(win.contentItem, "syncNotice")
        win.parts.settings.showSync()
        const content = findChild(win.parts.settings, "settingsContent")
        const row = Array.from(section(win).children).find(c => c.objectName === "recoveredNote")
        tryVerify(() => row.mapToItem(content, 0, 0).y > content.height)
        wait(100)                                       // nothing is meant to happen
        compare(notice.text, "1 recovered note")
        win.parts.settings.close()
        tryVerify(() => notice.visible && notice.enabled)
        notice.open()                                   // leads to the note itself
        tryVerify(() => win.activeFocusItem === row.buttons[1])
        tryCompare(App.readLater, "notice", "")
    }

    // ---- a page from another device --------------------------------------------------------------

    function test_aPageWithoutItsTextGetsItWhenOpened() {
        const base = TestSeed.servePage("x").replace(/\/page\d+$/, "")
        const id = TestSeed.arrivePage(base + "/held/arrived", "Saved elsewhere")
        verify(id)
        App.selectView(4, 0)
        const win = open(1280, 800), view = win.parts.view
        TestSeed.openArticle(id)
        tryVerify(() => TestSeed.heldReaders() === 1)
        verify(view.textLoading)
        verify(TestSeed.releaseReader(true, "<p>The text that came later.</p>"))
        tryVerify(() => !view.textLoading && view.displayedContent.body.indexOf("came later") > 0)
        compare(App.articleDetails(id).title, "Saved elsewhere")
        readers.waitForDocument(view)
    }

    // The person's own request fails, and then the one Rill made by itself brings the text.
    function test_aTextThatArrivesAfterAnErrorIsShown() {
        const base = TestSeed.servePage("x").replace(/\/page\d+$/, "")
        const id = TestSeed.arrivePage(base + "/held/twice", "Saved elsewhere")
        verify(id)
        App.selectView(4, 0)
        App.settings.offlineImages = true
        const win = open(1280, 800), view = win.parts.view
        TestSeed.openArticle(id)
        tryVerify(() => TestSeed.heldReaders() === 1)
        verify(TestSeed.releaseReader(false, ""))
        tryVerify(() => !view.textLoading)
        TestSeed.storePageText(id, '<p>The text that came later.</p><img alt="Lake" src="' + base + '/images/late/plain">')
        App.readLater.pageFinished(id, "")
        tryVerify(() => view.displayedContent.body.indexOf("came later") > 0)
        readers.waitForDocument(view)
        tryVerify(() => TestSeed.offlineDownloads() === 0 && App.offlineImages.imageCount === 1, 5000)
        App.settings.offlineImages = false
        // The end of the other request says so again. The page is not loaded anew.
        const loaded = view.renderGeneration
        App.readLater.pageFinished(id, "")
        compare(view.renderGeneration, loaded)
        verify(!view.transitioning)
    }
}
