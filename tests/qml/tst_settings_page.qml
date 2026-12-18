import QtQuick
import QtTest
import Rill

// Settings: opaque to input, keyboard reachable with Tab kept inside, closed() signal, font field reset, account toggles.
Item {
    id: root
    width: 1000; height: 700

    property int underTaps: 0
    property int underWheels: 0
    Rectangle {
        anchors.fill: parent; color: "gray"
        TapHandler { acceptedButtons: Qt.LeftButton | Qt.RightButton; onTapped: root.underTaps++ }
        WheelHandler { onWheel: root.underWheels++ }
    }
    TextInput { id: outside; width: 100; height: 20; activeFocusOnTab: true }

    SettingsPage { id: page }
    SignalSpy { id: closedSpy; target: page; signalName: "closed" }

    function find(it, pred) {
        if (pred(it)) return it
        for (let i = 0; i < it.children.length; ++i) { const r = find(it.children[i], pred); if (r) return r }
        return null
    }
    function inside(item, ancestor) { for (let p = item; p; p = p.parent) if (p === ancestor) return true; return false }
    function localAccount() {
        for (let i = 0; i < App.accounts.rowCount(); ++i)
            if (App.accounts.data(App.accounts.index(i, 0), Qt.UserRole + 3) === "local") return App.accountDetails(App.accounts.data(App.accounts.index(i, 0), Qt.UserRole + 1))
        return {}
    }
    function accountToggle(name) { const row = find(page, c => c.label === name && c.hint === "Local feeds"); return row ? find(row, c => c.toggled !== undefined && c.checked !== undefined) : null }

    TestCase {
        name: "SettingsPage"
        when: windowShown

        function init() { Style.reduceMotion = false; closedSpy.clear(); root.underTaps = 0; root.underWheels = 0; page.show(); tryCompare(page, "opacity", 1) }
        function cleanup() { page.close(); tryVerify(() => !page.visible) }

        function test_headerAndMarginsSwallowInput() {
            mouseClick(root, 60, 50); mouseClick(root, 60, 50, Qt.RightButton)
            mouseClick(root, 5, root.height - 5); mouseClick(root, root.width - 5, root.height / 2, Qt.RightButton)
            mouseWheel(root, 5, root.height - 5, 0, -120)
            compare(root.underTaps, 0); compare(root.underWheels, 0)
            verify(page.open)
        }
        function test_remoteImagesHint() {
            const row = find(page, c => c.label === "Load remote images" && c.hint !== undefined)
            verify(row)
            for (const phrase of ["audio", "video", "embedded players", "external resources", "Load images once", "website is separate"])
                verify(row.hint.indexOf(phrase) >= 0, phrase)
            const text = find(row, c => c.text === row.hint)
            try {
                root.width = 360
                tryVerify(() => row.width < 360)
                verify(text.visible && text.lineCount > 2)
                verify(text.width <= row.width && text.contentWidth <= text.width + 1)
                // Rows and their label columns lay out on the next polish.
                tryVerify(() => text.mapToItem(row, 0, 0).y >= 0 && text.mapToItem(row, 0, 0).y + text.height <= row.height)
            } finally {
                root.width = 1000
            }
        }
        function test_remoteImagesToggle() {
            const toggle = findChild(page, "remoteImages")
            verify(toggle.checked)
            for (let i = 0; i < 30 && !toggle.activeFocus; ++i) keyClick(Qt.Key_Tab)
            verify(toggle.activeFocus)
            keyClick(Qt.Key_Space)
            verify(!App.settings.remoteImages)
            verify(TestSeed.repeatKey(Qt.Key_Return))
            verify(!App.settings.remoteImages)
            verify(TestSeed.repeatKey(Qt.Key_Enter))
            verify(!App.settings.remoteImages)
            keyClick(Qt.Key_Return)
            verify(App.settings.remoteImages)
        }
        function test_tabCyclesInsidePage() {
            const seen = []
            for (let i = 0; i < 80; ++i) {
                keyClick(Qt.Key_Tab)
                const f = root.Window.activeFocusItem
                verify(inside(f, page), "Tab left Settings: " + f)
                if (seen.length && f === seen[0]) break
                seen.push(f)
            }
            verify(seen.length > 10, "only " + seen.length + " stops")
            compare(seen[seen.length - 1].label, "Close (Esc)")       // the header button closes the cycle
            verify(!outside.activeFocus)
            keyClick(Qt.Key_Backtab); compare(root.Window.activeFocusItem, seen[seen.length - 1])
        }
        function test_keyboardActivatesControls() {
            const motion = App.settings.reduceMotion, interval = App.settings.refreshIntervalMinutes
            keyClick(Qt.Key_Tab)
            const off = root.Window.activeFocusItem
            compare(off.glyph, "off")                                 // first stop: "Refresh every: off"
            verify(find(off, c => c !== off && c.border && c.border.width === 1 && c.visible && Qt.colorEqual(c.border.color, Theme.accent)), "focus ring")
            keyClick(Qt.Key_Return); compare(App.settings.refreshIntervalMinutes, 0)
            App.settings.refreshIntervalMinutes = interval
            let t = null
            for (let i = 0; i < 20 && !t; ++i) { keyClick(Qt.Key_Tab); const f = root.Window.activeFocusItem; if (f.toggled !== undefined) t = f }
            verify(t, "no Toggle reached")
            keyClick(Qt.Key_Space); compare(App.settings.reduceMotion, !motion)
            keyClick(Qt.Key_Space); compare(App.settings.reduceMotion, motion)
            Style.reduceMotion = false
        }
        function test_closeEmitsClosedOnce() {
            page.close(); page.close()
            compare(closedSpy.count, 1)
            page.show(); mouseClick(find(page, c => c.label === "Close (Esc)"))
            compare(closedSpy.count, 2); verify(!page.open)
            compare(root.underTaps, 0)
        }
        function test_focusReturnsToLastControl() {
            keyClick(Qt.Key_Tab); keyClick(Qt.Key_Tab)
            const before = root.Window.activeFocusItem
            outside.forceActiveFocus()                                 // e.g. a dialog opened from Settings
            page.forceActiveFocus()                                    // what Main does when that dialog closes
            compare(root.Window.activeFocusItem, before)
        }
        function test_unsavedFontTextResetOnReopen() {
            const tf = find(page, c => c.placeholder === "Font family")
            const saved = App.settings.readingFont
            tf.focusInput(); keyClick("X"); keyClick("y")
            compare(tf.text, saved + "Xy")
            page.close(); page.show()
            compare(tf.text, saved); compare(App.settings.readingFont, saved)
        }
        function test_canTurnOffSavedScrollSettingAfterLosingReadSupport() {
            const account = TestSeed.addRemoteAccount(true)
            try {
                const toggle = () => root.find(root.find(page, c => c.label === "Remote"), c => c.toggled !== undefined && c.checked !== undefined)
                verify(toggle().checked)
                verify(toggle().enabled)
                toggle().forceActiveFocus()
                keyClick(Qt.Key_Space)
                verify(!App.markReadOnScroll(account))
                verify(!toggle().enabled)
                compare(root.Window.activeFocusItem, root.find(page, c => c.label === "Remove account" && c.visible))
                keyClick(Qt.Key_Tab)
                compare(root.Window.activeFocusItem, root.find(page, c => c.label === "Add account…" && c.visible))
                keyClick(Qt.Key_Tab)
                compare(root.Window.activeFocusItem.label, "Add Miniflux account…")
            } finally {
                TestSeed.removeAccount(account)
            }
        }
        function test_markReadToggle() {
            failOnWarning(/Invalid write/)
            const acc = localAccount(), before = App.markReadOnScroll(acc.id)
            mouseClick(accountToggle(acc.name))
            compare(App.markReadOnScroll(acc.id), !before)
            tryCompare(accountToggle(acc.name), "checked", !before)
            accountToggle(acc.name).forceActiveFocus(); keyClick(Qt.Key_Space)
            compare(App.markReadOnScroll(acc.id), before)
            tryCompare(accountToggle(acc.name), "checked", before)
        }
    }
}
