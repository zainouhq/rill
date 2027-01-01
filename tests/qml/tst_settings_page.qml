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
    OpmlImportDialog { id: importDialog }

    function find(it, pred) {
        if (pred(it)) return it
        for (let i = 0; i < it.children.length; ++i) { const r = find(it.children[i], pred); if (r) return r }
        return null
    }
    // Scrolls Settings so `item` is in view, as Tab does, for a mouse click.
    function reveal(item) {
        const flick = find(page, c => c.objectName === "settingsContent")
        const y = item.mapToItem(flick.contentItem, 0, 0).y
        flick.contentY = Math.max(0, Math.min(y - flick.height / 2, flick.contentHeight - flick.height))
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
        // A dialog takes every click while it fades out, also the first ones of the next test.
        function cleanup() {
            for (const it of [ruleDialog, importDialog, page]) it.close()
            tryVerify(() => !page.visible && !ruleDialog.visible && !importDialog.visible)
        }
        function test_resizeWithNavigationFocus() {
            try {
                const reading = findChild(page, "settingsReading")
                reading.forceActiveFocus()
                root.width = 480
                verify(reading.visible && reading.activeFocus)
                keyClick(Qt.Key_Return)
                verify(choice("readingStyle", "Editorial").activeFocus)
                keyClick(Qt.Key_Backtab)
                verify(findChild(page, "settingsBack").activeFocus)
                root.width = 1280
                verify(reading.visible && reading.activeFocus && reading.active)
            } finally {
                root.width = 1000
            }
        }
        function test_categoryIsolationAndPersistence() {
            const saved = App.settings.remoteImages
            try {
                page.showAccounts()
                const accounts = findChild(page, "accountsSection")
                verify(accounts.visible)
                verify(!findChild(page, "exportOpml").visible)
                verify(!findChild(page, "shortcutKey").visible)
                root.width = 480
                root.height = 400
                const back = findChild(page, "settingsBack")
                tryVerify(() => back.visible)
                mouseClick(back)
                verify(!accounts.visible)
                compare(root.Window.activeFocusItem.glyph, "Accounts")
                const images = find(page, c => c.glyph === "Images & storage")
                mouseClick(images)
                const toggle = findChild(page, "remoteImages")
                verify(toggle.activeFocus)
                keyClick(Qt.Key_Space)
                compare(App.settings.remoteImages, !saved)
                root.width = 1000
                verify(toggle.activeFocus && !back.visible)
                page.close()
                page.show()
                mouseClick(images)
                verify(toggle.activeFocus)
                compare(toggle.checked, !saved)
            } finally {
                App.settings.remoteImages = saved
                root.width = 1000
                root.height = 700
            }
        }

        function test_headerAndMarginsSwallowInput() {
            mouseClick(root, 60, 50); mouseClick(root, 60, 50, Qt.RightButton)
            mouseClick(root, 5, root.height - 5); mouseClick(root, root.width - 5, root.height / 2, Qt.RightButton)
            mouseWheel(root, 5, root.height - 5, 0, -120)
            compare(root.underTaps, 0); compare(root.underWheels, 0)
            verify(page.open)
        }
        // RILL-45: the preview names Local as the default destination, writes nothing, and Esc discards it.
        function test_opmlImportPreviewsBeforeWriting() {
            const url = TestSeed.closedUrl() + "opml-preview-feed"
            const path = TestSeed.writeTempFile("preview.opml", "<opml><body><outline text='Imported' xmlUrl='" + url + "'/>"
                                                + "<outline text='Alpha' xmlUrl='https://alpha.example/feed'/></body></opml>")
            verify(path !== "")
            importDialog.begin(path)
            tryCompare(importDialog, "opacity", 1)
            const preview = find(importDialog, c => c.objectName === "opmlPreview")
            verify(preview.text.indexOf("1 new, 1 already in Local") >= 0, preview.text)
            keyClick(Qt.Key_Escape)
            tryVerify(() => !importDialog.visible)
            compare(TestSeed.localFeedId(url), 0)
            // Reopened, it offers the import again. (Importing here would refresh and prune the shared seed.)
            importDialog.begin(path)
            tryCompare(importDialog, "opacity", 1)
            const start = find(importDialog, c => c.objectName === "opmlStart")
            verify(start.visible && start.enabled)
            keyClick(Qt.Key_Escape)
            tryVerify(() => !importDialog.visible)
            compare(TestSeed.localFeedId(url), 0)
        }
        // A remote destination shows where nested folders go. With nothing to send, Enter sends nothing.
        function test_opmlImportRemotePreviewAndEmptyPlan() {
            const account = TestSeed.addRemoteAccount(false, true)
            const mapped = TestSeed.writeTempFile("remote.opml", "<opml><body><outline text='Tech'><outline text='Deep'>"
                                                  + "<outline text='New' xmlUrl='" + TestSeed.closedUrl() + "remote-feed'/></outline></outline></body></opml>")
            const empty = TestSeed.writeTempFile("empty.opml", "<opml><body>"
                                                 + "<outline text='Private' xmlUrl='https://me:pw@private.example/feed'/></body></opml>")
            const combo = find(importDialog, c => c.objectName === "opmlDestination")
            const choose = () => {
                for (let i = 0; i < combo.count; ++i)
                    if (Number(combo.model[i].id) === Number(account)) { combo.currentIndex = i; importDialog.refresh(); return true }
                return false
            }
            importDialog.begin(mapped)
            tryCompare(importDialog, "opacity", 1)
            verify(combo.visible)
            verify(choose())
            const rows = []
            ;(function walk(it) { for (let i = 0; i < it.children.length; ++i) { const c = it.children[i]; if (c.objectName === "opmlCategory") rows.push(c); walk(c) } })(importDialog)
            compare(rows.length, 1)
            verify(rows[0].text.indexOf("Tech / Deep") === 0, rows[0].text)
            verify(rows[0].text.indexOf("“Tech › Deep” (new)") > 0, rows[0].text)
            verify(find(importDialog, c => c.objectName === "opmlStart").enabled)
            keyClick(Qt.Key_Escape)
            tryVerify(() => !importDialog.visible)

            importDialog.path = empty
            importDialog.show()
            tryCompare(importDialog, "opacity", 1)
            verify(choose())
            const preview = find(importDialog, c => c.objectName === "opmlPreview")
            verify(preview.text.indexOf("0 new") > 0 && preview.text.indexOf("1 that can’t be added") > 0, preview.text)
            verify(!find(importDialog, c => c.objectName === "opmlStart").enabled)
            keyClick(Qt.Key_Return)
            wait(50)
            verify(!importDialog.running && !importDialog.summary)
            keyClick(Qt.Key_Escape)
            tryVerify(() => !importDialog.visible)
            TestSeed.removeAccount(account)
        }
        function selectCategory(title) {
            const button = find(page, c => c.glyph === title)
            verify(button.visible, title)
            button.Accessible.pressAction()
            waitForRendering(page)
        }
        function test_exportRowPerAccount() {
            selectCategory("Import & export")
            const rows = []
            ;(function walk(it) { for (let i = 0; i < it.children.length; ++i) { const c = it.children[i]; if (c.labelName === "exportOpml") rows.push(c); walk(c) } })(page)
            compare(rows.length, App.exportAccounts().length)
            const local = rows.find(r => r.hint === "Local subscriptions")
            verify(local)
            // New unread articles update the accounts model. The focused export button keeps focus.
            const button = find(local, c => c.label === "Choose file")
            button.forceActiveFocus()
            verify(button.activeFocus)
            const choices = page.exportChoices
            const feed = TestSeed.addFeedWithUnread(2)
            verify(feed > 0)
            TestSeed.removeFeed(feed)
            wait(50)
            verify(page.exportChoices === choices, "the export rows were rebuilt")
            compare(find(page, c => c.labelName === "exportOpml" && c.hint === "Local subscriptions"), local)
            verify(button.activeFocus)
        }
        function test_remoteImagesHint() {
            selectCategory("Images & storage")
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
            selectCategory("Images & storage")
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
            const refresh = findChild(page, "refreshInterval")
            verify(refresh && refresh.activeFocus)
            verify(Qt.colorEqual(refresh.background.border.color, Theme.accent), "keyboard focus ring")
            keyClick(Qt.Key_Space)
            tryVerify(() => refresh.popup.visible)
            keyClick(Qt.Key_Home)
            keyClick(Qt.Key_Return)
            tryCompare(App.settings, "refreshIntervalMinutes", 0)
            compare(refresh.displayText, "Manually")
            App.settings.refreshIntervalMinutes = interval
            let t = null
            for (let i = 0; i < 20 && !t; ++i) { keyClick(Qt.Key_Tab); const f = root.Window.activeFocusItem; if (f.toggled !== undefined) t = f }
            verify(t, "no Toggle reached")
            keyClick(Qt.Key_Space); compare(App.settings.reduceMotion, !motion)
            keyClick(Qt.Key_Space); compare(App.settings.reduceMotion, motion)
            Style.reduceMotion = false
        }
        function test_savedValuesOutsidePresets() {
            const minutes = App.settings.refreshIntervalMinutes, days = App.settings.retentionDays
            const size = App.settings.readingFontSize, spacing = App.settings.readingLineHeight
            try {
                App.settings.refreshIntervalMinutes = 23
                App.settings.retentionDays = 0
                App.settings.readingFontSize = 18
                App.settings.readingLineHeight = 155
                page.show()
                const refresh = findChild(page, "refreshInterval")
                compare(refresh.displayText, "Every 23 minutes")
                compare(findChild(page, "retention").displayText, "Forever")
                refresh.forceActiveFocus()
                keyClick(Qt.Key_Space)
                tryVerify(() => refresh.popup.visible)
                keyClick(Qt.Key_Home)
                keyClick(Qt.Key_Escape)
                verify(page.open && !refresh.popup.visible)
                compare(App.settings.refreshIntervalMinutes, 23)
                selectCategory("Reading")
                verify(choice("lineSpacing", "1.55").active)
                verify(tabTo(f => f === choice("articleSize", "18")))
                keyClick(Qt.Key_Right)
                verify(choice("articleSize", "19").activeFocus)
                compare(findChild(page, "typographyPreview").font.pixelSize, 19)
            } finally {
                App.settings.refreshIntervalMinutes = minutes
                App.settings.retentionDays = days
                App.settings.readingFontSize = size
                App.settings.readingLineHeight = spacing
            }
        }
        function test_searchAndAdjustSpacing() {
            const saved = App.settings.readingLineHeight
            try {
                App.settings.readingLineHeight = 160
                keyClick(Qt.Key_Slash)
                const search = findChild(page, "settingsSearch")
                verify(search && search.inputFocused)
                for (const letter of "spacing") keyClick(letter)
                keyClick(Qt.Key_Return)
                verify(choice("lineSpacing", "1.6").activeFocus)
                keyClick(Qt.Key_Right)
                compare(App.settings.readingLineHeight, 180)
                verify(choice("lineSpacing", "1.8").activeFocus)
                const preview = findChild(page, "typographyPreview")
                compare(preview.lineHeight, App.settings.readingFontSize * 1.8)
                keyClick(Qt.Key_Escape)
                verify(!page.open)
                page.show()
                compare(search.text, "")
                selectCategory("Reading")
                verify(choice("lineSpacing", "1.8").active)
            } finally { App.settings.readingLineHeight = saved }
        }
        function test_narrowSearchAndEscape() {
            try {
                root.width = 480
                page.show()
                keyClick(Qt.Key_F, Qt.ControlModifier)
                const search = findChild(page, "settingsSearch")
                verify(search && search.inputFocused)
                search.text = "zzzzzz"
                keyClick(Qt.Key_Return)
                verify(search.inputFocused && page.browsing)
                keyClick(Qt.Key_Escape)
                compare(search.text, "")
                verify(page.open)
                search.text = "remote images"
                keyClick(Qt.Key_Return)
                verify(findChild(page, "remoteImages").activeFocus)
                keyClick(Qt.Key_Slash)
                verify(search.inputFocused && page.browsing)
                root.width = 1000
                verify(search.inputFocused)
                page.showAccounts()
                verify(findChild(page, "accountsSection").visible)
                compare(search.text, "")
            } finally { root.width = 1000 }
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
        function test_sectionNavigationKeepsThePreviewInReach() {
            try {
                root.width = 1280
                root.height = 800
                const editorial = choice("readingStyle", "Editorial")
                const preview = findChild(page, "typographyPreview")
                const measure = choice("columnWidth", "Fluid")
                keyClick(Qt.Key_PageDown, Qt.ControlModifier)
                verify(editorial.activeFocus)
                tryVerify(() => preview.mapToItem(page, 0, 0).x >= editorial.mapToItem(page, editorial.width, 0).x)
                verify(preview.mapToItem(page, 0, preview.height).y <= root.height)
                verify(TestSeed.setTheme(false, 20))
                root.width = 480
                root.height = 400
                const area = findChild(page, "settingsContent")
                tryVerify(() => preview.mapToItem(page, 0, 0).y >= measure.mapToItem(page, 0, measure.height).y)
                tryVerify(() => editorial.mapToItem(area, 0, 0).y >= 0 && editorial.mapToItem(area, 0, editorial.height).y <= area.height)
                verify(editorial.activeFocus)
                keyClick(Qt.Key_PageDown, Qt.ControlModifier)
                verify(findChild(page, "remoteImages").activeFocus)
                keyClick(Qt.Key_PageDown, Qt.ControlModifier)
                verify(findChild(page, "showHidden").activeFocus)
                keyClick(Qt.Key_PageDown, Qt.ControlModifier)
                verify(inside(root.Window.activeFocusItem, findChild(page, "accountsSection")))
                keyClick(Qt.Key_PageDown, Qt.ControlModifier)
                compare(root.Window.activeFocusItem.objectName, "syncSetUp")
                keyClick(Qt.Key_PageDown, Qt.ControlModifier)
                compare(root.Window.activeFocusItem.label, "Choose file")
                keyClick(Qt.Key_PageDown, Qt.ControlModifier)
                const y = area.contentY
                keyClick(Qt.Key_PageDown)
                verify(area.contentY > y)
                keyClick(Qt.Key_PageUp, Qt.ControlModifier)
                compare(root.Window.activeFocusItem.label, "Choose file")
                mouseClick(findChild(page, "settingsBack"))
                const reading = tabTo(f => f && f.glyph === "Reading")
                verify(reading)
                keyClick(Qt.Key_Return)
                verify(editorial.activeFocus)
            } finally {
                root.width = 1000
                root.height = 700
                TestSeed.setTheme(true, 12)
            }
        }
        function test_labelsFollowLiveTextSize() {
            try {
                root.width = 480
                root.height = 400
                verify(TestSeed.setTheme(true, 12))
                const buttons = []
                function collect(item) {
                    if (item.glyph && item.visible) buttons.push(item)
                    for (const child of item.children) collect(child)
                }
                page.close()
                page.show()
                waitForRendering(page)
                collect(page)
                const sections = buttons.filter(b => b.parent === root.Window.activeFocusItem.parent)
                for (const category of sections) {
                    category.Accessible.pressAction()
                    waitForRendering(page)
                    collect(findChild(page, "settingsContent"))
                    page.browse()
                }
                compare(sections.length, 8)
                verify(buttons.filter(b => b.glyph === "Choose file").length >= 2)
                for (const glyph of ["Connect", "Set up", "Add rule", "Shortcuts", "Standard", "Ultra-compact", "Editorial", "500 MB"])
                    verify(buttons.some(b => b.glyph === glyph), glyph)
                const initial = buttons.map(b => b.width)
                for (const size of [20, 9, 12]) {
                    verify(TestSeed.setTheme(size !== 20, size))
                    waitForRendering(page)
                    for (let i = 1; i < sections.length; ++i) {
                        const a = sections[i - 1], b = sections[i]
                        verify(b.y >= a.y + a.height || b.x >= a.x + a.width, a.glyph + " and " + b.glyph)
                    }
                    for (const [i, button] of buttons.entries()) {
                        const text = root.find(button, c => c.text === button.glyph && c.contentWidth !== undefined)
                        verify(text.contentWidth <= button.width, button.glyph + " at " + size + " px needs "
                               + text.contentWidth + " px, has " + button.width)
                        const x = button.mapToItem(page, 0, 0).x
                        verify(x >= -0.5 && x + button.width <= page.width + 0.5, button.glyph)
                        if (button.glyph === "Choose file" && size === 9) verify(button.width < initial[i])
                        if (size === 12) compare(button.width, initial[i], button.glyph)
                    }
                }
            } finally {
                root.width = 1000
                root.height = 700
                TestSeed.setTheme(true, 12)
            }
        }
        function test_largeTextTabStopsStayVisible() {
            const remote = TestSeed.addRemoteAccount(false, true)
            try {
                verify(TestSeed.setTheme(true, 20))
                root.width = 480
                root.height = 400
                const area = findChild(page, "settingsContent")
                verify(area)
                waitForRendering(page)
                const reached = []
                for (const section of page.sections) {
                    page.jumpTo(section)
                    waitForRendering(page)
                    const first = root.Window.activeFocusItem
                    for (let n = 0; n < 100; ++n) {
                        keyClick(Qt.Key_Tab)
                        const item = root.Window.activeFocusItem
                        if (item === first) break
                        verify(inside(item, page))
                        const viewport = inside(item, area) ? area : page
                        const p = item.mapToItem(viewport, 0, 0)
                        const label = item.Accessible.name
                        verify(label.length > 0, "Missing accessible label for " + item)
                        verify(p.x >= -0.5 && p.x + item.width <= viewport.width + 0.5 && p.y >= -0.5
                               && p.y + item.height <= viewport.height + 0.5, label + " at " + p)
                        reached.push(item.label || item.glyph)
                    }
                    compare(root.Window.activeFocusItem, first)
                }
                for (const label of ["Add rule…", "Add account…", "Choose file", "Close (Esc)"])
                    verify(reached.includes(label), label)
            } finally {
                root.width = 1000
                root.height = 700
                TestSeed.setTheme(true, 12)
                TestSeed.removeAccount(remote)
            }
        }
        function test_unsavedFontTextResetOnReopen() {
            selectCategory("Reading")
            const tf = find(page, c => c.placeholder === "Font family")
            const saved = App.settings.readingFont
            tf.focusInput(); keyClick("X"); keyClick("y")
            compare(tf.text, saved + "Xy")
            page.close(); page.show()
            compare(tf.text, saved); compare(App.settings.readingFont, saved)
        }
        // The reading controls update the same preview and share one Reset.
        function choice(name, glyph) { return find(page, c => c.objectName === name && c.glyph === glyph) }
        function test_listDensityKeepsReadingPreviewAndFocus() {
            const standard = choice("listDensity", "Standard")
            const compact = choice("listDensity", "Ultra-compact")
            const preview = findChild(page, "typographyPreview")
            const font = preview.font
            const lineHeight = preview.lineHeight
            verify(standard && compact)
            verify(standard.Accessible.checked && !compact.Accessible.checked)
            try {
                const sample = findChild(page, "densityPreview")
                verify(sample && sample.visible)
                const height = sample.height
                verify(tabTo(f => f === standard))
                compare(compact.Accessible.role, Accessible.RadioButton)
                keyClick(Qt.Key_Right)
                verify(compact.activeFocus && App.settings.compactList)
                verify(sample.height < height)
                verify(!findChild(sample, "storySummary").visible)
                verify(!standard.Accessible.checked && compact.Accessible.checked)
                compare(preview.font, font)
                compare(preview.lineHeight, lineHeight)
                page.close()
                page.show()
                verify(compact.Accessible.checked)
                standard.Accessible.toggleAction()
                verify(standard.Accessible.checked && !App.settings.compactList)
                mouseClick(compact)
                verify(App.settings.compactList)
                keyClick(Qt.Key_Escape)
                verify(!page.open)
            } finally {
                App.settings.compactList = false
            }
        }
        function test_typographyChoicesPreviewAndReset() {
            const font = App.settings.readingFont, size = App.settings.readingFontSize
            App.settings.resetReadingTypography()
            page.close(); page.show()
            selectCategory("Reading")
            waitForRendering(page)
            try {
                const reset = findChild(page, "resetTypography")
                const preview = findChild(page, "typographyPreview")
                const tf = find(page, c => c.placeholder === "Font family")
                verify(!reset.enabled, "nothing to reset")
                const editorial = choice("readingStyle", "Editorial")
                const classic = choice("readingStyle", "Classic")
                verify(editorial && classic && editorial.active && !classic.active)
                compare(editorial.Accessible.role, Accessible.RadioButton)
                compare(classic.Accessible.role, Accessible.RadioButton)
                verify(editorial.Accessible.checked && !classic.Accessible.checked)
                const serif = preview.font.family
                mouseClick(classic)
                verify(classic.active && !editorial.active && reset.enabled)
                verify(!editorial.Accessible.checked && classic.Accessible.checked)
                compare(preview.font.family, Theme.systemFontFamily)
                verify(serif !== preview.font.family)
                editorial.Accessible.toggleAction()
                verify(editorial.Accessible.checked && !classic.Accessible.checked)
                compare(preview.font.family, serif)
                classic.Accessible.pressAction()
                verify(!editorial.Accessible.checked && classic.Accessible.checked)
                compare(preview.font.family, Theme.systemFontFamily)
                verify(choice("lineSpacing", "1.6").active && choice("columnWidth", "680 px").active)
                compare(preview.font.pixelSize, 17)
                compare(preview.lineHeight, 17 * 1.6)
                const column = preview.parent.width
                compare(preview.width, Math.min(column, 680))
                const caption = findChild(page, "typographyColumn")
                compare(caption.text, "Column: 680 px")
                // Each choice applies at once, to the setting and the preview.
                mouseClick(choice("lineSpacing", "1.8"))
                compare(App.settings.readingLineHeight, 180)
                verify(choice("lineSpacing", "1.8").active && !choice("lineSpacing", "1.6").active)
                compare(preview.lineHeight, 17 * 1.8)
                mouseClick(choice("columnWidth", "Fluid"))
                compare(App.settings.readingMeasure, -1)
                compare(preview.width, column)
                compare(caption.text, "Column: as wide as the article pane")
                App.settings.readingFontSize = 15
                mouseClick(choice("columnWidth", "60"))
                compare(App.settings.readingMeasure, 60)
                const zero = Qt.createQmlObject('import QtQuick; FontMetrics {}', root)
                zero.font = preview.font
                compare(preview.width, Math.min(column, Math.ceil(60 * zero.advanceWidth("0"))))
                verify(preview.width < column, "60 characters at 15 px are narrower than Settings")
                compare(caption.text, "Column: 60 characters, about " + Math.round(60 * zero.advanceWidth("0")) + " px")
                // Changing the font must also update a previously selected measure.
                App.settings.readingFontSize = 21
                zero.font = preview.font
                compare(caption.text, "Column: 60 characters, about " + Math.round(60 * zero.advanceWidth("0")) + " px")
                App.settings.readingFontSize = 15
                zero.destroy()
                compare(preview.lineHeight, 15 * 1.8)
                // Tab lands on the saved value. Arrows move within a group.
                verify(tabTo(f => f === choice("lineSpacing", "1.8")))
                keyClick(Qt.Key_Right)
                compare(App.settings.readingLineHeight, 140)
                verify(choice("lineSpacing", "1.4").activeFocus)
                keyClick(Qt.Key_Tab)
                verify(choice("columnWidth", "60").activeFocus)
                keyClick(Qt.Key_Left)
                keyClick(Qt.Key_Left)
                compare(App.settings.readingMeasure, -1)
                tf.text = "Literata"; tf.focusInput(); keyClick(Qt.Key_Return)
                compare(App.settings.readingFont, "Literata")
                compare(preview.font.family, "Literata")
                verify(tabTo(f => f === classic))
                keyClick(Qt.Key_Left)
                verify(editorial.active && !classic.active)
                compare(preview.font.family, "Literata")   // a custom family still wins
                compare(App.settings.readingMeasure, -1)
                compare(App.settings.readingLineHeight, 140)
                // Reset from the keyboard: everything back, and focus stays inside Settings.
                verify(reset.enabled)
                verify(tabTo(f => f === reset), "Reset is reachable with Tab")
                keyClick(Qt.Key_Return)
                compare(App.settings.readingFont, "")
                compare(App.settings.readingFontSize, 17)
                compare(App.settings.readingLineHeight, 160)
                compare(App.settings.readingMeasure, 0)
                compare(tf.text, "")
                compare(preview.font.family, serif)
                verify(editorial.active)
                verify(!reset.enabled)
                verify(inside(root.Window.activeFocusItem, page) && root.Window.activeFocusItem !== reset)
                verify(choice("lineSpacing", "1.6").active && choice("columnWidth", "680 px").active)
            } finally {
                App.settings.resetReadingTypography()
                App.settings.readingFont = font
                App.settings.readingFontSize = size
            }
        }
        // Narrow windows and large interface text keep every choice inside its row.
        function test_typographyRowsFitNarrowWindows_data() { return [{ tag: "small text", dark: true, size: 12 }, { tag: "large text", dark: false, size: 20 }] }
        function test_typographyRowsFitNarrowWindows(data) {
            try {
                verify(TestSeed.setTheme(data.dark, data.size))
                for (const width of [1000, 360]) {
                    root.width = width
                    for (const label of ["List density", "Reading style", "Line spacing", "Column width", "Reset typography"]) {
                        page.jumpTo(page.sections[label === "List density" ? 0 : 1])
                        const row = find(page, c => c.label === label && c.hint !== undefined)
                        verify(row, label)
                        const buttons = []
                        ;(function walk(it) { for (let i = 0; i < it.children.length; ++i) { const c = it.children[i]; if (c.glyph !== undefined && c.clicked !== undefined) buttons.push(c); walk(c) } })(row)
                        verify(buttons.length > 0, label)
                        tryVerify(() => buttons.every(b => { const p = b.mapToItem(row, 0, 0); return p.x >= 0 && p.x + b.width <= row.width + 0.5 && p.y >= 0 && p.y + b.height <= row.height + 0.5 }),
                                  1000, label + " at " + width)
                    }
                    const preview = findChild(page, "typographyPreview")
                    verify(preview.width <= preview.parent.width)
                }
            } finally {
                root.width = 1000
                TestSeed.setTheme(true, 12)
            }
        }
        function test_canTurnOffSavedScrollSettingAfterLosingReadSupport() {
            selectCategory("Accounts")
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
            } finally {
                TestSeed.removeAccount(account)
            }
        }
        function tabTo(pred) {
            for (let i = 0; i < 60; ++i) { if (pred(root.Window.activeFocusItem)) return root.Window.activeFocusItem; keyClick(Qt.Key_Tab) }
            return null
        }
        function test_showHiddenArticles() {
            selectCategory("Rules")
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
            selectCategory("Rules")
            try {
                verify(TestSeed.setTheme(data.dark, data.size))
                compare(App.saveHideRule({pattern: "alpha one", regex: false, title: true, summary: false, enabled: true}), "")
                compare(App.saveHideRule({pattern: "^beta", regex: true, title: true, summary: true, enabled: true}), "")
                const labels = () => { const out = []; (function walk(it) { for (let i = 0; i < it.children.length; ++i) { const c = it.children[i]; if (c.objectName === "hideRule") out.push(c.text); walk(c) } })(page); return out }
                tryCompare(labels(), "length", 2)
                compare(labels()[0], "alpha one")
                const second = find(page, c => c.label === "^beta" && c.hint !== undefined)
                compare(second.hint, "Hide · Regular expression in titles and summaries · Everywhere")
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
        function test_ruleErrorFollowsKeyboardSubmission() {
            page.close()
            try {
                verify(TestSeed.setTheme(true, 20))
                root.width = 480
                root.height = 400
                ruleDialog.begin(null)
                const pattern = findChild(ruleDialog, "rulePattern")
                const error = findChild(ruleDialog, "ruleError")
                const area = findChild(ruleDialog, "dialogContent")
                keyClick(Qt.Key_Backtab)
                verify(findChild(ruleDialog, "saveRule").activeFocus)
                keyClick(Qt.Key_End)
                keyClick(Qt.Key_Return)
                tryVerify(() => pattern.inputFocused && pattern.mapToItem(area, 0, 0).y >= 0
                          && error.visible && error.mapToItem(area, 0, error.height).y <= area.height)
                keyClick("b")
                compare(error.text, "")
                keyClick(Qt.Key_Escape)
                compare(App.hideRules.length, 0)
            } finally {
                ruleDialog.close()
                root.width = 1000
                root.height = 700
                TestSeed.setTheme(true, 12)
            }
        }
        // A rule as it was stored by an earlier version, with one of each limit a rule can have.
        function place(kind) { return App.ruleScopes().find(s => s.kind === kind) }
        function control(name) { return findChild(ruleDialog, name) }
        function pick(key) {
            const where = control("ruleScope")
            where.currentIndex = App.ruleScopes().findIndex(s => s.key === key)
            where.activated(where.currentIndex)
        }
        function press(name, key) { control(name).forceActiveFocus(Qt.TabFocusReason); keyClick(key || Qt.Key_Space) }
        function kind(acts) { return find(ruleDialog, c => c.objectName === "ruleKind" && c.modelData === acts) }
        function test_ruleEditorSavesAnExistingRuleUnchanged_data() {
            return [{ tag: "hide", rule: {pattern: "beta", regex: false, title: true, summary: false, enabled: true} },
                    { tag: "switched off", rule: {pattern: "^b", regex: true, title: true, summary: true, enabled: false} },
                    { tag: "acting", rule: {pattern: "beta", title: false, summary: false, author: true, text: true, link: true, enabled: true,
                                            acts: true, markRead: true, star: true, saveLater: true, notify: true}, kind: "feed" },
                    { tag: "folder, no pattern", rule: {pattern: "", title: true, summary: true, enabled: true, acts: true, star: true}, kind: "folder" },
                    { tag: "account", rule: {pattern: "beta", title: true, summary: true, enabled: true}, kind: "account" }]
        }
        function test_ruleEditorSavesAnExistingRuleUnchanged(data) {
            page.close()
            const feed = TestSeed.localFeedId("https://beta.example/feed")
            const folder = TestSeed.putInFolder(feed, "Places")
            try {
                const rule = Object.assign({}, data.rule, { scope: data.kind ? place(data.kind).key : "" })
                compare(App.saveHideRule(rule), "")
                const stored = App.hideRules[0]
                compare(stored.scope, rule.scope)
                for (const field of ["author", "text", "link"]) compare(stored[field], rule[field] === true, field)
                ruleDialog.begin(stored)
                tryCompare(ruleDialog, "opacity", 1)
                keyClick(Qt.Key_Return)
                verify(!ruleDialog.open, control("ruleError").text)
                compare(App.hideRules.length, 1)
                compare(JSON.stringify(App.hideRules[0]), JSON.stringify(stored))
            } finally {
                ruleDialog.close()
                TestSeed.clearHideRules()
                TestSeed.removeFolder(folder)
            }
        }
        function test_ruleEditorSetsFieldsScopeAndActionsFromTheKeyboard_data() { return [{ tag: "dark-small", dark: true, size: 12, width: 1000 }, { tag: "light-large-narrow", dark: false, size: 20, width: 480 }] }
        function test_ruleEditorSetsFieldsScopeAndActionsFromTheKeyboard(data) {
            page.close()
            const feed = TestSeed.localFeedId("https://beta.example/feed")
            const folder = TestSeed.putInFolder(feed, "Places")
            try {
                verify(TestSeed.setTheme(data.dark, data.size))
                root.width = data.width
                ruleDialog.begin(null)
                tryCompare(ruleDialog, "opacity", 1)
                // The order of Tab, with a name for each stop, all of it in view when reached.
                const area = control("dialogContent"), reached = []
                const walk = () => {
                    reached.length = 0
                    const first = root.Window.activeFocusItem
                    do {
                        const item = root.Window.activeFocusItem
                        reached.push(item.Accessible.name)
                        if (inside(item, area)) {
                            const p = () => item.mapToItem(area, 0, 0)
                            tryVerify(() => p().x >= -0.5 && p().x + item.width <= area.width + 0.5 && p().y >= -0.5 && p().y + item.height <= area.height + 0.5,
                                      1000, item.Accessible.name + " at " + p())
                        }
                        keyClick(Qt.Key_Tab)
                        wait(0)
                    } while (root.Window.activeFocusItem !== first && reached.length < 30)
                }
                walk()
                compare(reached.join(), ["Word or phrase", "Regular expression", "Match titles", "Match summaries", "Match authors", "Match text", "Match links",
                                         "Where the rule applies", "Hide articles", "Enabled", "Cancel (Esc)", "Save (Enter)"].join())
                compare(JSON.stringify(ruleDialog.current()), JSON.stringify({ id: 0, pattern: "", regex: false, enabled: true, acts: false, markRead: false, star: false, saveLater: false, notify: false,
                                                                               scope: "", title: true, summary: true, author: false, text: false, link: false }))
                const note = () => find(ruleDialog, c => c.label === "What to do" && c.hint !== undefined).hint
                verify(note().indexOf("never hidden") > 0)
                keyClick("b"); keyClick("e"); keyClick("t"); keyClick("a")
                for (const name of ["ruleTitle", "ruleAuthor", "ruleText", "ruleLink"]) press(name)
                // The list of places opens, finds one by its first letter and gives its way there.
                const where = control("ruleScope")
                compare(where.displayText, "Everywhere")
                press("ruleScope")
                tryVerify(() => where.popup.opened)
                keyClick("p")
                keyClick(Qt.Key_Return)
                tryVerify(() => !where.popup.visible)
                verify(ruleDialog.open)
                compare(where.displayText, "Places (folder)")
                verify(find(ruleDialog, c => c.label === "Where" && c.hint !== undefined).hint.endsWith(" › Places, with its subfolders"))
                // Escape in the open list closes only the list.
                press("ruleScope")
                tryVerify(() => where.popup.opened)
                keyClick(Qt.Key_Escape)
                tryVerify(() => !where.popup.visible)
                verify(ruleDialog.open)
                verify(!control("ruleStar").visible && !control("ruleMarkRead").visible)
                kind(false).forceActiveFocus(Qt.TabFocusReason)
                keyClick(Qt.Key_Right)
                verify(ruleDialog.acts && kind(true).activeFocus)
                compare(note(), "Only articles that arrive from now on are changed.")
                walk()
                compare(reached.slice(1, 7).join(), "Mark as read,Star,Save to Read Later,Notify,Enabled,Cancel (Esc)")
                // Without an action it cannot be saved, says why and keeps what was entered.
                const before = JSON.stringify(ruleDialog.current())
                press("saveRule", Qt.Key_Return)
                verify(ruleDialog.open)
                compare(control("ruleError").text, "Choose what the rule does with new articles.")
                compare(JSON.stringify(ruleDialog.current()), before)
                press("ruleStar")
                compare(control("ruleError").text, "")
                press("ruleMarkRead")
                press("ruleSaveLater")
                press("ruleNotify")
                press("saveRule", Qt.Key_Return)
                verify(!ruleDialog.open, control("ruleError").text)
                const rule = App.hideRules[0]
                compare(rule.pattern + rule.title + rule.summary + rule.author + rule.text + rule.link, "betafalsetruetruetruetrue")
                compare(rule.scope, "folder:" + folder)
                verify(rule.acts && rule.markRead && rule.star && rule.saveLater && rule.notify && rule.enabled)
                compare(App.articles.count, 5)                             // nothing already here changes
                // The list says all of it.
                page.show()
                selectCategory("Rules")
                const row = find(page, c => c.label === "beta" && c.hint !== undefined)
                compare(row.hint, "Mark as read, star, save to Read Later and notify · Words in summaries, authors, text and links · " + App.ruleScopes().find(s => s.key === rule.scope).path + " (folder)")
            } finally {
                ruleDialog.close()
                root.width = 1000
                TestSeed.setTheme(true, 12)
                TestSeed.clearHideRules()
                TestSeed.removeFolder(folder)
            }
        }
        function test_ruleEditorKeepsWhatWasEnteredForASlowRule() {
            page.close()
            // In a long unbroken word this ordinary pattern reads the rest of it from every letter.
            const articles = [1, 2, 3, 4].map(n => TestSeed.addArticle("Long " + n, "<p>" + "a".repeat(12000) + "</p>", "https://fixture.example/" + n))
            const feed = App.articleDetails(articles[0]).feedId
            try {
                ruleDialog.begin(null)
                tryCompare(ruleDialog, "opacity", 1)
                control("rulePattern").text = "(\\w+ )?zebra"
                pick("feed:" + feed)
                for (const name of ["ruleRegex", "ruleText", "ruleTitle"]) press(name)
                kind(true).clicked()
                press("ruleStar")
                const before = JSON.stringify(ruleDialog.current())
                TestSeed.setSlowRuleLimit(true)
                press("saveRule", Qt.Key_Return)
                verify(ruleDialog.open)
                verify(control("ruleError").visible && control("ruleError").text.indexOf("too slow to run on every article") > 0, control("ruleError").text)
                compare(JSON.stringify(ruleDialog.current()), before)
                compare(ruleDialog.current().scope + ruleDialog.current().text + ruleDialog.current().star, "feed:" + feed + "truetrue")
                compare(App.hideRules.length, 0)
                tryVerify(() => control("rulePreview").text.indexOf("too slow") > 0, 3000, control("rulePreview").text)
                // Without the text it is fast enough.
                TestSeed.setSlowRuleLimit(false)
                press("ruleText")
                press("saveRule", Qt.Key_Return)
                verify(!ruleDialog.open, control("ruleError").text)
            } finally {
                TestSeed.setSlowRuleLimit(false)
                ruleDialog.close()
                TestSeed.clearHideRules()
                TestSeed.removeFeed(feed)
            }
        }
        function test_notificationsPauseAndSayWhenThereAreNone() {
            selectCategory("Rules")
            const row = find(page, c => c.label === "Show notifications" && c.hint !== undefined)
            const toggle = findChild(page, "showNotifications")
            try {
                verify(row.visible && toggle.checked)
                verify(row.hint.startsWith("Rules with Notify announce"), row.hint)
                toggle.forceActiveFocus(Qt.TabFocusReason)
                keyClick(Qt.Key_Space)
                verify(!App.settings.notifications)
                verify(row.hint.startsWith("Paused."), row.hint)
                TestSeed.setNotifications("unavailable")
                verify(row.hint.startsWith("Notifications are unavailable"), row.hint)
                keyClick(Qt.Key_Space)
                verify(App.settings.notifications && toggle.activeFocus)
                TestSeed.setNotifications("available")
                verify(row.hint.startsWith("Rules with Notify announce"), row.hint)
            } finally {
                TestSeed.setNotifications("available")
                App.settings.notifications = true
            }
        }
        // macOS wants a permission first. Settings says what is missing and has the button for it.
        function test_notificationsNeedAPermissionOnMacOS() {
            selectCategory("Rules")
            const row = find(page, c => c.label === "Show notifications" && c.hint !== undefined)
            const allow = findChild(page, "allowNotifications")
            const toggle = findChild(page, "showNotifications")
            const before = TestSeed.notificationRequests()
            try {
                verify(row.visible && !allow.visible)
                TestSeed.setNotifications("unasked")
                verify(row.hint.startsWith("macOS has to allow them first."), row.hint)
                const notify = find(ruleDialog, c => c.name === "ruleNotify" && c.hint !== undefined)
                verify(notify.hint.startsWith("macOS asks for permission"), notify.hint)
                verify(allow.visible)
                compare(allow.Accessible.name, "Allow notifications")
                tryVerify(() => toggle.x >= allow.x + allow.width)          // beside the switch
                mouseClick(allow)
                compare(TestSeed.notificationRequests().asked, before.asked + 1)
                TestSeed.setNotifications("refused")
                verify(row.hint.startsWith("macOS blocks Rill's notifications."), row.hint)
                compare(allow.Accessible.name, "Open System Settings")
                verify(notify.hint.startsWith("macOS blocks Rill's notifications."), notify.hint)
                allow.forceActiveFocus(Qt.TabFocusReason)
                keyClick(Qt.Key_Space)
                compare(TestSeed.notificationRequests().opened, before.opened + 1)
                compare(TestSeed.notificationRequests().asked, before.asked + 1)
                // The person comes back from there: the button goes, and the keyboard stays in Settings.
                TestSeed.setNotifications("available")
                verify(!allow.visible)
                verify(row.hint.startsWith("Rules with Notify announce"), row.hint)
                verify(notify.hint.startsWith("Announces articles"), notify.hint)
                keyClick(Qt.Key_Tab)
                verify(page.activeFocus || find(page, c => c.activeFocus === true))
            } finally {
                TestSeed.setNotifications("available")
            }
        }
        function test_rulePlaceFollowsAMove() {
            const beta = TestSeed.localFeedId("https://beta.example/feed")
            const folder = TestSeed.putInFolder(beta, "Places")
            try {
                compare(App.saveHideRule({ pattern: "nothing", title: true, enabled: true, scope: "feed:" + beta }), "")
                selectCategory("Rules")
                const row = () => find(page, c => c.label === "nothing" && c.hint !== undefined)
                verify(row().hint.endsWith(" › Places › Beta"), row().hint)
                const edit = find(row(), c => c.label === "Edit rule…")
                edit.forceActiveFocus(Qt.TabFocusReason)
                TestSeed.removeFolder(folder)                             // as a sync can, with Settings open
                tryVerify(() => row().hint.indexOf("Places") < 0 && row().hint.endsWith(" › Beta"), 1000, row().hint)
                verify(edit.activeFocus)
            } finally {
                TestSeed.clearHideRules()
                TestSeed.removeFolder(folder)
            }
        }
        function test_openEditorFollowsItsPlace() {
            page.close()
            const beta = TestSeed.localFeedId("https://beta.example/feed")
            const folder = TestSeed.putInFolder(beta, "Places")
            try {
                const where = control("ruleScope"), preview = control("rulePreview")
                const hint = () => find(ruleDialog, c => c.label === "Where" && c.hint !== undefined).hint
                ruleDialog.begin(null)
                tryCompare(ruleDialog, "opacity", 1)
                control("rulePattern").text = "beta"
                pick("folder:" + folder)
                tryVerify(() => preview.text.indexOf("Hides 2 articles") === 0, 2000, preview.text)
                // A feed leaves the folder while the editor is open.
                const other = TestSeed.putInFolder(beta, "Elsewhere")
                tryCompare(preview, "text", "Matches no articles now.", 2000)
                compare(where.displayText, "Places (folder)")
                pick("feed:" + beta)
                verify(hint().endsWith(" › Elsewhere › Beta"), hint())
                // An open list keeps its rows and catches up when it closes.
                press("ruleScope")
                tryVerify(() => where.popup.opened)
                const rows = where.count
                TestSeed.removeFolder(other)
                wait(50)
                compare(where.count, rows)
                keyClick(Qt.Key_Escape)
                tryCompare(where, "count", rows - 1)
                compare(where.displayText, "Beta")
                verify(hint().indexOf("Elsewhere") < 0 && hint().endsWith(" › Beta"), hint())
                // A place that is gone is not replaced by another one.
                pick("folder:" + folder)
                TestSeed.removeFolder(folder)
                tryVerify(() => hint() === "This place was removed.", 1000, hint())
                compare(where.displayText, "")
                failOnWarning(/TypeError/)
                press("ruleScope")
                tryVerify(() => where.popup.opened)
                keyClick(Qt.Key_Return)                                   // without choosing another one
                tryVerify(() => !where.popup.visible)
                compare(ruleDialog.current().scope, "folder:" + folder)
                press("saveRule", Qt.Key_Return)
                verify(ruleDialog.open)
                compare(control("ruleError").text, "The account, folder or feed of this rule was removed.")
                compare(App.hideRules.length, 0)
            } finally {
                ruleDialog.close()
                TestSeed.clearHideRules()
                TestSeed.removeFolder(folder)
            }
        }
        function test_longNamesAreShownInFull() {
            page.close()
            const name = "An account with a rather long name that differs only at the very end "
            const accounts = ["one", "two"].map(end => TestSeed.addRemoteAccount(false, true, "", name + end))
            try {
                verify(TestSeed.setTheme(true, 20))
                root.width = 480
                ruleDialog.begin(null)
                tryCompare(ruleDialog, "opacity", 1)
                pick("account:" + accounts[1])
                compare(find(ruleDialog, c => c.label === "Where" && c.hint !== undefined).hint, name + "two")
                press("ruleScope")
                const where = control("ruleScope")
                tryVerify(() => where.popup.opened)
                const option = find(where.popup.contentItem, c => c.text === name + "two (account)" && c.contentItem !== undefined)
                const text = option.contentItem
                verify(!text.truncated && text.lineCount > 1 && text.contentHeight <= text.height + 0.5 && text.contentWidth <= text.width + 0.5)
                keyClick(Qt.Key_Escape)
            } finally {
                ruleDialog.close()
                root.width = 1000
                TestSeed.setTheme(true, 12)
                accounts.forEach(id => TestSeed.removeAccount(id))
            }
        }
        function test_deepPlacesStayReadable() {
            page.close()
            const folders = [TestSeed.putInFolder(TestSeed.localFeedId("https://beta.example/feed"), "Level 0")]
            try {
                for (let i = 1; i < 30; ++i) folders.push(TestSeed.wrapFolder(folders[i - 1], "Level " + i))
                verify(folders.every(id => id > 0))
                ruleDialog.begin(null)
                tryCompare(ruleDialog, "opacity", 1)
                const where = control("ruleScope")
                pick("folder:" + folders[0])
                compare(App.ruleScopes()[where.currentIndex].depth, 30)
                press("ruleScope")
                tryVerify(() => where.popup.opened)
                const option = find(where.popup.contentItem, c => c.text === "Level 0 (folder)" && c.contentItem !== undefined)
                verify(option.contentItem.width >= option.contentItem.implicitWidth, "room for the name: " + option.contentItem.width)
                keyClick(Qt.Key_Escape)
            } finally {
                ruleDialog.close()
                folders.forEach(id => TestSeed.removeFolder(id))
            }
        }
        // Feeds name themselves: markup in a name is shown, never rendered or loaded.
        function test_ruleScopeNamesArePlainText() {
            page.close()
            const name = "<img src='https://tracker.example/x.png'><b>Bold</b>"
            const folder = TestSeed.putInFolder(TestSeed.localFeedId("https://beta.example/feed"), name)
            try {
                compare(App.saveHideRule({ pattern: "beta", title: true, enabled: true, scope: "folder:" + folder }), "")
                ruleDialog.begin(App.hideRules[0])
                tryCompare(ruleDialog, "opacity", 1)
                const where = control("ruleScope")
                compare(where.contentItem.text, name + " (folder)")
                compare(where.contentItem.textFormat, Text.PlainText)
                press("ruleScope")
                tryVerify(() => where.popup.opened)
                const option = find(where.popup.contentItem, c => c.text === name + " (folder)" && c.contentItem !== undefined)
                compare(option.contentItem.textFormat, Text.PlainText)
            } finally {
                ruleDialog.close()
                TestSeed.clearHideRules()
                TestSeed.removeFolder(folder)
            }
        }
        function test_ruleEditorRefusesWhatCannotWork() {
            page.close()
            const feed = TestSeed.localFeedId("https://beta.example/feed")
            const folder = TestSeed.putInFolder(feed, "Places")
            try {
                ruleDialog.begin(null)
                tryCompare(ruleDialog, "opacity", 1)
                const pattern = control("rulePattern"), error = control("ruleError"), preview = control("rulePreview")
                const refuse = why => {
                    const before = JSON.stringify(ruleDialog.current())
                    press("saveRule", Qt.Key_Return)
                    verify(ruleDialog.open)
                    verify(error.visible && error.text.indexOf(why) === 0, error.text)
                    compare(JSON.stringify(ruleDialog.current()), before)
                    compare(App.hideRules.length, 0)
                }
                // Nothing to look in.
                pattern.text = "beta"
                press("ruleTitle"); press("ruleSummary")
                refuse("Choose at least one part")
                press("ruleTitle")
                tryVerify(() => preview.text.indexOf("Hides ") === 0, 2000, preview.text)
                // The preview follows the fields. Until it does, it does not describe the rule before.
                const height = preview.height
                press("ruleTitle"); press("ruleAuthor")
                compare(preview.text, "Checking what matches…")
                compare(preview.height, height)
                tryCompare(preview, "text", "Matches no articles now.", 2000)
                press("ruleTitle"); press("ruleAuthor")
                // An empty pattern: for hiding never, for acting only in a folder or feed.
                pattern.text = " "
                refuse("Enter a word")
                kind(true).clicked()
                press("ruleStar")
                refuse("Enter a word")
                pick(place("account").key)
                refuse("Enter a word")
                tryCompare(preview, "text", "", 2000)
                pick("folder:" + folder)
                // The preview shows the matches in that place, also before an action is chosen.
                press("ruleStar")
                tryVerify(() => preview.text.indexOf("Matches 2 articles now (") === 0, 2000, preview.text)
                refuse("Choose what the rule does")
                press("ruleStar")
                press("saveRule", Qt.Key_Return)
                verify(!ruleDialog.open, error.text)
                compare(App.hideRules[0].scope, "folder:" + folder)
                page.show()
                selectCategory("Rules")
                const row = find(page, c => c.label === "Every new article" && c.hint !== undefined)
                verify(row.hint.indexOf("Star · Local") === 0 && row.hint.indexOf(" in ") < 0, row.hint)
            } finally {
                ruleDialog.close()
                TestSeed.clearHideRules()
                TestSeed.removeFolder(folder)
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
            selectCategory("Accounts")
            failOnWarning(/Invalid write/)
            const acc = localAccount(), before = App.markReadOnScroll(acc.id)
            reveal(accountToggle(acc.name))                             // the page is taller than the window
            mouseClick(accountToggle(acc.name))
            compare(App.markReadOnScroll(acc.id), !before)
            tryCompare(accountToggle(acc.name), "checked", !before)
            accountToggle(acc.name).forceActiveFocus(); keyClick(Qt.Key_Space)
            compare(App.markReadOnScroll(acc.id), before)
            tryCompare(accountToggle(acc.name), "checked", before)
        }
        function test_offlineImages() {
            selectCategory("Images & storage")
            const id = TestSeed.savePage(TestSeed.servePage("Saved"), '<img alt="Lake" src="/images/settings/plain">')
            verify(id > 0)
            const usage = findChild(page, "offlineImageUsage")
            const clear = findChild(page, "clearOfflineImages")
            const toggle = findChild(page, "offlineImages")
            try {
                compare(usage.text, "No images stored")
                verify(!clear.enabled)
                verify(!toggle.checked)
                const row = find(page, c => c.label === "Keep saved images offline" && c.hint !== undefined)
                App.settings.remoteImages = false
                verify(row.hint.indexOf("Needs Load remote images") >= 0)
                App.settings.remoteImages = true
                verify(row.hint.indexOf("Needs Load remote images") < 0)
                // Keyboard: Tab reaches the toggle and Space turns it on, which fills the cache.
                for (let i = 0; i < 40 && !toggle.activeFocus; ++i) keyClick(Qt.Key_Tab)
                verify(toggle.activeFocus)
                keyClick(Qt.Key_Space)
                verify(App.settings.offlineImages)
                tryCompare(usage, "text", "1 image, under 0.1 MB of 250 MB", 5000)
                reveal(choice("offlineLimit", "500 MB"))
                mouseClick(choice("offlineLimit", "500 MB"))
                compare(App.settings.offlineImageLimitMB, 500)
                verify(choice("offlineLimit", "500 MB").active && !choice("offlineLimit", "250 MB").active)
                compare(usage.text, "1 image, under 0.1 MB of 500 MB")
                verify(clear.enabled)
                clear.forceActiveFocus()
                keyClick(Qt.Key_Space)
                compare(usage.text, "No images stored")
                verify(!clear.enabled)
                verify(!clear.activeFocus)
                verify(App.settings.offlineImages)                     // clearing keeps the setting
            } finally {
                App.settings.offlineImages = false
                App.settings.offlineImageLimitMB = 250
                App.settings.remoteImages = true
                TestSeed.removeArticle(id)
            }
        }
    }
}
