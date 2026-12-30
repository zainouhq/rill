import QtQuick
import QtTest
import Rill

// What the reader sees of an update: the banner over the window and the row in Settings.
Item {
    id: root
    width: 1000; height: 700

    component Updates: QtObject {
        property string status: "idle"
        property string version: ""
        property string installed: "1.0.0"
        property bool canInstall: true
        property bool restarting: false
        property var notes: []
        property var calls: []
        signal changed()
        function become(next, newer) { status = next; version = newer || ""; changed() }
        function check() { calls.push("check") }
        function install() { calls.push("install") }
        function restart() { calls.push("restart"); restarting = true; changed() }
        function openDownloads() { calls.push("openDownloads") }
    }
    component Changes: QtObject {
        property string version: "1.0.0"
        property var sinceUpdate: []
        function seen() { sinceUpdate = [] }
    }
    Component { id: updatesComponent; Updates {} }
    Component { id: changesComponent; Changes {} }
    Component { id: bannerComponent; UpdateBanner { updates: null } }
    Component { id: spyComponent; SignalSpy {} }
    SettingsPage { id: page; updates: null }

    TestCase {
        id: tc
        name: "UpdateBanner"
        when: windowShown
        ReaderWindows { id: readers; testCase: tc }
        property var updates
        property var banner

        function init() {
            updates = createTemporaryObject(updatesComponent, root)
            banner = createTemporaryObject(bannerComponent, root)
            banner.updates = updates
        }
        function cleanup() { App.whatsNew.seen(); readers.closeAll(); page.updates = null; page.close(); tryVerify(() => !page.visible) }
        function act() {
            tryCompare(banner, "y", 0)
            mouseClick(banner, banner.width - 44 - 8, 18)
        }
        function changes(...versions) { return versions.map(version => ({ version, text: "- What " + version + " brings. [Guide](docs/guide.md)" })) }
        function spy(target, signalName) { return createTemporaryObject(spyComponent, root, { target, signalName }) }

        function test_offersTheChangesBeforeAnUpdate_data() {
            return [{ tag: "ready", status: "ready", call: "restart" }, { tag: "available", status: "available", call: "install" },
                    { tag: "failed", status: "failed", call: "openDownloads" }]
        }
        function test_offersTheChangesBeforeAnUpdate(data) {
            const requested = spy(banner, "changesRequested"), more = findChild(banner, "bannerMore")
            updates.become(data.status, "1.0.1")
            tryCompare(banner, "y", 0)
            verify(!more.visible)                              // the release has none
            updates.notes = changes("1.0.1")
            updates.become(data.status, "1.0.1")
            verify(more.visible)
            compare(more.glyph, "What's new")
            mouseClick(more)
            compare(requested.count, 1)
            compare(requested.signalArguments[0][0].length, 1)
            compare(updates.calls, [])
            verify(banner.shown)
            act()
            compare(updates.calls, [data.call])
        }
        function test_offersTheChangesOnceAfterAnUpdate() {
            const whatsNew = createTemporaryObject(changesComponent, root, { sinceUpdate: changes("1.0.0", "0.9.0") })
            const after = createTemporaryObject(bannerComponent, root, { updates: null, whatsNew })
            const requested = spy(after, "changesRequested")
            verify(after.shown && !after.warning)              // also in a package, which has no updater
            compare(after.text, "Rill was updated to 1.0.0")
            compare(after.actionLabel, "What's new")
            after.updates = updates
            verify(after.shown)
            // A new offer comes first, and this one waits behind it.
            updates.become("failed", "1.0.1")
            verify(after.warning)
            compare(after.actionLabel, "Open downloads")
            after.dismissed()
            compare(after.text, "Rill was updated to 1.0.0")
            verify(!after.warning)
            after.actionTriggered()
            compare(requested.count, 1)
            compare(requested.signalArguments[0][0].length, 2)
            verify(!after.shown)
            updates.become("current")
            verify(!after.shown)
            compare(updates.calls, [])
        }
        function test_theChangesGoAwayDuringACheckToo() {
            const whatsNew = createTemporaryObject(changesComponent, root, { sinceUpdate: changes("1.0.0") })
            const after = createTemporaryObject(bannerComponent, root, { updates, whatsNew })
            updates.become("checking")
            verify(after.shown)
            after.actionTriggered()
            verify(!after.shown)
            compare(whatsNew.sinceUpdate, [])
            updates.become("current")
            verify(!after.shown)
        }
        // The list from C++ empties as soon as it was seen.
        function test_changesSinceTheUpdateReachTheDialog() {
            TestSeed.updateFrom("0.1.4")
            const count = App.whatsNew.sinceUpdate.length
            verify(count >= 3 && count < App.whatsNew.all.length)
            const win = readers.create(1000, 700, true)
            readers.activate(win)
            const after = findChild(win.contentItem, "updateBanner"), dialog = findChild(win.contentItem, "whatsNew")
            tryCompare(after, "y", 0)
            mouseClick(findChild(after, "bannerAction"))
            verify(dialog.open)
            compare(dialog.changes.length, count)
            verify(findChild(dialog, "changesText").text.length > 0)
            verify(!after.shown)
            dialog.close()
        }
        function test_aHeldButtonDoesNotDoSomethingNew_data() { return [{ tag: "mouse", keys: false }, { tag: "Space", keys: true }] }
        function test_aHeldButtonDoesNotDoSomethingNew(data) {
            const whatsNew = createTemporaryObject(changesComponent, root, { sinceUpdate: changes("1.0.0") })
            const after = createTemporaryObject(bannerComponent, root, { updates, whatsNew })
            const button = findChild(after, "bannerAction")
            tryCompare(after, "y", 0)
            button.forceActiveFocus()
            if (data.keys) keyPress(Qt.Key_Space); else mousePress(button)
            updates.become("ready", "1.0.1")
            if (data.keys) keyRelease(Qt.Key_Space); else mouseRelease(button)
            compare(updates.calls, [])
            // The same news again does not get in the way.
            button.forceActiveFocus()
            if (data.keys) keyPress(Qt.Key_Space); else mousePress(button)
            updates.become("checking", "1.0.1")
            updates.become("ready", "1.0.1")
            if (data.keys) keyRelease(Qt.Key_Space); else mouseRelease(button)
            compare(updates.calls, ["restart"])
        }
        function test_aButtonThatGoesLeavesItsFocus() {
            updates.notes = changes("1.0.1")
            updates.become("ready", "1.0.1")
            tryCompare(banner, "y", 0)
            const more = findChild(banner, "bannerMore"), action = findChild(banner, "bannerAction")
            const stops = Style.tabStops(banner), dismiss = stops[stops.length - 1]
            more.forceActiveFocus()
            updates.notes = []
            updates.become("ready", "1.0.2")
            verify(!more.activeFocus && dismiss.activeFocus)
            action.forceActiveFocus()
            updates.restart()
            verify(!action.activeFocus && dismiss.activeFocus)
        }
        function test_changesWithTheKeys() {
            const win = readers.create(480, 400, true)
            readers.activate(win)
            const offer = findChild(win.contentItem, "updateBanner"), dialog = findChild(win.contentItem, "whatsNew")
            updates.notes = [{ version: "1.0.1", text: "- One.\n".repeat(60) }].concat(changes("1.0.0"))
            offer.updates = updates
            updates.become("ready", "1.0.1")
            tryCompare(offer, "y", 0)
            const more = findChild(offer, "bannerMore")
            for (let i = 0; i < 12 && !more.activeFocus; ++i) keyClick(Qt.Key_Tab)
            verify(more.activeFocus)
            keyClick(Qt.Key_Right)
            verify(findChild(offer, "bannerAction").activeFocus)
            keyClick(Qt.Key_Left)
            keyClick(Qt.Key_Return)
            verify(dialog.open)
            tryCompare(dialog, "opacity", 1)
            const scroll = findChild(dialog, "dialogContent")
            tryVerify(() => scroll.contentHeight > scroll.height)
            keyClick(Qt.Key_Down)
            verify(scroll.contentY > 0)
            keyClick(Qt.Key_End)
            verify(scroll.atYEnd)
            keyClick(Qt.Key_Up)
            verify(!scroll.atYEnd)
            TestSeed.clearOpenedUrls()
            const browser = findChild(dialog, "changesInBrowser")
            for (let i = 0; i < 3 && !browser.activeFocus; ++i) keyClick(Qt.Key_Tab)
            keyClick(Qt.Key_Return)
            compare(TestSeed.openedUrls(), ["https://github.com/zainouhq/rill/blob/master/CHANGELOG.md"])
            keyClick(Qt.Key_Escape)
            verify(!dialog.open)
            verify(offer.shown)
            // Dismissing it with the keys gives them back to the pane.
            const stops = Style.tabStops(offer), dismiss = stops[stops.length - 1]
            for (let i = 0; i < 12 && !dismiss.activeFocus; ++i) keyClick(offer.children.some(c => c.activeFocus) ? Qt.Key_Right : Qt.Key_Tab)
            verify(dismiss.activeFocus)
            keyClick(Qt.Key_Return)
            verify(!offer.shown)
            const kept = win.activeFocusItem
            verify(kept && kept !== win.contentItem && kept.visible && !stops.includes(kept))
        }
        function test_changesFromSettings() {
            const win = readers.create(1000, 700, true)
            readers.activate(win)
            const settings = win.parts.settings, dialog = findChild(win.contentItem, "whatsNew")
            settings.show()
            tryCompare(settings, "opacity", 1)
            const action = findChild(settings, "whatsNewAction")
            verify(!findChild(settings, "updateRow").visible)
            verify(action.visible)
            action.forceActiveFocus(Qt.TabFocusReason)
            keyClick(Qt.Key_Return)
            verify(dialog.open)
            compare(dialog.changes.length, App.whatsNew.all.length)
            verify(dialog.changes.length > 5)
            keyClick(Qt.Key_Escape)
            verify(!dialog.open && settings.open)
            verify(action.activeFocus)

            settings.updates = updates
            updates.notes = changes("9.0.0")
            action.clicked()
            compare(dialog.changes.length, App.whatsNew.all.length + 1)
            compare(dialog.changes[0].version, "9.0.0")
            const text = findChild(dialog, "changesText")
            verify(text.text.includes("9.0.0"))
            // A real click, on a link in a color that the theme allows.
            tryCompare(dialog, "opacity", 1)
            let at = null
            for (let y = 4; y < text.height && !at; y += 4)
                for (let x = 4; x < text.width && !at; x += 8)
                    if (text.linkAt(x, y)) at = Qt.point(x + 8, y + 2)
            verify(at)
            verify(text.text.includes(String(Style.readable(Theme.accent, Theme.darkBackground))))
            TestSeed.clearOpenedUrls()
            mouseClick(text, at.x, at.y)
            compare(TestSeed.openedUrls(), ["https://github.com/zainouhq/rill/blob/master/docs/guide.md"])
            dialog.close()
        }
        function test_nothingToSay() {
            for (const status of ["idle", "checking", "downloading", "current", "offline"]) {
                updates.become(status, "1.0.1")
                verify(!banner.shown, status)
            }
            banner.updates = null
            verify(!banner.shown)
        }
        function test_restart() {
            updates.become("ready", "1.0.1")
            compare(banner.text, "Rill 1.0.1 is ready")
            verify(!banner.warning)
            act()
            compare(updates.calls, ["restart"])
            verify(banner.shown)
            verify(banner.text.includes("restarts when"))
            compare(banner.actionLabel, "")
            mouseClick(banner, banner.width - 44 - 8, 18)      // no invisible button
            compare(updates.calls, ["restart"])
        }
        function test_dismissedStaysAwayUntilTheNextVersion() {
            updates.become("ready", "1.0.1")
            tryCompare(banner, "y", 0)
            mouseClick(banner, banner.width - 8 - 14, 18)
            verify(!banner.shown)
            updates.become("checking", "1.0.1")
            updates.become("ready", "1.0.1")
            verify(!banner.shown)
            updates.become("ready", "1.0.2")
            verify(banner.shown)
        }
        // The updater knows the next version before the banner offers it.
        function test_dismissingAnOldOfferKeepsTheNextOne() {
            updates.become("ready", "1.0.1")
            tryCompare(banner, "y", 0)
            updates.become("checking", "1.0.2")
            mouseClick(banner, banner.width - 8 - 14, 18)
            verify(!banner.shown)
            updates.become("ready", "1.0.2")
            verify(banner.shown)
            compare(banner.text, "Rill 1.0.2 is ready")
        }
        function test_onlyTheBannerInViewTakesTheKeys() {
            const win = readers.create(1000, 700, true)
            readers.activate(win)
            const offer = findChild(win.contentItem, "updateBanner")
            offer.updates = updates
            updates.become("ready", "1.0.1")
            tryCompare(offer, "y", 0)
            const action = findChild(offer, "bannerAction")
            action.forceActiveFocus()
            keyPress(Qt.Key_Space)
            win.banner.show("Sign-in expired for X", "Sign in again")
            keyRelease(Qt.Key_Space)
            verify(!action.activeFocus)
            tryCompare(win.banner, "y", 0)
            const covered = Style.tabStops(offer), above = Style.tabStops(win.banner)
            let reached = false
            for (let i = 0; i < 24; ++i) {
                keyClick(Qt.Key_Tab)
                verify(!covered.includes(win.activeFocusItem))
                reached = reached || above.includes(win.activeFocusItem)
            }
            verify(reached)
            compare(updates.calls, [])
            // The one below is back at once. A banner on its way out is not.
            win.banner.hide()
            verify(win.banner.visible)
            for (let i = 0; i < 24 && !action.activeFocus; ++i) {
                keyClick(Qt.Key_Tab)
                verify(!above.includes(win.activeFocusItem))
            }
            verify(action.activeFocus)
            offer.hide()
            verify(offer.visible)
            action.clicked()
            compare(updates.calls, [])
        }
        // A window that is not active keeps the focus of its button for later.
        function test_whatHappensMeanwhileInAnotherWindow_data() { return [{ tag: "covered", covered: true }, { tag: "without changes", covered: false }] }
        function test_whatHappensMeanwhileInAnotherWindow(data) {
            const win = readers.create(1000, 700, true), other = readers.create(480, 400, true)
            const offer = findChild(win.contentItem, "updateBanner"), dialog = findChild(win.contentItem, "whatsNew")
            offer.updates = updates
            updates.notes = changes("1.0.1")
            updates.become("ready", "1.0.1")
            readers.activate(win)
            tryCompare(offer, "y", 0)
            const button = findChild(offer, data.covered ? "bannerAction" : "bannerMore")
            button.forceActiveFocus()
            readers.activate(other)
            tryVerify(() => !win.activeFocusItem)
            verify(button.focus)
            if (data.covered) win.banner.show("Sign-in expired for X", "Sign in again")
            else {
                updates.notes = []
                updates.become("ready", "1.0.2")
            }
            win.requestActivate()
            tryVerify(() => win.activeFocusItem)
            verify(!button.activeFocus)
            compare(findChild(offer, "bannerMore").activeFocusOnTab, !data.covered)
            button.clicked()                                   // whatever may still press it
            verify(!dialog.open)
            compare(updates.calls, [])
        }
        // The welcome screen leaves Tab to Qt, which asks each button.
        function test_theWelcomeScreenReachesOnlyTheBannerInView() {
            const win = readers.create(1000, 700, true)
            readers.activate(win)
            const offer = findChild(win.contentItem, "updateBanner")
            offer.updates = updates
            updates.become("ready", "1.0.1")
            win.banner.show("Sign-in expired for X", "Sign in again")
            const all = Array.from(offer.buttons), above = Array.from(win.banner.buttons)
            verify(all.every(button => !button.activeFocusOnTab))
            verify(above.every(button => button.activeFocusOnTab))
            win.banner.hide()
            verify(all.every(button => button.activeFocusOnTab))
            verify(above.every(button => !button.activeFocusOnTab))
            offer.hide()
            verify(all.every(button => !button.activeFocusOnTab))
        }
        // Enter does what it would have done a moment ago, or closes the banner.
        function test_theFocusStaysWithWhatAButtonDid() {
            const whatsNew = createTemporaryObject(changesComponent, root, { sinceUpdate: changes("1.0.0") })
            const after = createTemporaryObject(bannerComponent, root, { updates, whatsNew })
            const more = findChild(after, "bannerMore"), action = findChild(after, "bannerAction")
            const requested = spy(after, "changesRequested")
            tryCompare(after, "y", 0)
            action.forceActiveFocus()
            updates.notes = changes("1.0.1")
            updates.become("available", "1.0.1")
            verify(more.activeFocus)
            keyClick(Qt.Key_Return)
            compare(requested.count, 1)
            action.forceActiveFocus()
            updates.become("available", "1.0.2")               // still Install
            verify(action.activeFocus)
            updates.become("ready", "1.0.2")
            verify(after.buttons[2].activeFocus)
            compare(updates.calls, [])
        }
        function test_theMessageFits_data() {
            // Whether it fits in between depends on the font.
            return [{ tag: "wide", size: 12, width: 1000, stacked: false }, { tag: "narrow", size: 12, width: 480 },
                    { tag: "large", size: 16, width: 480 }, { tag: "largest", size: 20, width: 480, stacked: true }]
        }
        function test_theMessageFits(data) {
            try {
                verify(TestSeed.setTheme(false, data.size))
                const win = readers.create(data.width, 400, true)
                readers.activate(win)
                const offer = findChild(win.contentItem, "updateBanner")
                offer.updates = updates
                updates.notes = changes("10.100.1000")
                updates.become("ready", "10.100.1000")
                tryCompare(offer, "y", 0)
                if (data.stacked !== undefined) compare(offer.stacked, data.stacked)
                const message = offer.children.find(child => child.text === offer.text)
                verify(!message.truncated)
                for (const button of offer.buttons) {
                    verify(button.x >= 0 && button.y >= 0 && button.y + button.height <= offer.height)
                    if (!offer.stacked) verify(button.x >= message.x + message.width)
                }
                mouseClick(findChild(offer, "bannerAction"))
                compare(updates.calls, ["restart"])
                // The sign-in banner may have one line only. Nothing looks out from under it or takes a press there.
                updates.restarting = false
                updates.calls = []
                updates.become("ready", "10.100.1001")
                win.banner.show("Sign in", "Go")
                verify(!offer.visible)
                mousePress(win.contentItem, win.width - 60, 52)
                win.banner.hide()
                mouseRelease(win.contentItem, win.width - 60, 52)
                compare(updates.calls, [])
                verify(offer.visible)
                offer.hide()
                tryVerify(() => !offer.visible)
                win.width = 1200                               // no line of it comes back
                verify(!offer.visible && offer.y === -offer.height)
            } finally { verify(TestSeed.setTheme(true, 12)) }
        }
        function test_linksWithParentheses() {
            const dialog = findChild(readers.create(480, 400, false).contentItem, "whatsNew")
            verify(dialog.coloredLinks("See [the guide](https://example.org/Reader_(software)) (or [that](a.md)).")
                   .match(/href="https:\/\/example.org\/Reader_\(software\)".*<\/a> \(or <a href="a.md".*<\/a>\)\.$/))
        }
        function test_checkLeavesTheOfferInPlace() {
            updates.become("ready", "1.0.1")
            updates.become("checking", "1.0.1")
            verify(banner.shown)
            compare(banner.text, "Rill 1.0.1 is ready")
        }
        function test_downloadByHand_data() {
            return [{ tag: "failed", status: "failed", canInstall: true, warning: true },
                    { tag: "not writable", status: "available", canInstall: false, warning: false }]
        }
        function test_downloadByHand(data) {
            updates.canInstall = data.canInstall
            updates.become(data.status, "1.0.1")
            compare(banner.warning, data.warning)
            compare(banner.actionLabel, "Open downloads")
            act()
            compare(updates.calls, ["openDownloads"])
            verify(!banner.shown)
        }
        function test_install() {
            updates.become("available", "1.0.1")
            act()
            compare(updates.calls, ["install"])
        }

        function test_checkFromAppMenu() {
            const win = readers.create(480, 400, true)
            readers.activate(win)
            const settings = win.parts.settings
            win.checkForUpdates()   // no updater in a package-managed copy
            verify(!settings.open)
            settings.updates = updates
            win.shortcutsDialog.show()
            verify(!win.settingsMenuEnabled)
            win.checkForUpdates()
            verify(!settings.open)
            compare(updates.calls, [])
            win.shortcutsDialog.close()

            verify(win.settingsMenuEnabled)
            updates.become("checking")   // join a background check so the result is shown
            win.checkForUpdates()
            compare(updates.calls, ["check"])
            const row = findChild(settings, "updateRow")
            const content = findChild(settings, "settingsContent")
            function inView() {
                const y = row.mapToItem(content, 0, 0).y
                return row.visible && y >= 0 && y + row.height <= content.height
            }
            tryVerify(inView)
            updates.become("offline")
            tryVerify(inView)
            verify(row.hint.includes("Could not check"))
            const action = findChild(settings, "updateAction")
            verify(action.activeFocus)
            keyClick(Qt.Key_Return)
            compare(updates.calls, ["check", "check"])

            // Reopening the update row must never press Install or Restart.
            for (const status of ["available", "downloading", "ready"]) {
                settings.showSync()
                const focus = win.activeFocusItem
                updates.become(status, "1.0.1")
                compare(win.activeFocusItem, focus)
                win.checkForUpdates()
                tryVerify(inView)
                compare(action.activeFocus, status !== "downloading")
                compare(updates.calls, ["check", "check"])
            }

            // The whole row shows, even where its button alone already fits.
            settings.showSync()
            win.checkForUpdates()
            win.minimumHeight = 0
            const fits = row.mapToItem(content.contentItem, 0, row.height).y - 2
            win.height += fits - content.height
            tryCompare(content, "height", fits)
            settings.showSync()
            win.checkForUpdates()
            tryVerify(inView)
            const height = row.height
            updates.become("available", "1.0.1 " + "with a long name ".repeat(8))
            tryVerify(() => row.height > height)
            tryVerify(inView)
            compare(updates.calls, ["check", "check"])
            keyClick(Qt.Key_Escape)
            verify(!settings.open)
        }

        function test_settingsRow() {
            page.show()
            tryCompare(page, "opacity", 1)
            const row = findChild(page, "updateRow"), action = findChild(page, "updateAction"), toggle = findChild(page, "automaticUpdates")
            verify(!row.visible && !toggle.visible)            // a copy that pacman updates
            page.updates = updates
            verify(row.visible && toggle.visible)
            compare(row.label, "Rill 1.0.0")
            const steps = [["idle", "Check for updates", "check"], ["current", "Check for updates", "check"], ["offline", "Check for updates", "check"],
                           ["available", "Install", "install"], ["ready", "Restart to update", "restart"], ["failed", "Check for updates", "check"]]
            for (const [status, label, call] of steps) {
                updates.restarting = false
                updates.calls = []
                updates.become(status, "1.0.1")
                compare(action.glyph, label)
                verify(action.enabled)
                action.clicked()
                compare(updates.calls, [call])
            }
            updates.restarting = false
            for (const status of ["checking", "downloading"]) {
                updates.become(status, "1.0.1")
                verify(!action.enabled)
                verify(row.hint.endsWith("…"))
            }
            updates.canInstall = false
            updates.become("available", "1.0.1")
            compare(action.glyph, "Open downloads")
            const before = App.settings.automaticUpdates
            verify(before)
            toggle.toggled(false)
            verify(!App.settings.automaticUpdates && !toggle.checked)
            toggle.toggled(true)
            verify(App.settings.automaticUpdates && toggle.checked)
        }
    }
}
