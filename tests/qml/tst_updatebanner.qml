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
        property var calls: []
        signal changed()
        function become(next, newer) { status = next; version = newer || ""; changed() }
        function check() { calls.push("check") }
        function install() { calls.push("install") }
        function restart() { calls.push("restart"); restarting = true; changed() }
        function openDownloads() { calls.push("openDownloads") }
    }
    Component { id: updatesComponent; Updates {} }
    Component { id: bannerComponent; UpdateBanner { updates: null } }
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
        function cleanup() { readers.closeAll(); page.updates = null; page.close(); tryVerify(() => !page.visible) }
        function act() {
            tryCompare(banner, "y", 0)
            mouseClick(banner, banner.width - 44 - 8, 18)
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
