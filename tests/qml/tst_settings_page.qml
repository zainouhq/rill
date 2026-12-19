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
    SignalSpy { id: editSpy; target: page; signalName: "editHideRule" }
    HideRuleDialog { id: ruleDialog }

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
        function tabTo(pred) {
            for (let i = 0; i < 60; ++i) { if (pred(root.Window.activeFocusItem)) return root.Window.activeFocusItem; keyClick(Qt.Key_Tab) }
            return null
        }
        function test_showHiddenArticles() {
            try {
                compare(App.articles.count, 5)
                compare(App.saveHideRule({pattern: "beta", regex: false, title: true, summary: true, enabled: true}), "")
                compare(App.articles.count, 3)
                const toggle = tabTo(f => f && f.objectName === "showHidden")
                verify(toggle, "Show hidden articles is reachable with Tab")
                const row = find(page, c => c.label === "Show hidden articles" && c.hint !== undefined)
                tryVerify(() => row.hint.indexOf("2 articles are hidden now") === 0, 1000, row.hint)
                keyClick(Qt.Key_Space)
                verify(App.settings.showHidden)
                compare(App.articles.count, 5)
                keyClick(Qt.Key_Space)
                verify(!App.settings.showHidden)
                compare(App.articles.count, 3)
                // Starring protects an article, and the open page counts again.
                App.settings.showHidden = true
                let beta = -1
                for (let i = 0; i < App.articles.count && beta < 0; ++i)
                    if (App.articles.data(App.articles.index(i, 0), Qt.UserRole + 2).startsWith("Beta")) beta = i
                verify(beta >= 0)
                App.setStarred(App.articles.articleIdAt(beta), true)
                tryVerify(() => row.hint.indexOf("1 article is hidden now") === 0, 1000, row.hint)
            } finally {
                App.settings.showHidden = false
                TestSeed.clearHideRules()
                TestSeed.resetArticles()
            }
        }
        function test_ruleRowsKeepKeyboardFocus_data() { return [{ tag: "dark-small", dark: true, size: 12 }, { tag: "light-large", dark: false, size: 20 }] }
        function test_ruleRowsKeepKeyboardFocus(data) {
            try {
                verify(TestSeed.setTheme(data.dark, data.size))
                compare(App.saveHideRule({pattern: "alpha one", regex: false, title: true, summary: false, enabled: true}), "")
                compare(App.saveHideRule({pattern: "^beta", regex: true, title: true, summary: true, enabled: true}), "")
                const labels = () => { const out = []; (function walk(it) { for (let i = 0; i < it.children.length; ++i) { const c = it.children[i]; if (c.objectName === "hideRule") out.push(c.text); walk(c) } })(page); return out }
                tryCompare(labels(), "length", 2)
                compare(labels()[0], "alpha one")
                const second = find(page, c => c.label === "^beta" && c.hint !== undefined)
                compare(second.hint, "Regular expression in titles and summaries")
                const toggle = tabTo(f => f && f.objectName === "hideRuleEnabled" && inside(f, find(page, c => c.label === "^beta" && c.hint !== undefined)))
                verify(toggle, "the rule's switch is reachable with Tab")
                keyClick(Qt.Key_Space)
                verify(!App.hideRules[1].enabled)
                const after = root.Window.activeFocusItem
                verify(after && after.objectName === "hideRuleEnabled" && !after.checked, "focus stays on the rebuilt switch")
                verify(find(page, c => c.label === "^beta" && c.hint !== undefined).hint.indexOf("off") > 0)
                keyClick(Qt.Key_Space)
                verify(App.hideRules[1].enabled)
                keyClick(Qt.Key_Tab)
                compare(root.Window.activeFocusItem.label, "Edit rule…")
                keyClick(Qt.Key_Return)
                compare(editSpy.count, 1)
                compare(editSpy.signalArguments[0][0].pattern, "^beta")
                keyClick(Qt.Key_Tab)
                compare(root.Window.activeFocusItem.label, "Remove rule")
                keyClick(Qt.Key_Return)
                compare(App.hideRules.length, 1)
                compare(root.Window.activeFocusItem.label, "Add rule…")
                keyClick(Qt.Key_Return)
                compare(editSpy.count, 2)
                compare(editSpy.signalArguments[1][0], null)
                // Narrow windows stack the controls under the rule.
                root.width = 360
                const row = find(page, c => c.label === "alpha one" && c.hint !== undefined)
                tryVerify(() => row.stacked)
                const remove = find(row, c => c.label === "Remove rule")
                verify(remove.mapToItem(row, 0, 0).x + remove.width <= row.width)
            } finally {
                root.width = 1000
                editSpy.clear()
                TestSeed.clearHideRules()
                TestSeed.setTheme(true, 12)
            }
        }
        function test_ruleDialogValidatesPreviewsAndSaves() {
            page.close()
            try {
                ruleDialog.begin(null)
                tryCompare(ruleDialog, "opacity", 1)
                const pattern = findChild(ruleDialog, "rulePattern")
                verify(pattern.inputFocused)
                keyClick("("); keyClick("b")
                keyClick(Qt.Key_Tab)
                verify(root.Window.activeFocusItem.objectName === "ruleRegex")
                keyClick(Qt.Key_Space)
                verify(ruleDialog.regex)
                const preview = findChild(ruleDialog, "rulePreview")
                tryVerify(() => preview.text.indexOf("Invalid regular expression") === 0, 2000, preview.text)
                pattern.focusInput()
                keyClick(Qt.Key_Return)
                verify(ruleDialog.open)
                verify(findChild(ruleDialog, "ruleError").text.indexOf("Invalid") === 0)
                compare(App.hideRules.length, 0)
                // A pattern that matches nothing yet is valid.
                pattern.text = "(a+)+$"
                keyClick(Qt.Key_Return)
                verify(findChild(ruleDialog, "ruleError").text.indexOf("Nested repetition") === 0)
                pattern.text = "beta"
                findChild(ruleDialog, "ruleRegex").forceActiveFocus()
                keyClick(Qt.Key_Space)
                verify(!ruleDialog.regex)
                compare(findChild(ruleDialog, "ruleError").text, "")
                tryVerify(() => preview.text.indexOf("Hides 2 articles (2 unread), such as:") === 0, 2000, preview.text)
                verify(preview.text.indexOf("• Beta one") > 0)
                compare(App.articles.count, 5)                            // a preview hides nothing
                pattern.focusInput()
                keyClick(Qt.Key_Return)
                tryVerify(() => !ruleDialog.open)
                verify(ruleDialog.committed)
                compare(App.hideRules.length, 1)
                compare(App.articles.count, 3)
                // Editing keeps the rule's identity.
                const id = App.hideRules[0].id
                ruleDialog.begin(App.hideRules[0])
                compare(ruleDialog.title, "Edit rule")
                compare(pattern.text, "beta")
                pattern.text = "beta one"
                keyClick(Qt.Key_Return)
                tryVerify(() => !ruleDialog.open)
                compare(App.hideRules.length, 1)
                compare(App.hideRules[0].id, id)
                compare(App.articles.count, 4)
                // Escape leaves the stored rule alone.
                ruleDialog.begin(App.hideRules[0])
                pattern.text = "alpha"
                keyClick(Qt.Key_Escape)
                tryVerify(() => !ruleDialog.open)
                verify(!ruleDialog.committed)
                compare(App.hideRules[0].pattern, "beta one")
            } finally {
                ruleDialog.close()
                TestSeed.clearHideRules()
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
