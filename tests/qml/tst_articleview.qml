import QtQuick
import QtTest
import QtWebEngine
import Rill

// The view sits outside the TestCase (which is invisible) so the web view renders and grabs.
// Link clicks are scripted from the ApplicationWorld (a Ctrl/Cmd-click carries the same background-tab
// disposition as a real middle click); the frame tests use real synthetic mouse clicks.
Item {
    id: root
    width: 900; height: 700
    property bool macReader: false
    Binding { target: Style.desktop; property: "platform"; value: "macos"; when: root.macReader }
    ArticleView { id: view; anchors.fill: parent }
    HighlightsDialog { id: highlightsDlg; onJumpRequested: function(id) { view.jumpToHighlight(id) } }

    TestCase {
        id: tc
        name: "ArticleView"
        when: windowShown
        ReaderWindows { id: readers; testCase: tc }
        SignalSpy { id: toastSpy; target: App; signalName: "toast" }
        SignalSpy { id: popSpy; target: view; signalName: "popRequested" }
        SignalSpy { id: endSpy; target: view; signalName: "reachedEnd" }
        SignalSpy { id: tagsSpy; target: view; signalName: "tagsRequested" }
        SignalSpy { id: highlightsSpy; target: view; signalName: "highlightsRequested" }
        SignalSpy { id: jumpSpy; target: highlightsDlg; signalName: "jumpRequested" }

        property int fixtureFeed: 0
        property var statuses: []
        // Also while the website covers it. It moves to another place for full screen.
        function web() {
            const find = item => {
                if (typeof item.loadHtml === "function" && item !== view.browser) return item
                for (let i = 0; i < item.children.length; ++i) { const found = find(item.children[i]); if (found) return found }
                return null
            }
            return find(view)
        }
        function webX() { return web().mapToItem(view, 0, 0).x }
        function snapshot() {
            const body = findChild(view, "articleHeadline").parent.parent.parent
            for (let j = 0; j < body.children.length; ++j) if (body.children[j].sourceSize !== undefined) return body.children[j]
            return null
        }
        function js(code, world) { let r = "pending"; web().runJavaScript(code, world, function(v) { r = v }); tryVerify(() => r !== "pending", 5000); return r }
        function appJs(code) { return js(code, WebEngineScript.ApplicationWorld) }
        function fixture(title, html, url) {
            const id = TestSeed.addArticle(title, html, url)
            verify(id > 0)
            fixtureFeed = App.articleDetails(id).feedId
            return id
        }
        // The page this one replaces, such as the blank one from the last cleanup, can still report
        // its own finished load. Wait for this article's document, or a script goes to a page that is
        // about to be replaced: it finds nothing there, or never answers. The last report must be a
        // finished one: `loading` turns false before the report arrives, and one left over would end
        // the next expectLoad() early.
        function open(id) {
            statuses = []
            view.articleId = id
            const finished = () => [WebEngineView.LoadSucceededStatus, WebEngineView.LoadFailedStatus].includes(statuses[statuses.length - 1])
            tryVerify(() => finished() && !web().loading
                      && (view.loadFailed || !view.displayedContent || view.shownDocument === String(view.renderGeneration)), 15000)
        }
        // The snapshot's opacity each time a rendered document settles (is shown and back in place).
        property var settleOpacities: []
        function initTestCase() {
            if (Qt.platform.os === "osx") readers.activate(root.Window.window)
            web().loadingChanged.connect(function(c) { tc.statuses.push(c.status) })
            view.settlingChanged.connect(function() { if (view.settling === null) tc.settleOpacities.push(snapshot().opacity) })
        }
        function cleanupTestCase() {
            if (view.renderGeneration) readers.drainScripts(view)
        }
        function init() { TestSeed.resetArticles(); TestSeed.clearOpenedUrls(); toastSpy.clear(); endSpy.clear(); Style.reduceMotion = false }
        function cleanup() {
            view.closeBrowser()
            view.browserLoads = true
            view.articleId = 0
            while (TestSeed.releaseReader(false, "")) {}
            App.settings.remoteImages = true
            view.playerOrigin = "https://www.youtube-nocookie.com"
            view.fullScreenAllowed = true
            web().settings.javascriptCanOpenWindows = false
            if (fixtureFeed > 0) { TestSeed.removeFeed(fixtureFeed); fixtureFeed = 0 }
            App.settings.resetReadingTypography()
            App.settings.listWidth = 320
            root.width = 900
            root.macReader = false
            // The closing backdrop still consumes clicks until its fade ends.
            tryCompare(highlightsDlg, "visible", false)
        }

        function images(prefix) {
            const path = "/images/" + prefix + "/"
            return '<img alt="Mountain lake" src="' + path + 'plain">'
                 + '<img srcset="' + path + 'choice 1x">'
                 + '<div style="background-image:url(' + path + 'background)">Caption</div>'
                 + '<img src="' + path + 'redirect">'
        }
        function expectLoad(action) {
            statuses = []
            action()
            tryVerify(() => statuses.indexOf(WebEngineView.LoadSucceededStatus) >= 0, 5000)
        }
        // Read Later tags (RILL-54): only a saved article shows its tags and the tag button.
        function test_tagsOnlyOnSavedArticles() {
            const feedArticle = fixture("Plain story", "<p>Feed text</p>", "https://example.test/plain")
            const saved = TestSeed.saveLink("https://saved.example/view", "Saved story")
            try {
                const button = findChild(view, "tagsButton")
                const header = findChild(view, "articleTags")
                open(feedArticle)
                verify(!button.visible)
                verify(!header.visible)
                tagsSpy.clear()
                view.editTags()                                          // G still asks: the editor says to save it first
                compare(tagsSpy.count, 1)
                open(saved)
                verify(button.visible)
                verify(!header.visible)                                  // nothing to list yet
                button.clicked()
                compare(tagsSpy.count, 2)
                verify(App.tagArticle(saved, "Rust").error === "")
                verify(App.tagArticle(saved, "async").error === "")
                tryVerify(() => header.visible)
                verify(header.text.indexOf("async, Rust") >= 0)
                waitForItemPolished(header.parent)                       // the header column has made room for it
                mouseClick(header)
                compare(tagsSpy.count, 3)
                compare(TestSeed.openedUrls().length, 0)                 // the tags, not the title's link
                const rust = App.articleTags(saved).find(t => t.label === "Rust").id
                verify(App.renameTag(rust, "Rust lang").error === "")
                tryVerify(() => header.text.indexOf("async, Rust lang") >= 0)
            } finally {
                view.articleId = 0
                TestSeed.clearReadLater()
            }
        }

        // ---- highlights (RILL-55) -------------------------------------------------------------
        // The same sentence twice, its words split differently by markup each time.
        readonly property string repeated: "<p>Intro paragraph text here.</p>"
            + "<p>The <em>same</em> sentence <a href=\"https://elsewhere.example/\">repeats</a> here.</p>"
            + "<p>Some middle words between.</p>"
            + "<p>The same <strong>sentence repeats</strong> here.</p>"
            + "<p>Closing paragraph text.</p>"
        function savedWith(html) {
            const id = TestSeed.saveLink("https://saved.example/highlights", "Highlights")
            verify(id > 0)
            verify(TestSeed.setSavedContent(id, html))
            return id
        }
        // Each highlight mark: its highlight, its text and which paragraph of the article it is in.
        function marks() {
            return appJs("Array.from(document.querySelectorAll('mark[data-rill-hl]')).map(m => ({id: m.dataset.rillHl, text: m.textContent,"
                         + " note: m.classList.contains('rill-note'), p: Array.from(document.querySelectorAll('.rill-body p')).indexOf(m.closest('p'))}))")
        }
        function markedText(id) { return marks().filter(m => m.id === String(id)).map(m => m.text).join("") }
        function markedParagraphs(id) { return Array.from(new Set(marks().filter(m => m.id === String(id)).map(m => m.p))) }
        function selectParagraph(p) {
            verify(appJs("(function(){const r=document.createRange();r.selectNodeContents(document.querySelectorAll('.rill-body p')[" + p + "]);"
                         + "const s=getSelection();s.removeAllRanges();s.addRange(r);return s.toString().length>0})()"))
        }
        // Waits for the next render of the open article to be shown and its highlights placed.
        function placedAfter(action) {
            const before = view.shownDocument
            action()
            tryVerify(() => view.shownDocument !== before && view.shownDocument !== "" && view.highlights !== null, 10000)
        }
        function openSaved(id) {
            view.articleId = 0
            open(id)
            tryVerify(() => view.highlights !== null, 10000)
        }
        function test_highlightSecondOccurrenceAcrossMarkup() {
            const id = savedWith(repeated)
            try {
                openSaved(id)
                compare(view.highlights.length, 0)
                selectParagraph(3)
                view.highlightSelection(false)
                tryVerify(() => view.highlights !== null && view.highlights.length === 1, 5000)
                const h = view.highlights[0]
                verify(h.placed === true)
                compare(h.quote, "The same sentence repeats here.")
                compare(markedText(h.id), "The same sentence repeats here.")
                compare(markedParagraphs(h.id), [3])                       // the second occurrence, not the first
                verify(appJs("getSelection().isCollapsed"))                 // the selection is done with
                compare(App.setHighlightNote(h.id, "The second one", ""), "")
                tryVerify(() => marks().length > 0 && marks().every(m => m.note))

                // Typography and Bionic Reading re-render the same text: the same place, exactly.
                placedAfter(() => { App.settings.readingFontSize = 21 })
                compare(markedParagraphs(h.id), [3])
                compare(markedText(h.id), "The same sentence repeats here.")
                placedAfter(() => { App.settings.readingLineHeight = 190; App.settings.readingMeasure = -1 })
                compare(markedParagraphs(h.id), [3])
                placedAfter(() => { App.settings.bionic = true })
                verify(appJs("document.querySelectorAll('b.rb').length > 0"))
                compare(markedParagraphs(h.id), [3])
                compare(markedText(h.id), "The same sentence repeats here.")
                placedAfter(() => { App.settings.bionic = false })
                compare(markedParagraphs(h.id), [3])

                // Reopened from the stored copy (no network involved): still the second one.
                openSaved(id)
                compare(markedParagraphs(h.id), [3])
                compare(view.highlights[0].note, "The second one")

                // Re-extracted with a new first paragraph: it follows the second occurrence, and the
                // new place is stored.
                const before = App.highlights(id)[0].start
                verify(TestSeed.setSavedContent(id, "<p>A brand new lead paragraph.</p>" + repeated))
                openSaved(id)
                verify(view.highlights[0].placed === true)
                compare(markedParagraphs(h.id), [4])
                compare(markedText(h.id), "The same sentence repeats here.")
                compare(App.highlights(id)[0].start, before + "A brand new lead paragraph. ".length)

                // Re-extracted so that the two occurrences can no longer be told apart: listed as not
                // found, unmarked, its note kept.
                const same = "<p>Same context.</p><p>The same sentence repeats here.</p><p>Same context.</p>"
                verify(TestSeed.setSavedContent(id, same + "<p>The same sentence repeats here.</p><p>Same context.</p>"))
                toastSpy.clear()
                openSaved(id)
                compare(view.highlights.length, 1)
                verify(view.highlights[0].placed === false)
                compare(view.highlights[0].note, "The second one")
                compare(marks().length, 0)
                compare(App.highlights(id).length, 1)
                // Said once, not again on every restyle.
                tryVerify(() => toastSpy.count === 1)
                verify(toastSpy.signalArguments[0][0].indexOf("1 highlight is not in this version") === 0)
                verify(toastSpy.signalArguments[0][0].includes(KeyMap.label("Shift+H")))
                placedAfter(() => { App.settings.readingFontSize = 19 })
                compare(toastSpy.count, 1)

                // The original text back: placed on the second occurrence again.
                verify(TestSeed.setSavedContent(id, repeated))
                openSaved(id)
                verify(view.highlights[0].placed === true)
                compare(markedParagraphs(h.id), [3])
            } finally {
                App.settings.bionic = false
                view.articleId = 0
                TestSeed.clearReadLater()
            }
        }
        function test_highlightRefusals() {
            const feedArticle = fixture("Feed story", "<p>Feed words to select.</p>", "https://example.test/feed")
            const id = savedWith(repeated)
            try {
                // A feed article: highlights are for saved copies.
                open(feedArticle)
                toastSpy.clear()
                view.highlightSelection(false)
                compare(toastSpy.count, 1)
                verify(toastSpy.signalArguments[0][0].indexOf("Read Later") >= 0)
                verify(!findChild(view, "highlightButton").visible)
                openSaved(id)
                verify(findChild(view, "highlightButton").visible)
                // Nothing selected: H says how; the toolbar button opens the list instead.
                toastSpy.clear()
                highlightsSpy.clear()
                appJs("getSelection().removeAllRanges()")
                view.highlightSelection(false)
                tryVerify(() => toastSpy.count === 1)
                view.highlightSelection(true)
                tryVerify(() => highlightsSpy.count === 1)
                compare(highlightsSpy.signalArguments[0][0], 0)
                // An overlapping selection opens the highlight it touches instead of adding another.
                selectParagraph(1)
                view.highlightSelection(false)
                tryVerify(() => view.highlights !== null && view.highlights.length === 1, 5000)
                const first = view.highlights[0].id
                compare(markedParagraphs(first), [1])
                verify(appJs("(function(){const r=document.createRange();const p=document.querySelectorAll('.rill-body p');"
                             + "r.setStart(p[1].lastChild,1);r.setEnd(p[2].firstChild,4);const s=getSelection();s.removeAllRanges();s.addRange(r);return true})()"))
                highlightsSpy.clear()
                view.highlightSelection(false)
                tryVerify(() => highlightsSpy.count === 1)
                compare(String(highlightsSpy.signalArguments[0][0]), String(first))
                compare(App.highlights(id).length, 1)
                // The controller refuses an overlap on its own too.
                const text = appJs(App.highlightScript() + ";window.rillHighlights.text().text")
                const at = text.indexOf("The same sentence")
                verify(App.addHighlight(id, text, at + 4, at + 12).error.indexOf("overlaps") >= 0)
                verify(App.addHighlight(feedArticle, text, 0, 5).error.indexOf("Read Later") >= 0)
                verify(App.addHighlight(id, text, 3, 3).error !== "")
            } finally {
                view.articleId = 0
                TestSeed.clearReadLater()
            }
        }
        function test_highlightRefreshKeepsCaretOnSurvivingMark() {
            const id = savedWith(repeated)
            try {
                openSaved(id)
                const text = appJs(view.highlightCall("text().text"))
                const first = App.addHighlight(id, text, 0, 5)
                const at = text.lastIndexOf("The same")
                const second = App.addHighlight(id, text, at, at + 8)
                compare(first.error, "")
                compare(second.error, "")
                tryVerify(() => view.highlights.length === 2)
                // Force the placement to run *after* the reader has put the caret in the other mark.
                verify(appJs("(() => {const mark=document.querySelectorAll('mark[data-rill-hl]')[1];"
                             + "getSelection().collapse(mark.firstChild, 1); return true})()"))
                compare(appJs(view.highlightCall("selection()")).marks, [String(second.id)])
                compare(App.removeHighlight(first.id, ""), "")
                tryVerify(() => view.highlights.length === 1 && view.highlights[0].id === second.id)
                compare(marks().length, 1)
                compare(appJs(view.highlightCall("selection()")).marks, [String(second.id)])
                compare(App.setHighlightNote(second.id, "Still here", ""), "")
                tryVerify(() => view.highlights[0].note === "Still here")
                verify(marks()[0].note)
                highlightsSpy.clear()
                view.highlightSelection(false)
                tryCompare(highlightsSpy, "count", 1)
                compare(String(highlightsSpy.signalArguments[0][0]), String(second.id))
            } finally {
                view.articleId = 0
                TestSeed.clearReadLater()
            }
        }
        function test_highlightsDialog() {
            const id = savedWith(repeated)
            try {
                openSaved(id)
                const text = appJs(App.highlightScript() + ";window.rillHighlights.text().text")
                const intro = App.addHighlight(id, text, 0, "Intro paragraph".length)
                const second = App.addHighlight(id, text, text.lastIndexOf("The same"), text.lastIndexOf("The same") + 8)
                verify(intro.error === "" && second.error === "")
                tryVerify(() => view.highlights !== null && view.highlights.length === 2, 5000)
                compare(App.setHighlightNote(second.id, "Note on the second", ""), "")
                // A highlight the current text cannot hold any more: from an older version.
                verify(TestSeed.setSavedContent(id, repeated.replace("Intro paragraph text here.", "Different opening text.")))
                openSaved(id)
                tryVerify(() => view.highlights.length === 2 && view.highlights.some(h => h.placed === false))

                highlightsDlg.begin(view, 0)
                verify(highlightsDlg.open)
                const rows = findChild(highlightsDlg, "highlightRow")
                compare(highlightsDlg.ordered.length, 2)
                verify(highlightsDlg.ordered[0].placed === true)            // placed first, then not found
                compare(String(highlightsDlg.ordered[0].id), String(second.id))
                verify(highlightsDlg.ordered[1].placed === false)
                compare(highlightsDlg.ordered[1].quote, "Intro paragraph")
                // Enter jumps to the placed one.
                keyClick(Qt.Key_Return)
                compare(jumpSpy.count, 1)
                compare(String(jumpSpy.signalArguments[0][0]), String(second.id))
                verify(!highlightsDlg.open)
                tryVerify(() => appJs("document.querySelector('mark.rill-hl-focus') !== null"))

                // Edit the not-found one's note, then remove it; it cannot be jumped to.
                highlightsDlg.begin(view, 0)
                keyClick(Qt.Key_Down)
                compare(highlightsDlg.current, 1)
                keyClick(Qt.Key_Return)
                verify(highlightsDlg.open)
                verify(findChild(highlightsDlg, "highlightError").text !== "")
                keyClick(Qt.Key_E)
                verify(highlightsDlg.editingId !== null)
                keyClick(Qt.Key_A, Qt.ControlModifier)
                keyClick(Qt.Key_O); keyClick(Qt.Key_K)
                keyClick(Qt.Key_Return)
                compare(App.highlights(id).find(h => String(h.id) === String(intro.id)).note, "ok")
                verify(highlightsDlg.editingId === null)
                keyClick(Qt.Key_Delete)                                    // a note: asks once more
                compare(App.highlights(id).length, 2)
                keyClick(Qt.Key_Delete)
                compare(App.highlights(id).length, 1)
                tryVerify(() => highlightsDlg.ordered.length === 1)
                highlightsDlg.close()

                // H with the caret on a highlight opens it, at its note.
                highlightsSpy.clear()
                verify(appJs("(function(){const m=document.querySelector('mark[data-rill-hl]');const r=document.createRange();"
                             + "r.setStart(m.firstChild,1);r.collapse(true);const s=getSelection();s.removeAllRanges();s.addRange(r);return true})()"))
                view.highlightSelection(false)
                tryVerify(() => highlightsSpy.count === 1)
                highlightsDlg.begin(view, highlightsSpy.signalArguments[0][0])
                verify(highlightsDlg.editingId !== null)
                compare(findChild(highlightsDlg, "highlightNoteInput").text, "Note on the second")
                highlightsDlg.close()
            } finally {
                highlightsDlg.close()
                view.articleId = 0
                TestSeed.clearReadLater()
            }
        }
        // A long list: the note being edited is scrolled into view, the first time too.
        function test_highlightsDialogShowsTheNoteBeingEdited() {
            let html = ""
            for (let i = 0; i < 30; ++i) html += "<p>Passage number " + i + " with words.</p>"
            const id = savedWith(html)
            try {
                openSaved(id)
                const text = appJs(App.highlightScript() + ";window.rillHighlights.text().text")
                for (let i = 0; i < 30; ++i) {
                    const quote = "Passage number " + i + " with words."
                    compare(App.addHighlight(id, text, text.indexOf(quote), text.indexOf(quote) + quote.length).error, "")
                }
                tryVerify(() => view.highlights !== null && view.highlights.length === 30, 5000)
                highlightsDlg.begin(view, 0)
                for (let i = 0; i < 29; ++i) keyClick(Qt.Key_Down)
                compare(highlightsDlg.current, 29)
                keyClick(Qt.Key_E)
                const input = findChild(highlightsDlg, "highlightNoteInput")
                verify(input.inputFocused)
                wait(100)                                                  // the dialog's deferred reveal has run
                const y = input.mapToItem(root, 0, 0).y
                verify(y >= 0 && y + input.height <= root.height, "note field at " + y)
            } finally {
                highlightsDlg.close()
                view.articleId = 0
                TestSeed.clearReadLater()
            }
        }
        // A frame named like the script's object, whose properties cannot be read, does not stop it.
        function test_highlightsSurviveANamedFrame() {
            const id = savedWith("<iframe name=\"rillHighlights\" src=\"data:text/html,x\"></iframe><p>Words to keep here.</p>")
            try {
                openSaved(id)
                selectParagraph(0)
                view.highlightSelection(false)
                tryVerify(() => view.highlights !== null && view.highlights.length === 1, 5000)
                compare(markedText(view.highlights[0].id), "Words to keep here.")
            } finally {
                view.articleId = 0
                TestSeed.clearReadLater()
            }
        }
        // Article markup cannot switch highlights off: an element named like the script's object, or
        // a stray closing tag that ends the article's wrapper early.
        function test_highlightsSurviveHostileMarkup() {
            const id = savedWith("<div id=\"rillHighlights\">Named block.</div><p>Words one here.</p></div><p>After the stray close tag.</p>")
            try {
                openSaved(id)
                verify(appJs("(function(){const p=document.querySelectorAll('p')[1];if(p.closest('.rill-body'))return false;"
                             + "const r=document.createRange();r.selectNodeContents(p);getSelection().removeAllRanges();getSelection().addRange(r);return true})()"))
                view.highlightSelection(false)
                tryVerify(() => view.highlights !== null && view.highlights.length === 1, 5000)
                compare(view.highlights[0].quote, "After the stray close tag.")
                compare(markedText(view.highlights[0].id), "After the stray close tag.")
            } finally {
                view.articleId = 0
                TestSeed.clearReadLater()
            }
        }
        // Another window, or sync, changes a note while it is being edited or removed here.
        function test_highlightsDialogKeepsNoteChangedMeanwhile() {
            const id = savedWith("<p>First passage words.</p>")
            try {
                openSaved(id)
                const text = appJs(App.highlightScript() + ";window.rillHighlights.text().text")
                const added = App.addHighlight(id, text, 0, 5)
                compare(added.error, "")
                compare(App.setHighlightNote(added.id, "Shown", ""), "")
                tryVerify(() => view.highlights !== null && view.highlights.length === 1, 5000)
                const note = () => App.highlights(id)[0].note
                const error = findChild(highlightsDlg, "highlightError")
                const input = findChild(highlightsDlg, "highlightNoteInput")
                highlightsDlg.begin(view, added.id)
                verify(highlightsDlg.editingId !== null)
                input.text = "Mine"
                compare(App.setHighlightNote(added.id, "From elsewhere", "Shown"), "")
                highlightsDlg.saveNote()
                compare(note(), "From elsewhere")                            // not written over unseen
                compare(input.text, "Mine")                                  // and nothing typed is lost
                verify(highlightsDlg.editingId !== null)
                verify(error.text.indexOf("Save again") > 0)
                compare(highlightsDlg.currentRow.note, "From elsewhere")
                highlightsDlg.saveNote()                                     // now seen: replaces it
                compare(note(), "Mine")
                compare(highlightsDlg.editingId, null)
                highlightsDlg.remove()                                       // asks first
                compare(App.setHighlightNote(added.id, "Later", "Mine"), "")
                highlightsDlg.remove()
                compare(App.highlights(id).length, 1)
                verify(error.text.indexOf("changed meanwhile") > 0)
                highlightsDlg.remove()                                       // asks again
                compare(App.highlights(id).length, 1)
                highlightsDlg.remove()
                compare(App.highlights(id).length, 0)
                // Asking to remove one highlight does not change what the note being edited is compared with.
                const one = App.addHighlight(id, text, 0, 5), two = App.addHighlight(id, text, 6, 13)
                compare(App.setHighlightNote(one.id, "Note one", ""), "")
                compare(App.setHighlightNote(two.id, "Note two", ""), "")
                highlightsDlg.begin(view, one.id)
                tryCompare(highlightsDlg, "editingId", one.id)
                highlightsDlg.pick(highlightsDlg.ordered.findIndex(r => String(r.id) === String(two.id)))
                highlightsDlg.remove()
                input.text = "Note one, longer"
                highlightsDlg.saveNote()
                compare(error.text.indexOf("changed meanwhile"), -1)
                compare(App.highlights(id).find(r => String(r.id) === String(one.id)).note, "Note one, longer")
            } finally {
                highlightsDlg.close()
                view.articleId = 0
                TestSeed.clearReadLater()
            }
        }
        function test_highlightsDialogKeys() {
            const id = savedWith("<p>First passage words.</p><p>Second passage words.</p><p>Third passage words.</p>")
            try {
                openSaved(id)
                // The native repeat events go to the application's focus window.
                readers.activate(root.Window.window)
                const text = appJs(App.highlightScript() + ";window.rillHighlights.text().text")
                for (const quote of ["First passage", "Second passage", "Third passage"]) {
                    const added = App.addHighlight(id, text, text.indexOf(quote), text.indexOf(quote) + quote.length)
                    compare(added.error, "")
                    compare(App.setHighlightNote(added.id, "Note on " + quote, ""), "")
                }
                tryVerify(() => view.highlights !== null && view.highlights.length === 3, 5000)
                highlightsDlg.begin(view, 0)
                const keys = findChild(highlightsDlg, "highlightKeys")
                verify(keys.activeFocus)
                // A held Delete neither confirms a removal nor goes on to the next highlights.
                keyClick(Qt.Key_Delete)
                compare(App.highlights(id).length, 3)
                for (let i = 0; i < 6; ++i) verify(TestSeed.repeatKey(Qt.Key_Delete))
                compare(App.highlights(id).length, 3)
                keyClick(Qt.Key_Delete)
                compare(App.highlights(id).length, 2)
                tryCompare(highlightsDlg.ordered, "length", 2)
                compare(highlightsDlg.currentRow.quote, "Second passage")   // the pick moved on to the next one
                // The pick follows its highlight when the rows are placed in another order.
                tryVerify(() => view.highlights.length === 2)              // placed again after the removal
                keyClick(Qt.Key_Down)
                compare(highlightsDlg.currentRow.quote, "Third passage")
                view.highlights = view.highlights.slice().reverse()
                compare(highlightsDlg.currentRow.quote, "Third passage")
                compare(highlightsDlg.current, 0)
                // Tab leaves the list keys and comes back to them.
                keyClick(Qt.Key_Tab)
                verify(!keys.activeFocus)
                for (let i = 0; i < 12 && !keys.activeFocus; ++i) keyClick(Qt.Key_Tab)
                verify(keys.activeFocus)
                keyClick(Qt.Key_Down)                                       // in the new order, Second follows Third
                compare(highlightsDlg.currentRow.quote, "Second passage")
                // A held E opens the note once it comes up, without typing into it.
                keyPress(Qt.Key_E)
                for (let i = 0; i < 4; ++i) verify(TestSeed.repeatKey(Qt.Key_E))
                verify(highlightsDlg.editingId === null)
                keyRelease(Qt.Key_E)
                verify(highlightsDlg.editingId !== null)
                compare(findChild(highlightsDlg, "highlightNoteInput").text, "Note on Second passage")
                keyClick(Qt.Key_Tab)
                for (let i = 0; i < 12 && !keys.activeFocus; ++i) keyClick(Qt.Key_Tab)
                verify(keys.activeFocus)
                // An E typed into the note and still down when Enter saves it does not reopen the note.
                keyClick(Qt.Key_E)
                verify(highlightsDlg.editingId !== null)
                keyPress(Qt.Key_X)
                keyRelease(Qt.Key_X)
                keyPress(Qt.Key_E)
                keyClick(Qt.Key_Return)
                verify(highlightsDlg.editingId === null)
                verify(keys.activeFocus)
                keyRelease(Qt.Key_E)
                verify(highlightsDlg.editingId === null)
                compare(App.highlights(id).find(h => h.quote === highlightsDlg.currentRow.quote).note, "Note on Second passagexe")
                // An arrow that cannot move still takes back a removal waiting for its second Delete.
                tryVerify(() => view.highlights.some(h => h.note === "Note on Second passagexe"))   // placed again
                keyClick(Qt.Key_Down)
                compare(highlightsDlg.current, highlightsDlg.ordered.length - 1)
                keyClick(Qt.Key_Delete)
                keyClick(Qt.Key_Down)
                keyClick(Qt.Key_Delete)
                compare(App.highlights(id).length, 2)
                keyClick(Qt.Key_Up)
                // The mouse confirms a removal with a second click too.
                const remove = findChild(highlightsDlg, "removeHighlight")
                remove.clicked()
                compare(App.highlights(id).length, 2)
                remove.clicked()
                compare(App.highlights(id).length, 1)
            } finally {
                highlightsDlg.close()
                view.articleId = 0
                TestSeed.clearReadLater()
            }
        }
        function test_blockedImagesHavePlaceholders() {
            App.settings.remoteImages = false
            open(fixture("Placeholder", images("placeholder"), TestSeed.servePage("Story")))
            verify(appJs("document.images[0].getBoundingClientRect().width > 30"))
            verify(appJs("document.images[1].getBoundingClientRect().width > 30"))
            verify(appJs("getComputedStyle(document.images[1], '::after').content.includes('Image')"))
        }
        function test_blockedDocumentDoesNotPreconnect() {
            App.settings.remoteImages = false
            const hint = '<LINK href="' + TestSeed.hintUrl() + '" rel="preconnect">'
            open(fixture("Hint", hint + images("hint"), TestSeed.servePage("Story")))
            wait(250)
            verify(!TestSeed.hintConnected())
            expectLoad(() => mouseClick(findChild(view, "loadImagesOnce")))
            wait(250)
            verify(!TestSeed.hintConnected())
            expectLoad(() => { App.settings.remoteImages = true })
            tryVerify(() => TestSeed.hintConnected())
        }
        function test_remoteImagesBlockedUntilRequested() {
            App.settings.remoteImages = false
            const url = TestSeed.servePage(images("website"))
            const id = fixture("Images", images("feed"), url)
            verify(TestSeed.cacheReader(id, url, images("reader")))
            const start = TestSeed.imageRequests().length
            open(id)
            compare(TestSeed.imageRequests().slice(start), [])
            compare(appJs("document.images[0].alt"), "Mountain lake")
            expectLoad(() => view.render())
            compare(TestSeed.imageRequests().slice(start), [])
            const once = findChild(view, "loadImagesOnce")
            verify(once.visible)
            expectLoad(() => mouseClick(once))
            verify(!once.visible)
            verify(!App.settings.remoteImages)
            compare(appJs("document.images[0].naturalWidth"), 1)
            const paths = prefix => ["background", "choice", "plain", "redirect", "redirect-target"].map(p => "/images/" + prefix + "/" + p)
            compare(TestSeed.imageRequests().slice(start).sort(), paths("feed"))
            const afterFeed = TestSeed.imageRequests().length
            expectLoad(() => view.toggleReader())
            verify(view.readerView)
            compare(TestSeed.imageRequests().slice(afterFeed), [])
            once.forceActiveFocus()
            expectLoad(() => keyClick(Qt.Key_Return))
            compare(TestSeed.imageRequests().slice(afterFeed).sort(), paths("reader"))
            const afterReader = TestSeed.imageRequests().length
            open(fixture("Other", images("other"), TestSeed.servePage("Other")))
            open(id)
            compare(TestSeed.imageRequests().slice(afterReader), [])
            verify(once.visible)
            verify(view.openBrowser())
            tryVerify(() => TestSeed.imageRequests().length >= afterReader + 5)
            compare(TestSeed.imageRequests().slice(afterReader).sort(), paths("website"))
        }

        // A saved page shows the stored copies of its images without a network, and only while
        // remote images load automatically. No other article can load a copy.
        function test_savedPageImagesShowOffline() {
            App.settings.remoteImages = true
            const page = TestSeed.servePage("Saved story")
            const image = page.replace(/\/page\d+$/, "/images/saved/plain")
            const id = TestSeed.savePage(page, '<p>Saved text</p><img alt="Lake" src="/images/saved/plain">')
            verify(id > 0)
            try {
                App.settings.offlineImages = true                       // fills the cache
                tryVerify(() => TestSeed.offlineDownloads() === 0, 5000)
                const local = TestSeed.offlineImageUrl(image)
                verify(local.startsWith("rill-image:/"), local)
                TestSeed.setImagesOffline(true)
                const start = TestSeed.imageRequests().length
                open(id)
                verify(appJs("document.body.innerText.includes('Saved text')"))
                compare(appJs("document.images[0].src"), local)
                compare(appJs("document.images[0].naturalWidth"), 1)
                compare(TestSeed.imageRequests().slice(start), [])

                // A feed article naming the copy gets nothing.
                open(fixture("Probe", '<p>Feed text</p><img alt="Probe" src="' + local + '">', TestSeed.servePage("Feed")))
                compare(appJs("document.images[0].naturalWidth"), 0)

                // With remote images off the copy is not shown either, and nothing is requested.
                open(id)
                expectLoad(() => { App.settings.remoteImages = false })
                compare(appJs("document.images[0].getAttribute('src')"), "/images/saved/plain")
                compare(appJs("document.images[0].naturalWidth"), 0)
                compare(TestSeed.imageRequests().slice(start), [])

                // Clearing shows the image's own address again, and the text stays.
                expectLoad(() => { App.settings.remoteImages = true })
                compare(appJs("document.images[0].src"), local)
                expectLoad(() => App.offlineImages.clear())
                compare(appJs("document.images[0].getAttribute('src')"), "/images/saved/plain")
                verify(appJs("document.body.innerText.includes('Saved text')"))
                compare(App.offlineImages.imageCount, 0)
            } finally {
                TestSeed.setImagesOffline(false)
                App.settings.offlineImages = false
                TestSeed.removeArticle(id)
            }
        }
        // Online, Clear stays cleared for the page that is open: the re-render does not fetch its
        // images again, and neither does a restyle. Opening it again does.
        function test_clearHoldsForTheOpenPage() {
            App.settings.remoteImages = true
            const page = TestSeed.servePage("Clear story")
            const id = TestSeed.savePage(page, '<p>Clear text</p><img alt="Lake" src="/images/clear/plain">')
            try {
                App.settings.offlineImages = true
                tryVerify(() => TestSeed.offlineDownloads() === 0 && App.offlineImages.imageCount === 1, 5000)
                open(id)
                expectLoad(() => App.offlineImages.clear())
                expectLoad(() => { App.settings.readingFontSize = 19 })
                expectLoad(() => view.toggleReader())                    // the same page in Reader View
                verify(view.readerView)
                wait(200)
                compare(TestSeed.offlineDownloads(), 0)
                compare(App.offlineImages.imageCount, 0)
                compare(appJs("document.images[0].naturalWidth"), 1)     // straight from the site
                view.articleId = 0
                open(id)
                tryVerify(() => TestSeed.offlineDownloads() === 0 && App.offlineImages.imageCount === 1, 5000)
            } finally {
                App.settings.offlineImages = false
                TestSeed.removeArticle(id)
            }
        }
        // A frame inside a saved page cannot load the page's copies, so it cannot tell which
        // images the reader saved. The page itself can.
        function test_framesCannotLoadCopies() {
            App.settings.remoteImages = true
            const page = TestSeed.servePage("Framed story")
            const image = page.replace(/\/page\d+$/, "/images/framed/plain")
            const id = TestSeed.savePage(page, '<p>Framed text</p><img alt="Lake" src="/images/framed/plain">')
            let framing = 0, other = 0
            try {
                App.settings.offlineImages = true
                tryVerify(() => TestSeed.offlineDownloads() === 0 && App.offlineImages.imageCount === 1, 5000)
                const local = TestSeed.offlineImageUrl(image)
                verify(local.startsWith("rill-image:/"))
                // Another saved page's image, whose copy the framing page does not show.
                other = TestSeed.savePage(TestSeed.servePage("Other story"), '<img alt="Other" src="/images/framed/other">')
                TestSeed.cacheSavedPage(other)
                tryVerify(() => TestSeed.offlineDownloads() === 0 && App.offlineImages.imageCount === 2, 5000)
                const otherLocal = TestSeed.offlineImageUrl(page.replace(/\/page\d+$/, "/images/framed/other"))
                verify(otherLocal.startsWith("rill-image:/"))
                // A frame from another site asks for the page's own copy, one from the same site
                // for the other page's copy, which the page names in a comment. Neither gets it.
                const frame = TestSeed.servePage('<img alt="Probe" src="' + local + '">').replace("127.0.0.1", "localhost")
                const sameSite = TestSeed.servePage('<img alt="Probe" src="' + otherLocal + '">')
                framing = TestSeed.savePage(TestSeed.servePage("Framing story"),
                                            '<p>Framing text</p><img alt="Lake" src="' + image + '"><iframe src="' + frame + '"></iframe>'
                                            + '<iframe src="' + sameSite + '"></iframe><!-- ' + otherLocal + ' -->'
                                            + '<picture><!-- <img src="' + page.replace(/\/page\d+$/, "/images/framed/other") + '"> --></picture>')
                tryVerify(() => TestSeed.offlineDownloads() === 0, 5000)
                const served = TestSeed.offlineServed()
                open(framing)
                compare(appJs("document.images[0].src"), local)
                compare(appJs("document.images[0].naturalWidth"), 1)
                compare(TestSeed.offlineServed(), served + 1)
            } finally {
                App.settings.offlineImages = false
                TestSeed.removeArticle(id)
                if (framing) TestSeed.removeArticle(framing)
                if (other) TestSeed.removeArticle(other)
            }
        }

        function test_loadOnceUsesDisplayedReaderAfterRefresh() {
            App.settings.remoteImages = false
            const url = TestSeed.servePage("Old")
            const id = fixture("Refreshed", "Feed", url)
            verify(TestSeed.cacheReader(id, url, '<img alt="Lake" src="/images/original">'))
            open(id)
            expectLoad(() => view.toggleReader())
            const once = findChild(view, "loadImagesOnce")
            const start = TestSeed.imageRequests().length
            mousePress(once)
            const replacement = TestSeed.servePage("New")
            compare(fixture("Refreshed", '<img src="/images/replacement">', replacement), id)
            view.reload()
            verify(!App.hasReaderHtml(id))
            expectLoad(() => mouseRelease(once))
            compare(TestSeed.imageRequests().slice(start), ["/images/original"])
            compare(appJs("document.URL"), url)
            compare(appJs("document.images[0].alt"), "Lake")
            view.browserLoads = false
            expectLoad(() => verify(view.openBrowser()))
            view.closeBrowser()
            verify(view.readerView)
            compare(appJs("document.URL"), url)
            compare(appJs("document.images[0].alt"), "Lake")
            expectLoad(() => view.toggleReader())
            verify(!view.readerView)
            compare(appJs("document.URL"), replacement)
            compare(TestSeed.imageRequests().slice(start), ["/images/original"])
        }
        function test_loadOnceWaitsForExtraction() {
            App.settings.remoteImages = false
            const story = "<article><p>" + "A long paragraph with enough words for extraction. ".repeat(10)
                        + '</p><img alt="Lake" src="/images/extracted"></article>'
            open(fixture("Extraction", images("feed"), TestSeed.servePage(story)))
            const once = findChild(view, "loadImagesOnce")
            const start = TestSeed.imageRequests().length
            expectLoad(() => {
                view.toggleReader()
                verify(view.readerLoading)
                verify(!once.enabled)
                once.clicked()
            })
            tryVerify(() => view.readerView && once.enabled)
            compare(TestSeed.imageRequests().slice(start), [])
            expectLoad(() => mouseClick(once))
            compare(TestSeed.imageRequests().slice(start), ["/images/extracted"])

            open(fixture("Failed extraction", '<img src="/images/fallback">', TestSeed.servePage("Too short")))
            view.toggleReader()
            verify(!once.enabled)
            tryVerify(() => !view.readerLoading && once.enabled)
            verify(!view.readerView)
            expectLoad(() => mouseClick(once))
            compare(TestSeed.imageRequests().slice(start), ["/images/extracted", "/images/fallback"])
        }
        function test_removedArticleCannotReloadImages_data() {
            return [{tag: "visible", filter: 0}, {tag: "filtered out", filter: 2}]
        }
        function test_removedArticleCannotReloadImages(data) {
            App.settings.remoteImages = false
            const start = TestSeed.imageRequests().length
            const url = TestSeed.servePage("Story")
            const id = fixture("Removed", images("removed"), url)
            verify(TestSeed.cacheReader(id, url, images("removed-reader")))
            open(id)
            try {
                App.viewMode = data.filter
                const once = findChild(view, "loadImagesOnce")
                verify(once.visible)
                // A pending snapshot must not restore the deleted Reader document.
                if (data.filter) view.toggleReader()
                expectLoad(() => {
                    verify(App.removeFeed(fixtureFeed, App.removalCounts(fixtureFeed)))
                    verify(!once.visible)
                    App.settings.remoteImages = true
                })
                fixtureFeed = 0
                verify(!App.articleDetails(id).id)
                compare(appJs("document.images.length"), 0)
                compare(TestSeed.imageRequests().slice(start), [])
                App.settings.remoteImages = false
                verify(!once.visible)
            } finally {
                App.viewMode = 0
            }
        }
        function test_loadOnceCannotInterruptReaderTransition() {
            App.settings.remoteImages = false
            const url = TestSeed.servePage("Story")
            const id = fixture("Transition", images("feed"), url)
            verify(TestSeed.cacheReader(id, url, images("reader")))
            open(id)
            const once = findChild(view, "loadImagesOnce")
            once.forceActiveFocus()
            const start = TestSeed.imageRequests().length
            expectLoad(() => {
                view.toggleReader()
                keyClick(Qt.Key_Return)
            })
            compare(TestSeed.imageRequests().slice(start), [])
            verify(view.readerView)
            compare(appJs("document.images[0].getAttribute('src')"), "/images/reader/plain")
            expectLoad(() => mouseClick(once))
            compare(TestSeed.imageRequests().length, start + 5)
        }
        function test_imagePressCannotGrantNextArticle() {
            App.settings.remoteImages = false
            const start = TestSeed.imageRequests().length
            open(fixture("First", images("first"), TestSeed.servePage("First")))
            const once = findChild(view, "loadImagesOnce")
            mousePress(once)
            open(fixture("Second", images("second"), TestSeed.servePage("Second")))
            mouseRelease(once)
            verify(once.visible)
            compare(TestSeed.imageRequests().slice(start), [])
        }
        // A Reader extraction still running when the reader leaves and returns keeps the
        // article protected until it succeeds or fails, as on the first visit.
        function test_returnDuringExtractionStaysProtected_data() {
            return [{tag: "success", ok: true}, {tag: "failure", ok: false}]
        }
        function test_returnDuringExtractionStaysProtected(data) {
            App.settings.remoteImages = false
            const url = TestSeed.servePage("Held").replace(/\/page\d+$/, "/held/" + data.tag)
            const id = fixture("Held " + data.tag, images("held-" + data.tag), url)
            const other = fixture("Elsewhere", "<p>Other</p>", TestSeed.servePage("Other"))
            open(id)
            const once = findChild(view, "loadImagesOnce")
            view.toggleReader()
            verify(view.readerLoading && !once.enabled)
            compare(TestSeed.heldReaders(), 1)
            open(other)
            verify(!view.readerLoading && once.enabled)
            open(id)
            verify(view.readerLoading)
            verify(!once.enabled)
            const start = TestSeed.imageRequests().length
            mouseClick(once)
            once.clicked()
            verify(!view.imagesOnce)
            compare(TestSeed.imageRequests().slice(start), [])
            if (data.ok) {
                expectLoad(() => verify(TestSeed.releaseReader(true, '<img alt="Lake" src="/images/held-reader">')))
                verify(view.readerView)
            } else {
                verify(TestSeed.releaseReader(false, ""))
                tryVerify(() => !view.readerLoading)
                verify(!view.readerView)
                compare(toastSpy.count, 1)
            }
            verify(!view.readerLoading && !view.imagesOnce && once.visible && once.enabled)
            compare(TestSeed.imageRequests().slice(start), [])
            expectLoad(() => mouseClick(once))
            const loaded = TestSeed.imageRequests().slice(start).sort()
            if (data.ok) compare(loaded, ["/images/held-reader"])
            else compare(loaded.length, 5)
        }

        // Theme, font, size, line spacing, column width and Bionic only restyle the copy the reader granted.
        function test_presentationKeepsGrant() {
            App.settings.remoteImages = false
            const bionic = App.settings.bionic
            const id = fixture("Restyled", images("restyled"), TestSeed.servePage("Restyled"))
            const other = fixture("Next", images("next"), TestSeed.servePage("Next"))
            open(id)
            const once = findChild(view, "loadImagesOnce")
            const start = TestSeed.imageRequests().length
            expectLoad(() => mouseClick(once))
            compare(TestSeed.imageRequests().length, start + 5)
            try {
                const changes = [() => view.toggleBionic(), () => { App.settings.readingFontSize = 19 },
                                 () => { App.settings.readingLineHeight = 180 }, () => { App.settings.readingMeasure = 60 },
                                 () => verify(TestSeed.setTheme(false, 12))]
                for (const change of changes) {
                    const before = TestSeed.imageRequests().length
                    expectLoad(change)
                    verify(view.imagesOnce && !once.visible)
                    compare(appJs("document.images[0].naturalWidth"), 1)
                    compare(TestSeed.imageRequests().length, before + 5)
                }
                // A restyle still waiting for its snapshot must not carry the grant to the next article.
                const before = TestSeed.imageRequests().length
                App.settings.bionic = !App.settings.bionic
                view.rerender()
                verify(view.transitioning)
                open(other)
                wait(100)
                verify(!view.imagesOnce && once.visible)
                compare(TestSeed.imageRequests().slice(before), [])
                open(id)
                verify(!view.imagesOnce && once.visible)
                compare(TestSeed.imageRequests().slice(before), [])
                // A restyle after returning keeps the new grant; the image setting itself revokes it.
                expectLoad(() => mouseClick(once))
                expectLoad(() => verify(TestSeed.setTheme(true, 12)))
                verify(view.imagesOnce)
                App.settings.remoteImages = true
                App.settings.remoteImages = false
                verify(!view.imagesOnce && once.visible)
            } finally {
                App.settings.bionic = bionic
                TestSeed.setTheme(true, 12)
            }
        }

        function test_emptyAndFailureMessageContrast() {
            const dark = Theme.dark
            try {
                const palette = 'background = "#fffcf0"\nforeground = "#100f0f"\ndark_foreground = "#878580"\n'
                verify(TestSeed.writeTempFile("colors.toml", palette).length > 0)
                verify(TestSeed.setTheme(false, 20))
                verify(findChild(view, "viewStop").visible)
                const bg = Style.luminance(view.color)
                for (const name of ["articlePrompt", "viewStopTitle", "viewStopCount", "articleRemoved", "rendererStopped", "pageStopped"]) {
                    const fg = Style.luminance(findChild(view, name).color)
                    const ratio = (Math.max(bg, fg) + 0.05) / (Math.min(bg, fg) + 0.05)
                    verify(ratio >= 4.5, name + " contrast " + ratio)
                }
            } finally {
                TestSeed.clearDesktopLibrary(0, dark)
            }
        }

        // An empty page is not worth a web view: on a Mac it can show black while the window grows.
        function test_webViewNeedsAnArticle() {
            view.articleId = 0
            verify(!web().visible && findChild(view, "viewStop").visible)
            const id = fixture("Shown", "<p>Text</p>", "https://fixture.example/shown")
            open(id)
            verify(web().visible)
            compare(appJs("document.body.textContent.includes('Text')"), true)
            view.articleId = 0
            verify(!web().visible)
            // Resized while hidden, it lays the next article out for the new size.
            const width = root.width
            try {
                root.width = width - 150
                open(id)
                verify(web().visible)
                tryVerify(() => viewportMatches(appJs("visualViewport.width"), web().width))
                verify(App.removeFeed(fixtureFeed, App.removalCounts(fixtureFeed)))
                fixtureFeed = 0
                verify(view.articleRemoved && !web().visible)
            } finally { root.width = width }
        }

        // The window can grow before Chromium draws again, as in the zoom animation on a Mac. A picture of the
        // window does not wait for it either. The new part has to look like the pane, without black or stretched text.
        function test_grownWebViewShowsThePane_data() {
            return [{ tag: "just opened", scroll: false }, { tag: "scrolled later", scroll: true }]
        }
        function test_grownWebViewShowsThePane(data) {
            if (Qt.platform.os !== "osx") skip("Only AppKit resizes a window without Chromium drawing")
            Style.reduceMotion = true
            try {
                view.anchors.bottomMargin = 300                // the window itself follows root a little later
                // A site of its own gets a new renderer, and with it unused memory to draw in.
                open(fixture("Grown", "<p>" + "Wide words in many lines. ".repeat(400) + "</p>", "https://" + data.tag.replace(" ", "-") + ".example/"))
                tryVerify(() => view.column !== null && Math.abs(appJs("innerHeight") - web().height) <= 1)
                wait(300)
                if (data.scroll) {
                    wait(1200)                                 // from then on Chromium's buffer is as large as the view
                    for (let i = 0; i < 6; ++i) { appJs("scrollBy(0, 7)"); wait(60) }
                }
                const drawn = web().height
                view.anchors.bottomMargin = 0
                const left = Math.max(0, webX()), right = Math.min(view.width, webX() + web().width)
                const top = web().mapToItem(view, 0, 0).y + drawn + 2                // the header moves it in a high pane
                const added = view.mapToItem(null, left, top, right - left, view.height - top)
                compare(TestSeed.otherPixels(root.Window.window, added, Theme.background), 0)
                tryVerify(() => TestSeed.otherPixels(root.Window.window, added, Theme.background) > 0)   // Chromium's own text
            } finally { view.anchors.bottomMargin = 0 }
        }

        // Deletion while open says so, drops the content and leaves no action behind.
        function test_removedArticleState() {
            App.settings.remoteImages = false
            const start = TestSeed.imageRequests().length
            const url = TestSeed.servePage("Story")
            const id = fixture("Gone", images("gone"), url)
            verify(TestSeed.cacheReader(id, url, images("gone-reader")))
            open(id)
            const once = findChild(view, "loadImagesOnce")
            const removed = findChild(view, "articleRemoved")
            const toolbar = findChild(view, "articleToolbar")
            verify(removed && toolbar)
            try {
                // Filtered out of the list but still stored: not removed.
                App.viewMode = 2
                view.reload()
                verify(view.info.id === id)
                verify(!removed.visible && toolbar.visible && once.visible)
            } finally {
                App.viewMode = 0
            }
            expectLoad(() => view.toggleReader())
            expectLoad(() => verify(App.removeFeed(fixtureFeed, App.removalCounts(fixtureFeed))))
            fixtureFeed = 0
            compare(view.articleId, id)
            verify(removed.visible)
            verify(!toolbar.visible && !once.visible)
            verify(!view.readerView && !view.readerLoading && view.displayedContent === null)
            compare(String(snapshot().source), "")
            compare(appJs("document.body.innerText"), "")
            view.toggleReader(); view.toggleStar(); view.toggleRead(); once.clicked()
            verify(!view.readerLoading && !view.imagesOnce && !view.openBrowser())
            compare(toastSpy.count, 0)
            App.settings.remoteImages = true
            App.settings.remoteImages = false
            verify(removed.visible && !once.visible)
            compare(TestSeed.imageRequests().slice(start), [])
            open(fixture("After", images("after"), TestSeed.servePage("After")))
            verify(!removed.visible && toolbar.visible && once.visible)
            expectLoad(() => mouseClick(once))
            compare(TestSeed.imageRequests().slice(start).length, 5)
        }

        // The tokenizer may disagree with Chromium. Remaining link markup must still connect nowhere.
        function test_parserMismatchCannotPreconnect_data() {
            return [{tag: "abrupt comment", body: hint => '<!--><LINK rel="preconnect" href="' + hint + '">'},
                    {tag: "srcdoc", body: hint => '<iframe srcdoc="&lt;link rel=preconnect href=' + hint + '&gt;"></iframe>'}]
        }
        function test_parserMismatchCannotPreconnect(data) {
            App.settings.remoteImages = false
            let hint = TestSeed.hintUrl()
            const url = TestSeed.servePage("Story")
            open(fixture("Mismatch", data.body(hint) + images("mismatch"), url))
            wait(300)
            verify(!TestSeed.hintConnected())
            expectLoad(() => mouseClick(findChild(view, "loadImagesOnce")))
            wait(300)
            verify(!TestSeed.hintConnected())
            // Positive control: the same markup does connect when remote content is allowed.
            hint = TestSeed.hintUrl()
            App.settings.remoteImages = true
            open(fixture("Mismatch allowed", data.body(hint), url))
            tryVerify(() => TestSeed.hintConnected(), 5000)
        }
        function test_literalLinkTextSurvives_data() {
            return [{tag: "blocked", once: false, bionic: false}, {tag: "once", once: true, bionic: false},
                    {tag: "blocked bionic", once: false, bionic: true}, {tag: "once bionic", once: true, bionic: true}]
        }
        function test_literalLinkTextSurvives(data) {
            App.settings.remoteImages = false
            const bionic = App.settings.bionic
            App.settings.bionic = data.bionic
            try {
                const body = '<img alt="Use <link rel=preconnect> here" src="/images/literal">'
                           + '<textarea>raw <LINK href=x> text</textarea>'
                           + '<p id="t" title="See <link/> and srcdoc=" style="color: rgb(1, 2, 3)">Styled srcdoc paragraph</p>'
                           + '<title>Doc <link> title</title>'
                open(fixture("Literal", body, TestSeed.servePage("Story")))
                if (data.once) expectLoad(() => mouseClick(findChild(view, "loadImagesOnce")))
                compare(appJs("document.images[0].alt"), "Use <link rel=preconnect> here")
                compare(appJs("document.querySelector('textarea').value"), "raw <LINK href=x> text")
                compare(appJs("document.getElementById('t').title"), "See <link/> and srcdoc=")
                compare(appJs("document.getElementById('t').textContent"), "Styled srcdoc paragraph")
                compare(appJs("getComputedStyle(document.getElementById('t')).color"), "rgb(1, 2, 3)")
                compare(appJs("document.querySelector('title').textContent"), "Doc <link> title")
                compare(appJs("document.querySelectorAll('link, [srcdoc]').length"), 0)
                compare(appJs("document.querySelectorAll('b.rb').length > 0"), data.bionic)
            } finally {
                App.settings.bionic = bionic
            }
        }
        function test_youtubePlayer() {
            view.browserLoads = false
            const link = "https://www.youtube.com/watch?v=aaaaaaaaaaa"
            const id = fixture("Video", '<p>Description</p><a href="/about">About</a>', link)
            const requests = TestSeed.playerRequests()
            open(id)
            compare(appJs("document.querySelector('.rill-body').firstElementChild.src"), "https://www.youtube-nocookie.com/embed/aaaaaaaaaaa")
            tryVerify(() => TestSeed.playerRequests() > requests, 5000)
            // YouTube refuses to play in a page of its own site. Links still belong to it.
            compare(appJs("document.URL"), "https://org.rill.rill/")
            compare(appJs("document.links[0].href"), "https://www.youtube.com/about")
            // The document stays behind the web page. Its player must be gone at once, not when a new one answers.
            appJs("(() => { window.playing = document.querySelector('iframe').contentWindow })()")
            compare(appJs("playing.closed"), false)
            verify(view.openBrowser())
            tryVerify(() => appJs("playing.closed") === true, 5000)
            view.closeBrowser()
            compare(appJs("document.querySelectorAll('iframe').length"), 1)
            compare(appJs("document.querySelector('.rill-body').firstElementChild.src"), "https://www.youtube-nocookie.com/embed/aaaaaaaaaaa")

            const story = fixture("Story", '<p>Text</p>', "https://example.test/story")
            open(story)
            compare(appJs("document.URL"), "https://example.test/story")
            compare(appJs("document.querySelectorAll('iframe').length"), 0)

            // So does a pane left without an article, as when another feed is chosen: its view is only hidden.
            open(id)
            compare(appJs("document.querySelectorAll('iframe').length"), 1)
            expectLoad(() => { view.articleId = 0 })
            verify(!web().visible)
            compare(appJs("document.querySelectorAll('iframe').length"), 0)
        }
        // A feed's own frame could show the same video again, or start it by itself, however it leads there.
        function test_youtubePlayerIsTheOnlyFrame_data() {
            const player = "https://www.youtube-nocookie.com/embed/"
            return [{ tag: "autoplay", html: '<iframe src="' + player + 'a_aaaaaaaaa?autoplay=1"></iframe>' },
                    { tag: "entity", html: '<iframe src="' + player + 'a&UnderBar;aaaaaaaaa?fs=0"></iframe>' },
                    { tag: "nested", html: '<iframe srcdoc="<iframe src=\'' + player + 'a_aaaaaaaaa?fs=0\'></iframe>"></iframe>' },
                    { tag: "other page", html: '<iframe src="http://127.0.0.1:9/redirects"></iframe>' },
                    { tag: "drawing", html: '<svg><foreignObject><iframe src="http://127.0.0.1:9/"></iframe></foreignObject></svg>' },
                    { tag: "unclosed", html: '<div><IFRAME src="http://127.0.0.1:9/">' },
                    { tag: "put together", html: '<<iframe></iframe>iframe src="' + player + 'a_aaaaaaaaa?autoplay=1">' },
                    { tag: "put together from a link", html: '<<link>iframe src="' + player + 'a_aaaaaaaaa?autoplay=1"></iframe>' },
                    { tag: "hidden in a script", html: '<script><!--<script></scr' + 'ipt><textarea></scr' + 'ipt><iframe src="' + player + 'a_aaaaaaaaa?autoplay=1"></iframe>' },
                    { tag: "frameset", html: '<frameset><frame src="' + player + 'a_aaaaaaaaa?autoplay=1"></frameset>' },
                    { tag: "object", html: '<object data="' + player + 'a_aaaaaaaaa"></object><embed src="' + player + 'a_aaaaaaaaa">' }]
        }
        function test_youtubePlayerIsTheOnlyFrame(data) {
            view.browserLoads = false
            const alone = () => {
                compare(appJs("window.length"), 1)
                compare(appJs("document.querySelector('iframe').src"), "https://www.youtube-nocookie.com/embed/a_aaaaaaaaa")
                verify(appJs("document.querySelector('.rill-body').innerText").includes("Before"))
            }
            App.settings.remoteImages = false
            open(fixture("Video", "<p>Before</p>" + data.html, "https://youtu.be/a_aaaaaaaaa"))
            expectLoad(() => mouseClick(findChild(view, "loadImagesOnce")))
            alone()
            expectLoad(() => { App.settings.remoteImages = true })
            alone()
        }
        // Playing on is only possible in the same document: a new one, or a moved frame, starts the player again.
        function test_youtubePlayerSurvivesRestyle_data() {
            return [{ tag: "images on", images: true }, { tag: "allowed once", images: false }]
        }
        function test_youtubePlayerSurvivesRestyle(data) {
            const settled = () => tryVerify(() => view.renderedKey === view.renderKey && !view.settling && view.shownDocument === String(view.renderGeneration), 5000)
            const css = (selector, name) => appJs("getComputedStyle(document.querySelector('" + selector + "'))." + name)
            App.settings.remoteImages = data.images
            root.macReader = true                                   // its column has a width of its own in the document
            try {
                verify(TestSeed.setTheme(true, 12))
                open(fixture("Video", "<p>" + "Some text to read. ".repeat(40) + "</p>" + "<p>More text to read here.</p>".repeat(60), "https://youtu.be/aaaaaaaaaaa"))
                if (!data.images) { expectLoad(() => mouseClick(findChild(view, "loadImagesOnce"))); settled() }
                appJs("(() => { window.playing = document.querySelector('iframe').contentWindow; document.querySelectorAll('p')[20].scrollIntoView() })()")
                const plays = () => appJs("window.playing !== undefined && !playing.closed && playing === document.querySelector('iframe').contentWindow")
                const top = () => appJs("document.querySelectorAll('p')[20].getBoundingClientRect().top")
                verify(plays())
                const dark = css("html", "backgroundColor"), size = css("p", "fontSize"), requests = TestSeed.playerRequests()
                verify(TestSeed.setTheme(false, 12))
                settled()
                verify(plays())
                verify(css("html", "backgroundColor") !== dark)
                compare(css("html", "colorScheme"), "light")
                verify(Math.abs(top()) < 3, top())

                App.settings.readingFontSize += 4
                settled()
                verify(css("p", "fontSize") !== size)
                verify(Math.abs(top()) < 3, top())
                App.settings.readingMeasure = 60
                settled()
                verify(css("body", "maxWidth") !== "none")
                App.settings.readingMeasure = -1                    // as wide as the pane again
                settled()
                compare(css("body", "maxWidth"), "none")
                verify(plays())
                compare(TestSeed.playerRequests(), requests)
                compare(view.imagesOnce, !data.images)

                // Another text needs another document, and so does another article.
                App.settings.bionic = !App.settings.bionic
                settled()
                verify(!plays())
                compare(appJs("document.querySelectorAll('b.rb').length > 0"), App.settings.bionic)
            } finally {
                App.settings.bionic = false
                view.articleId = 0
                TestSeed.setTheme(true, 12)
            }
        }
        // A saved video's image gets its stored copy at some point, which must not start the player again.
        function test_youtubePlayerSurvivesNewImageCopy() {
            const image = TestSeed.servePage("Image").replace(/\/page\d+$/, "/images/video/plain")
            App.settings.offlineImages = true
            const id = TestSeed.savePage("https://youtu.be/ccccccccccc", '<p>Saved text</p><img alt="Lake" src="' + image + '">')
            try {
                open(id)
                compare(appJs("document.images[0].src"), image)
                appJs("(() => { window.playing = document.querySelector('iframe').contentWindow })()")
                tryVerify(() => TestSeed.offlineDownloads() === 0 && TestSeed.offlineImageUrl(image) !== "", 5000)
                verify(TestSeed.setTheme(false, 12))
                tryVerify(() => view.renderedKey === view.renderKey && !view.settling)
                compare(appJs("window.playing !== undefined && playing === document.querySelector('iframe').contentWindow"), true)
                compare(appJs("document.images[0].naturalWidth"), 1)
                expectLoad(() => { App.settings.offlineImages = false })
            } finally {
                App.settings.offlineImages = false
                view.articleId = 0
                TestSeed.setTheme(true, 12)
                TestSeed.removeArticle(id)
            }
        }
        // Whatever the feed's styles do, the full screen shows the player.
        function test_feedCannotHideFullScreenPlayer_data() {
            const css = "iframe:fullscreen { opacity: 0 !important } iframe::backdrop { background: none !important } p { color: rgb(1, 2, 3) }"
            return [{ tag: "style", html: "<style>" + css + "</style><p>Text</p>" },
                    { tag: "late", html: "<style title='a'>p { color: rgb(1, 2, 3) }</style><style title='b'>p { color: red }</style>"
                        + "<link title='a' rel='alternate stylesheet' href='HUNG'><style title='a'>@import url(HUNG); " + css + "</style><p>Text</p>" },
                    { tag: "drawing", html: "<svg><style>" + css + "</style></svg><p>Text</p>" },
                    { tag: "body", html: "<html style='background: red' hidden><body style='visibility: hidden; content-visibility: hidden'><style>" + css
                        + "html, body { display: block !important; content-visibility: visible !important } iframe, p { visibility: visible }</style><p>Text</p></body></html>" },
                    { tag: "shadow", html: "<template SHADOWROOTMODE='open'><style>::slotted(:fullscreen) { opacity: 0 !important }</style><slot></slot></template><p>About shadowrootmode</p>", shadow: true }]
        }
        function test_feedCannotHideFullScreenPlayer(data) {
            view.playerOrigin = ""
            // Styles from elsewhere could come too late to be switched off. The load would wait for these if it asked for them.
            open(fixture("Video", data.html.replace(/HUNG/g, () => TestSeed.hungUrl()), "https://youtu.be/aaaaaaaaaaa"))
            const color = () => appJs("getComputedStyle(document.querySelector('.rill-body p')).color"), before = color()
            compare(before === "rgb(1, 2, 3)", !data.shadow)
            mouseClick(web(), 5, web().height - 5)
            tryVerify(() => appJs("navigator.userActivation.isActive"))
            appJs("document.querySelector('iframe').requestFullscreen(); 1")
            tryVerify(() => view.fullScreen && appJs("document.fullscreenElement !== null"))
            compare(appJs("getComputedStyle(document.querySelector('iframe')).opacity"), "1")
            verify(appJs("document.querySelector('iframe').checkVisibility({opacityProperty: true, visibilityProperty: true})"))
            compare(appJs("[document.documentElement, document.body].flatMap(e => e.getAttributeNames()).join()"), "")
            compare(appJs("getComputedStyle(document.querySelector('iframe'), '::backdrop').backgroundColor"), "rgb(0, 0, 0)")
            view.leaveFullScreen()
            tryVerify(() => color() === before)
            if (data.shadow) compare(appJs("document.querySelector('.rill-body p').textContent"), "About shadowrootmode")
        }
        function test_youtubePlayerFullScreen() {
            view.browserLoads = false
            view.playerOrigin = ""             // the article's own page asks here, as no player answers
            const id = fixture("Video", "<p>Some text.</p>".repeat(80), "https://youtu.be/aaaaaaaaaaa")
            const enter = () => {
                mouseClick(web(), 5, web().height - 5)              // Chromium wants a press first
                tryVerify(() => appJs("navigator.userActivation.isActive"))
                appJs("document.querySelector('iframe').requestFullscreen(); 1")
                tryVerify(() => view.fullScreen)
                tryVerify(() => web().width === root.width && web().height === root.height && web().mapToItem(root, 0, 0).y === 0)
                tryVerify(() => appJs("document.fullscreenElement === document.querySelector('iframe') && Math.abs(innerHeight - " + root.height + ") <= 1"))
                verify(web().activeFocus)
            }
            const left = () => {
                tryVerify(() => !view.fullScreen)
                tryVerify(() => appJs("document.fullscreenElement === null"))
                verify(web().height < root.height)
                verify(web().mapToItem(root, 0, 0).y > 0)
            }
            open(id)
            appJs("(() => { window.playing = document.querySelector('iframe').contentWindow; scrollTo(0, 100) })()")
            enter()
            verify(TestSeed.setTheme(false, 12))                     // the video plays on in full screen too
            tryVerify(() => !view.settling && view.renderedKey === view.renderKey)
            verify(view.fullScreen)
            verify(TestSeed.setTheme(true, 12))
            tryVerify(() => !view.settling && view.renderedKey === view.renderKey)
            view.leaveFullScreen()
            left()
            compare(appJs("playing === document.querySelector('iframe').contentWindow"), true)
            tryVerify(() => Math.abs(appJs("scrollY") - 100) <= 1)   // Chromium goes to the top for full screen
            enter()
            appJs("document.exitFullscreen(); 1")                   // the player's own button
            left()
            // Put away before the page has filled the screen.
            const hasty = () => { if (view.fullScreen) Qt.callLater(view.leaveFullScreen) }
            view.fullScreenChanged.connect(hasty)
            mouseClick(web(), 5, web().height - 5)
            tryVerify(() => appJs("navigator.userActivation.isActive"))
            appJs("document.querySelector('iframe').requestFullscreen(); 1")
            wait(300)
            view.fullScreenChanged.disconnect(hasty)
            left()
            tryVerify(() => Math.abs(appJs("scrollY") - 100) <= 1)
            // Put away while a new theme settles.
            enter()
            const settling = () => { if (view.shownDocument === "") view.leaveFullScreen() }
            view.settlingChanged.connect(settling)
            verify(TestSeed.setTheme(false, 12))
            left()
            view.settlingChanged.disconnect(settling)
            verify(TestSeed.setTheme(true, 12))
            tryVerify(() => !view.settling && view.renderedKey === view.renderKey)
            tryVerify(() => Math.abs(appJs("scrollY") - 100) <= 1)
            compare(appJs("playing === document.querySelector('iframe').contentWindow"), true)

            // Neither the feed's own video nor a pane that something covers fills the screen.
            const refused = () => {
                mouseClick(web(), 5, web().height - 5)
                tryVerify(() => appJs("navigator.userActivation.isActive"))
                appJs("document.querySelector('iframe').requestFullscreen(); 1")
                wait(300)
                verify(!view.fullScreen)
                tryVerify(() => appJs("document.fullscreenElement === null"))
                tryVerify(() => !view.settling && Math.abs(appJs("scrollY") - 100) <= 1)
            }
            const changes = []
            const note = () => changes.push(view.fullScreen)
            view.fullScreenChanged.connect(note)
            view.fullScreenAllowed = false
            refused()
            view.fullScreenAllowed = true
            view.playerOrigin = "https://www.youtube-nocookie.com"
            refused()
            compare(changes, [])
            view.fullScreenChanged.disconnect(note)
            view.playerOrigin = ""
            enter()
            verify(view.openBrowser())
            view.closeBrowser()
            left()
            enter()
            open(fixture("Story", "<p>Text</p>", "https://example.test/story"))
            left()
            // Only the player has something to show there.
            compare(appJs("document.fullscreenEnabled"), false)
        }
        function test_youtubePlayerWaitsForPermission() {
            App.settings.remoteImages = false
            view.browserLoads = false
            const requests = TestSeed.playerRequests()
            open(fixture("Video", '<p>Description</p>', "https://youtu.be/aaaaaaaaaaa"))
            compare(appJs("document.querySelectorAll('iframe').length"), 0)
            // The profile refuses the player too, whatever the document says.
            expectLoad(() => web().loadHtml('<iframe src="https://www.youtube-nocookie.com/embed/aaaaaaaaaaa"></iframe>', "https://org.rill.rill/"))
            wait(300)
            compare(TestSeed.playerRequests(), requests)

            open(0)
            open(fixture("Other video", '<p>Description</p>', "https://youtu.be/bbbbbbbbbbb"))
            const once = findChild(view, "loadImagesOnce")
            compare(once.glyph, "Load video and images once")
            expectLoad(() => mouseClick(once))
            tryVerify(() => TestSeed.playerRequests() > requests, 5000)
            compare(appJs("document.querySelectorAll('iframe').length"), 1)
            // The permission ends with the visit.
            expectLoad(() => verify(view.openBrowser()))
            view.closeBrowser()
            compare(appJs("document.querySelectorAll('iframe').length"), 0)
        }
        function test_profileBlocksEvenWithoutDocumentPolicy() {
            const url = TestSeed.servePage("Article")
            const id = fixture("Policy", images("initial"), url)
            open(id)
            expectLoad(() => { App.settings.remoteImages = false })
            const start = TestSeed.imageRequests().length
            // Exercise the guard independently of the generated document's CSP.
            expectLoad(() => web().loadHtml(images("raw"), url))
            compare(TestSeed.imageRequests().slice(start), [])
            expectLoad(() => { App.settings.remoteImages = true })
            compare(TestSeed.imageRequests().length, start + 5)
            compare(appJs("document.images[0].naturalWidth"), 1)
        }
        function test_remoteImageControls_data() {
            return [ {tag: "dark small", dark: true, size: 12}, {tag: "light large", dark: false, size: 20},
                     {tag: "light small", dark: false, size: 12}, {tag: "dark large", dark: true, size: 20} ]
        }
        function test_remoteImageControls(data) {
            Style.reduceMotion = true
            try {
                root.width = 480
                verify(TestSeed.setTheme(data.dark, data.size))
                App.settings.remoteImages = false
                open(fixture("Layout", images("layout"), TestSeed.servePage("Original")))
                const once = findChild(view, "loadImagesOnce")
                const label = find(once, o => o.text === "Load images once")
                verify(label.width <= once.width && label.height <= once.height)
                once.forceActiveFocus()
                expectLoad(() => keyClick(Qt.Key_Return))
                verify(view.activeFocus)
                const start = TestSeed.imageRequests().length
                view.browserLoads = false
                expectLoad(() => verify(view.openBrowser()))
                view.closeBrowser()
                verify(once.visible)
                compare(TestSeed.imageRequests().slice(start), [])
            } finally {
                view.articleId = 0
                root.width = 900
                TestSeed.setTheme(true, 12)
            }
        }

        // M3: every new-window request used to be copied; only a middle click (background tab) copies.
        function test_newWindowRequestsOpenOrCopy() {
            TestSeed.takeCopies()
            open(fixture("Links", '<a id="b" target="_blank" href="https://example.test/blank">blank</a> <a id="p" href="https://example.test/plain">plain</a>', "https://example.test/links"))
            web().settings.javascriptCanOpenWindows = true      // scripted clicks carry no user gesture
            appJs("document.getElementById('b').click(); 1")
            tryVerify(() => TestSeed.openedUrls().indexOf("https://example.test/blank") >= 0, 3000)
            compare(toastSpy.count, 0)
            TestSeed.clearOpenedUrls()
            const modifier = Qt.platform.os === "osx" ? "metaKey" : "ctrlKey"
            appJs("document.getElementById('p').dispatchEvent(new MouseEvent('click', {" + modifier + ": true, bubbles: true, cancelable: true})); 1")
            tryCompare(toastSpy, "count", 1, 3000)
            compare(toastSpy.signalArguments[0][0], "Link copied")
            compare(TestSeed.takeCopies(), ["https://example.test/plain"])
            compare(TestSeed.openedUrls(), [])
            appJs("document.getElementById('p').click(); 1")    // a plain link click opens in the browser
            tryVerify(() => TestSeed.openedUrls().indexOf("https://example.test/plain") >= 0, 3000)
        }
        // L10: feed HTML runs no script (the document's CSP), though JavaScript stays on for embeds (spec §10).
        function test_pageScriptsDoNotRun() {
            open(fixture("Scripts", '<script>document.title = "ran"</script><img src="x" onerror="document.title = \'ran\'"><p>body</p>', "https://example.test/scripts"))
            verify(web().settings.javascriptEnabled)
            verify(!web().settings.localContentCanAccessFileUrls)
            wait(200)
            verify(appJs("document.title") !== "ran")
        }
        function test_spacePagesWithoutPageScript() {
            Style.reduceMotion = true
            open(fixture("Long", "<p>line</p>".repeat(400), "https://example.test/long"))
            view.pageDown()
            tryVerify(() => appJs("document.scrollingElement.scrollTop") > 0, 3000)
            compare(endSpy.count, 0)
            appJs("scrollTo(0, document.scrollingElement.scrollHeight); 1")
            view.pageDown()
            tryCompare(endSpy, "count", 1, 3000)
            view.pageUp()
            tryVerify(() => appJs("document.scrollingElement.scrollTop + innerHeight < document.scrollingElement.scrollHeight - 2"), 3000)
        }
        // Down/Up in the article pane: a line-sized step, like a browser's arrow keys, and nothing
        // at the end (no reachedEnd, unlike Space).
        function test_scrollLinesStepsALine() {
            Style.reduceMotion = true
            open(fixture("Lines", "<p>line</p>".repeat(400), "https://example.test/lines"))
            const page = appJs("innerHeight")
            view.scrollLines(1)
            tryVerify(() => appJs("document.scrollingElement.scrollTop") > 0, 3000)
            const one = appJs("document.scrollingElement.scrollTop")
            compare(one, view.lineStep)
            verify(one < page / 4)
            view.scrollLines(2)
            tryVerify(() => appJs("document.scrollingElement.scrollTop") === 3 * view.lineStep, 3000)
            view.scrollLines(-1)
            tryVerify(() => appJs("document.scrollingElement.scrollTop") === 2 * view.lineStep, 3000)
            appJs("scrollTo(0, document.scrollingElement.scrollHeight); 1")
            view.scrollLines(1); wait(200)
            compare(endSpy.count, 0)
        }
        // L10: the document only gets the article's origin for http(s) article links.
        function test_baseUrlOnlyForWebArticles() {
            open(fixture("Web", "<p>web</p>", "https://example.test/web"))
            compare(appJs("document.URL"), "https://example.test/web")
            cleanup()
            open(fixture("Local", "<p>local</p>", "file:///etc/hostname"))
            verify(!String(appJs("document.URL")).startsWith("file:"))
        }
        // App L14: header title/feed/author render as plain text (an <img> in a title fetched it).
        function test_headerIsPlainText() {
            open(fixture('<img src="http://example.test/t.png">Title', "<p>x</p>", "https://example.test/t"))
            const title = find(view, o => o.text === '<img src="http://example.test/t.png">Title')
            verify(title); compare(title.textFormat, Text.PlainText)
            const meta = find(view, o => typeof o.text === "string" && o.text.indexOf("Fixture") === 0)
            verify(meta); compare(meta.textFormat, Text.PlainText)
        }
        function find(it, pred) {
            if (pred(it)) return it
            for (let i = 0; i < it.children.length; ++i) { const r = find(it.children[i], pred); if (r) return r }
            return null
        }
        // L5: a document over Chromium's ~2 MB data: URL cap failed silently.
        function test_tooLargeArticleShowsAMessage() {
            const valid = fixture("Working", paragraphs(), "https://example.test/ok")
            open(valid)
            tryVerify(() => view.column && view.shownDocument === String(view.renderGeneration))
            open(fixture("Huge", "<p>" + "x".repeat(2200000) + "</p>", "https://example.test/huge"))
            tryVerify(() => view.loadFailed, 5000)
            verify(!web().visible)    // Chromium still holds the previous story underneath
            tryVerify(() => appJs("document.body.childElementCount") === 0)       // emptied, so nothing in it plays on
            verify(!view.scrollTarget())
            verify(find(view, o => o.visible && typeof o.text === "string" && o.text.includes("too large to display")))
            open(valid)
            tryVerify(() => web().visible && view.column && view.shownDocument === String(view.renderGeneration))
            verify(!view.loadFailed)
            compare(topParagraph(), "p0")
        }
        function test_failedLoadCannotSettleNextArticle_data() {
            return [{tag: "different URLs", url: "https://example.test/next"},
                    {tag: "shared URL", url: "https://example.test/huge"}]
        }
        function test_failedLoadCannotSettleNextArticle(data) {
            Style.reduceMotion = true
            const huge = fixture("Huge", "<p>" + "x".repeat(2200000) + "</p>", "https://example.test/huge")
            const next = fixture("Next article", paragraphs(), data.url)
            verify(huge !== next)
            view.articleId = huge
            view.articleId = next
            const doc = String(view.renderGeneration)
            tryVerify(() => !web().loading && !view.loadFailed && !view.settling && view.shownDocument === doc)
            compare(appJs("String(window.rillSettled)"), doc)
            const title = findChild(view, "articleHeadline")
            const left = appJs("document.querySelector('.rill-body').getBoundingClientRect().left")
            verify(Math.abs(title.mapToItem(view, 0, 0).x - left) <= 1)
            appJs("document.getElementById('p70').scrollIntoView(); scrollBy(0, 30); 1")
            compare(topParagraph(), "p70")
            App.settings.readingStyle = "classic"
            tryVerify(() => view.shownDocument !== doc && view.shownDocument === String(view.renderGeneration) && !view.settling)
            compare(view.articleId, next)
            compare(topParagraph(), "p70")
        }
        // L8 + L7: reading settings re-render the open article (unrelated settings do not), and the
        // cross-fade snapshot stays fully opaque until the new document is shown, then fades out.
        function test_readingSettingsRerender() {
            open(App.articles.articleIdAt(0))
            wait(300)
            statuses = []
            App.settings.listWidth = 300
            wait(300)
            compare(statuses, [])
            settleOpacities = []
            App.settings.readingFontSize = 21
            tryVerify(() => statuses.indexOf(WebEngineView.LoadSucceededStatus) >= 0, 5000)
            tryCompare(snapshot(), "opacity", 0, 2000)
            compare(settleOpacities, [1])
            compare(statuses.filter(s => s === WebEngineView.LoadStartedStatus).length, 1)
        }

        // RILL-51: line spacing, column width, font size and Bionic restyle the article in place.
        // The paragraph at the top of the viewport stays there, with and without the cross-fade.
        function paragraphs(count = 120) {
            let html = ""
            for (let i = 0; i < count; ++i)
                html += '<p id="p' + i + '">Paragraph ' + i + " " + "reading position words flow across several lines ".repeat(6) + "</p>"
            return html
        }
        function topParagraph() {
            return appJs("(function(){for(const p of document.querySelectorAll('p')){const r=p.getBoundingClientRect();if(r.bottom>1)return p.id}return ''})()")
        }
        Component {
            id: previewDelegate
            ArticleRow { width: 420; index: 0 }
        }
        function test_macStoryThumbnailPolicy() {
            root.macReader = true
            const before = TestSeed.imageRequests().length
            const id = fixture("Cover", '<img src="/images/thumbnail.png">', TestSeed.servePage("Cover"))
            const model = {articleId: id, title: "Cover", feedTitle: "News", isRead: false,
                           isStarred: false, publishedAt: 0, summary: "", highlightedTitle: "", isHidden: false}
            const row = createTemporaryObject(previewDelegate, root, {model})
            row.width = 320
            TestSeed.setThumbnailHost("9.9.9.9")
            try {
                const thumb = findChild(row, "storyThumbnail")
                verify(thumb && !thumb.ready)
                App.settings.remoteImages = false
                App.settings.storyThumbnails = true
                compare(App.storyThumbnail(id), {})
                compare(thumb.source.toString(), "")
                App.settings.remoteImages = true
                tryVerify(() => thumb.ready)
                compare(TestSeed.imageRequests().slice(before), ["/images/thumbnail.png"])
                row.width = 280
                verify(!thumb.ready)
                App.settings.remoteImages = false
                row.width = 420
                compare(thumb.source.toString(), "")
            } finally {
                App.settings.storyThumbnails = false
                root.macReader = false
            }
        }
        // A feed names any image it likes, and the row asks for it by itself. Only a public address gets
        // the request, or the server that the person subscribed to.
        function test_macStoryThumbnailsStayOutOfTheLocalNetwork() {
            root.macReader = true
            App.settings.storyThumbnails = true
            const page = TestSeed.servePage("Cover"), server = page.slice(0, page.lastIndexOf("/"))
            const model = (title, url) => ({articleId: fixture(title, '<img src="' + url + '">', "https://news.example/" + title), title, feedTitle: "News",
                isRead: false, isStarred: false, publishedAt: 0, summary: "", highlightedTitle: "", isHidden: false})
            const image = server + "/images/thumbnail.png"
            try {
                for (const address of ["127.0.0.1", "192.168.1.1", "fd00::1", ""]) {
                    TestSeed.setThumbnailHost(address)
                    const asked = TestSeed.thumbnailLookups(), before = TestSeed.imageRequests().length
                    const row = createTemporaryObject(previewDelegate, root, {model: model("Inside " + address, image)})
                    const thumb = findChild(row, "storyThumbnail")
                    compare(thumb.source.toString(), image)
                    tryVerify(() => TestSeed.thumbnailLookups() === asked + 1)
                    wait(50)
                    compare(TestSeed.imageRequests().length, before)
                    verify(!thumb.ready && !thumb.visible)
                    // The next story in the same row, from a public address.
                    TestSeed.setThumbnailHost("9.9.9.9")
                    row.model = model("Outside " + address, server + "/images/" + asked + "/thumbnail.png")
                    tryVerify(() => thumb.ready)
                    compare(TestSeed.imageRequests().length, before + 1)
                }
                // The row moved on to another story before its address was known: that answer is not for this one.
                const first = model("First", server + "/images/first/thumbnail.png"), second = model("Second", server + "/images/second/thumbnail.png")
                const count = TestSeed.imageRequests().length
                const reused = createTemporaryObject(previewDelegate, root, {model: first})
                TestSeed.setThumbnailHost("192.168.1.1")
                reused.model = second
                wait(50)
                compare(TestSeed.imageRequests().length, count)
                TestSeed.setThumbnailHost("9.9.9.9")
                // A redirect is not followed, wherever it leads.
                const before = TestSeed.imageRequests().length
                const moved = createTemporaryObject(previewDelegate, root, {model: model("Moved", server + "/images/redirect")})
                tryVerify(() => TestSeed.imageRequests().length > before)
                wait(50)
                compare(TestSeed.imageRequests().slice(before), ["/images/redirect"])
                verify(!findChild(moved, "storyThumbnail").ready)
                // A subscription to a server at home keeps that server's images, and no others there.
                TestSeed.removeFeed(fixtureFeed)
                TestSeed.setThumbnailHost("192.168.1.1")
                TestSeed.setFixtureFeedUrl(server + "/feed")
                const asked = TestSeed.thumbnailLookups()
                const own = createTemporaryObject(previewDelegate, root, {model: model("Own", image)})
                tryVerify(() => findChild(own, "storyThumbnail").ready)
                compare(TestSeed.thumbnailLookups(), asked)
                TestSeed.removeFeed(fixtureFeed)
                TestSeed.setFixtureFeedUrl("http://127.0.0.1:1/feed")
                const requests = TestSeed.imageRequests().length
                own.model = model("Neighbour", image)
                tryVerify(() => TestSeed.thumbnailLookups() === asked + 1)
                wait(50)
                compare(TestSeed.imageRequests().length, requests)
                verify(!findChild(own, "storyThumbnail").ready)
            } finally {
                TestSeed.setFixtureFeedUrl("https://fixture.example/feed")
                App.settings.storyThumbnails = false
                root.macReader = false
            }
        }
        function test_macResizeKeepsSingleImageSurface() {
            root.macReader = true
            try {
                Style.reduceMotion = true
                App.settings.readingStyle = "classic"
                App.settings.readingMeasure = 60
                root.width = 1200
                const id = fixture("Mac reader", '<img src="/images/thumbnail.png" width="640" alt="Cover">' + paragraphs(), TestSeed.servePage("Resize"))
                open(id)
                tryVerify(() => view.column && !view.settling && web().width < 900)
                const fixed = web().width
                const generation = view.renderGeneration
                for (const w of [1400, 960, 1180, 1420, 1024]) {
                    root.width = w
                    compare(web().width, fixed)
                    verify(Math.abs(webX() * 2 + fixed - w) <= 1)
                }
                for (const w of [480, 540, 480]) {
                    root.width = w
                    compare(web().width, fixed)
                    tryVerify(() => Math.abs(view.column.width - (w - 48)) <= 2)
                    verify(Math.abs(webX() + view.column.left - 24) <= 2)
                }
                root.width = 1200
                tryCompare(web(), "width", fixed)
                tryVerify(() => view.column.width > 434)
                compare(view.renderGeneration, generation)
                compare(view.articleId, id)
                compare(appJs("document.querySelectorAll('.rill-body img').length"), 1)
                const title = findChild(view, "articleHeadline")
                verify(Math.abs(title.mapToItem(view, 0, 0).x - webX() - view.column.left) < 1)
                compare(title.font.pixelSize, 32)
                compare(appJs("document.images[0].naturalWidth"), 120)
                open(fixture("Next article", "<p>Next story</p>", "https://example.test/next"))
                tryVerify(() => view.column && !view.settling)
                compare(appJs("document.images.length"), 0)
                compare(title.text, "Next article")
            } finally { root.macReader = false }
        }
        function test_headerTracksReadingColumn_data() {
            return [{ tag: "1280", width: 1280 }, { tag: "1440", width: 1440 },
                    { tag: "1280 on macOS", width: 1280, mac: true }, { tag: "480 on macOS", width: 480, mac: true },
                    { tag: "1280 on macOS, animated", width: 1280, mac: true, animated: true }]
        }
        function test_headerTracksReadingColumn(data) {
            Style.reduceMotion = !data.animated
            root.macReader = !!data.mac
            root.width = data.width
            const selectedId = fixture("A river in the high meadows", paragraphs(), "https://example.test/column")
            open(selectedId)
            tryVerify(() => view.shownDocument !== "" && !view.settling)
            verify(view.column !== null)
            const title = findChild(view, "articleHeadline")
            const byline = findChild(view, "articleByline")
            verify(title && byline)
            appJs("document.getElementById('p70').scrollIntoView(); scrollBy(0, 30); 1")
            const savedBlock = topParagraph()
            compare(savedBlock, "p70")
            // Where the headline is on every frame: it goes from one column's place straight to the next one's.
            const place = () => ({x: title.mapToItem(view, 0, 0).x, width: title.width})
            const same = (a, b) => Math.abs(a.x - b.x) <= 1 && Math.abs(a.width - b.width) <= 1
            let frames = [], previous = place()
            const places = {}
            // The old page's picture, while it fades, keeps the size it was taken at.
            let squeezed = 0
            const sample = () => {
                frames.push(place())
                const picture = snapshot(), dpr = picture.Screen.devicePixelRatio
                if (picture.visible && Math.abs(picture.width * dpr - picture.implicitWidth) > 2) ++squeezed
            }
            // How far into the paragraph at the top the reader is.
            const into = () => appJs(view.readingPosition).into
            const savedInto = into()
            const win = root.Window.window
            const settled = () => view.renderedKey === view.renderKey && !view.transitioning && !view.settling && view.shownDocument !== ""
            win.afterAnimating.connect(sample)
            try {
                for (const measure of [0, 60, 72, 84, -1, 60, 0]) {
                    frames = []
                    App.settings.readingMeasure = measure
                    tryVerify(settled)
                    const bounds = appJs("(() => {const r = document.querySelector('.rill-body').getBoundingClientRect();"
                                         + "return {left:r.left,width:r.width,viewport:innerWidth}})()")
                    const scale = web().width / bounds.viewport
                    const bodyLeft = web().mapToItem(view, bounds.left * scale, 0).x
                    for (const label of [title, byline]) {
                        const headerLeft = label.mapToItem(view, 0, 0).x
                        verify(Math.abs(headerLeft - bodyLeft) <= 1, "measure " + measure + ", header " + headerLeft + ", article " + bodyLeft)
                        verify(Math.abs(label.width - bounds.width * scale) <= 1)
                    }
                    compare(view.articleId, selectedId)
                    const firstVisibleBlock = topParagraph()
                    compare(firstVisibleBlock, savedBlock)
                    verify(Math.abs(into() - savedInto) < 0.04, "measure " + measure + ": " + into() + " into the paragraph, was " + savedInto)
                    wait(100)                                    // a late second move would show here
                    places[measure] = place()
                    verify(frames.length > 0 || same(previous, places[measure]))
                    verify(frames.every(f => same(f, previous) || same(f, places[measure])),
                           "measure " + measure + ", from " + JSON.stringify(previous) + " to " + JSON.stringify(places[measure])
                           + " through " + JSON.stringify(frames))
                    previous = places[measure]
                }
                // Several changes in a row: only places of a chosen column, and the last one's in the end.
                frames = []
                for (const measure of [60, -1, 84, 72]) { App.settings.readingMeasure = measure; wait(25) }
                tryVerify(settled)
                wait(100)
                verify(same(place(), places[72]))
                verify(frames.every(f => Object.values(places).some(p => same(f, p))), JSON.stringify(frames))
                compare(topParagraph(), savedBlock)
                verify(Math.abs(into() - savedInto) < 0.04, into() + " into the paragraph, was " + savedInto)
                compare(squeezed, 0)
            } finally {
                win.afterAnimating.disconnect(sample)
            }
        }
        // A pane that happens to be as wide as the new column's web view: only the document's limit changes, not
        // the width. A long article keeps the page busy, so several probes are under way at once.
        // On a Mac a page just opened drops the wheel for a moment, over its text as well.
        function untilThePageScrolls() {
            tryVerify(() => { mouseWheel(view, view.width / 2, view.height - 20, 0, -120); wait(50); return appJs("scrollY") > 0 })
            let last = -1
            tryVerify(() => { const at = appJs("scrollY"), same = at === last; last = at; wait(80); return same })
            appJs("scrollTo(0, 0); 1")
            tryVerify(() => appJs("scrollY") === 0)
        }
        function test_wheelBesideThePageScrollsIt_data() {
            return [{tag: "other systems", mac: false}, {tag: "mac", mac: true}]
        }
        function test_wheelBesideThePageScrollsIt(data) {
            root.width = 1400
            root.macReader = data.mac
            App.settings.readingMeasure = 60
            const code = "<pre>" + "wide ".repeat(200) + "\n".repeat(60) + "</pre>"
            open(fixture("Scroll from the margins", code + "<p>text</p>".repeat(200), "https://example.com/margins"))
            tryVerify(() => !view.settling)
            const headline = findChild(view, "articleHeadline"), title = headline.mapToItem(view, 20, 10)
            const middle = view.height * 0.7
            const places = {title: [title.x, title.y]}
            if (data.mac) {
                tryVerify(() => webX() > 50 && view.width - webX() - web().width > 50, 5000, "margins beside the page")
                places.left = [10, middle]
                places.right = [view.width - 10, middle]
                places.corner = [10, title.y]
            }
            places.text = [view.width / 2, view.height - 20]
            untilThePageScrolls()
            const moved = {}
            for (const place in places) {
                appJs("scrollTo(0, 0); document.querySelector('pre').scrollLeft = 0; 1")
                tryVerify(() => appJs("scrollY") === 0)
                const [x, y] = places[place]
                mouseWheel(view, x, y, 0, -240)
                tryVerify(() => appJs("scrollY") > 0, 2000, place)
                let last = -1
                tryVerify(() => { const at = appJs("scrollY"), still = at === last; last = at; wait(80); return still })
                moved[place] = last
                compare(last, moved.title, place + " scrolls as far")
                mouseWheel(view, x, y, 0, 240)
                tryVerify(() => appJs("scrollY") === 0, 2000, place + " and back")
            }
            // Sideways it must not move a code block that is only level with the pointer.
            if (data.mac) {
                mouseWheel(view, 10, middle, -240, 0)
                wait(300)
                compare(appJs("document.querySelector('pre').scrollLeft"), 0)
            }
        }
        // A trackpad scroll has a beginning, an end and momentum after it, and the pointer may cross the edge of the page meanwhile.
        function test_trackpadScrollCrossesTheEdgeOfThePage_data() {
            return [{tag: "into the page", from: 10, to: 700}, {tag: "out of it", from: 700, to: 10}]
        }
        function test_trackpadScrollCrossesTheEdgeOfThePage(data) {
            root.width = 1400
            root.macReader = true
            App.settings.readingMeasure = 60
            open(fixture("Trackpad", "<p>text</p>".repeat(200), "https://example.com/trackpad"))
            tryVerify(() => !view.settling && webX() > 50)
            untilThePageScrolls()
            const y = view.height * 0.7
            const scroll = (x, dy, phase) => { TestSeed.trackpad(view, x, y, 0, dy, phase); wait(16) }
            const still = () => { let last = -1; tryVerify(() => { const at = appJs("scrollY"), same = at === last; last = at; wait(80); return same }); return last }
            scroll(data.from, 0, Qt.ScrollBegin)
            for (let i = 0; i < 5; ++i) scroll(data.from, -20, Qt.ScrollUpdate)
            const half = still()
            verify(half > 0)
            for (let i = 0; i < 5; ++i) scroll(data.to, -20, Qt.ScrollUpdate)
            scroll(data.to, 0, Qt.ScrollEnd)
            const whole = still()
            verify(whole > half)
            for (let i = 0; i < 3; ++i) scroll(data.to, -20, Qt.ScrollMomentum)
            scroll(data.to, 0, Qt.ScrollEnd)
            verify(still() > whole)
        }
        function test_swipeOverTheTitleGoesBack() {
            view.paneFocused = true                                 // as it is in one column, or the article is put away
            open(fixture("Swipe", "<p>text</p>".repeat(200), "https://example.com/swipe"))
            tryVerify(() => !view.settling)
            const title = findChild(view, "articleHeadline").mapToItem(view, 20, 10)
            popSpy.clear()
            view.stackMode = true
            try {
                TestSeed.trackpad(view, title.x, title.y, 0, 0, Qt.ScrollBegin)
                for (let i = 0; i < 5; ++i) TestSeed.trackpad(view, title.x, title.y, 30, 4, Qt.ScrollUpdate)
                TestSeed.trackpad(view, title.x, title.y, 0, 0, Qt.ScrollEnd)
                compare(popSpy.count, 1)
                // Scrolling down drifts sideways a little. That is no swipe.
                wait(350)
                popSpy.clear()
                untilThePageScrolls()
                TestSeed.trackpad(view, title.x, title.y, 0, 0, Qt.ScrollBegin)
                for (let i = 0; i < 25; ++i) TestSeed.trackpad(view, title.x, title.y, 6, -60, Qt.ScrollUpdate)
                TestSeed.trackpad(view, title.x, title.y, 0, 0, Qt.ScrollEnd)
                tryVerify(() => appJs("scrollY") > 0)
                compare(popSpy.count, 0)
            } finally { view.stackMode = false; view.paneFocused = false }
        }
        function test_macColumnInPaneOfItsWidthKeepsPosition() {
            Style.reduceMotion = true
            root.macReader = true
            root.width = 1280
            App.settings.readingMeasure = 60
            const settled = () => view.renderedKey === view.renderKey && !view.transitioning && !view.settling && view.shownDocument !== ""
            open(fixture("Long story", paragraphs(2500), "https://example.test/long"))
            tryVerify(settled, 15000)
            const width = web().width
            verify(width < 900)
            for (let round = 0; round < 3; ++round) {
                root.width = 1280
                App.settings.readingMeasure = -1
                tryVerify(settled, 15000)
                root.width = width
                tryVerify(() => viewportMatches(appJs("innerWidth"), width))
                appJs("document.getElementById('p70').scrollIntoView(); scrollBy(0, 30); 1")
                wait(200)                                    // the column is measured again before the change
                compare(topParagraph(), "p70")
                App.settings.readingMeasure = 60
                tryVerify(settled, 15000)
                compare(web().width, width)
                compare(topParagraph(), "p70")
            }
        }
        function test_positionWaitsForCurrentViewport_data() {
            return [{tag: "reader", website: false}, {tag: "under Website", website: true}]
        }
        function test_positionWaitsForCurrentViewport(data) {
            Style.reduceMotion = true
            open(fixture("Pending viewport", paragraphs(), "https://example.test/pending"))
            tryVerify(() => view.shownDocument !== "" && !view.settling)
            appJs("document.getElementById('p70').scrollIntoView(); scrollBy(0, 30); 1")
            const position = appJs(view.readingPosition)
            if (data.website) {
                view.browserLoads = false
                verify(view.openBrowser())
                verify(!web().readerVisible)
            }
            const script = view.settleScript(position, Number(view.shownDocument))
            // Chromium can parse the right document before exposing its new viewport.
            // Supply those dimensions to its first two polls in the real renderer.
            appJs("delete window.rillSettled; scrollTo(0, 0); 1")
            compare(appJs("((innerWidth,innerHeight) => " + script + ")(0,0)"), false)
            compare(appJs("((innerWidth) => " + script + ")(400)"), false)
            compare(topParagraph(), "p0")
            if (data.website) view.closeBrowser()
            verify(appJs(script))
            compare(topParagraph(), "p70")
            appJs("document.getElementById('p80').scrollIntoView(); 1")
            verify(appJs(script))
            compare(topParagraph(), "p80")
        }
        function test_positionAtFractionalViewport() {
            Style.reduceMotion = true
            root.width = 480
            const id = savedWith(paragraphs())
            try {
                openSaved(id)
                compare(web().width, 480)
                appJs("document.getElementById('p70').scrollIntoView(); scrollBy(0, 30); 1")
                selectParagraph(70)
                view.highlightSelection(false)
                tryVerify(() => view.highlights.length === 1)
                const mark = view.highlights[0], doc = view.shownDocument
                const script = view.settleScript(appJs(view.readingPosition), Number(doc))
                appJs("delete window.rillSettled; scrollTo(0, 0); 1")
                // Qt 6.9.3 at 125% reported 480 logical pixels and a settled
                // 482 CSS pixel viewport. A previous width must still wait.
                const probe = width => appJs("((innerWidth,innerHeight) => " + script + ")(" + width + ",576)")
                const bounds = width => ({document: doc, viewport: width, left: 24, width: width - 48})
                for (const width of [700, 477, 483]) {
                    verify(!probe(width))
                    verify(!view.viewportReady(bounds(width)))
                }
                compare(topParagraph(), "p0")
                verify(probe(482))
                compare(topParagraph(), "p70")
                view.column = null
                view.updateColumn(id, doc, bounds(482))
                verify(view.column !== null)
                for (const label of ["articleHeadline", "articleByline"]) {
                    const item = findChild(view, label)
                    verify(Math.abs(item.mapToItem(view, 0, 0).x - 24 * 480 / 482) <= 1)
                    verify(Math.abs(item.width - 434 * 480 / 482) <= 1)
                }
                appJs("document.getElementById('p80').scrollIntoView(); scrollBy(0, 30); 1")
                verify(probe(482))
                placedAfter(() => { App.settings.readingStyle = "classic" })
                compare(view.articleId, id)
                compare(topParagraph(), "p80")
                compare(markedText(mark.id), mark.quote)
            } finally {
                view.articleId = 0
                TestSeed.clearReadLater()
            }
        }
        function test_positionAfterSnapshotTimeout_data() {
            return [{tag: "reader", website: false}, {tag: "under Website", website: true},
                    {tag: "different article", website: true, switchStory: true}]
        }
        function test_positionAfterSnapshotTimeout(data) {
            const url = "https://example.test/paused"
            const id = fixture("Waiting", paragraphs(), url)
            const next = data.switchStory ? fixture("Another story", paragraphs(), url) : id
            open(id)
            tryVerify(() => view.column && !view.settling && !web().loading)
            appJs("document.getElementById('p70').scrollIntoView(); scrollBy(0, 30); 1")
            compare(topParagraph(), "p70")
            let pending = null, opacity = 0
            const stall = function() {
                if (!view.settling || pending) return
                pending = view.settling
                opacity = snapshot().opacity
                if (data.website) {
                    view.browserLoads = false
                    view.openBrowser()
                }
                // Expire the existing poll budget with no usable viewport.
                root.width = 0
                pending.ticks = Number.MAX_SAFE_INTEGER
            }
            view.settlingChanged.connect(stall)
            try {
                App.settings.readingStyle = "classic"
                tryVerify(() => !!pending && snapshot().opacity === 0 && view.renderedKey === view.renderKey && !web().loading)
                compare(opacity, 1)
                verify(pending.position)
                compare(view.browserOpen, data.website)
                tryVerify(() => appJs("document.querySelector('head meta[name=rill-document]')?.content") === String(pending.document))
                compare(view.shownDocument, "")
                verify(!appJs("window.rillSettled"))
                if (data.switchStory) view.articleId = next
                root.width = 1280
                view.closeBrowser()
                tryVerify(() => !view.settling && view.shownDocument === String(view.renderGeneration) && view.column && view.column.left > 250)
                compare(view.articleId, next)
                compare(topParagraph(), data.switchStory ? "p0" : "p70")
                verify(appJs("getComputedStyle(document.body).fontFamily").endsWith("sans-serif"))
                appJs("document.getElementById('p80').scrollIntoView(); scrollBy(0, 30); 1")
                root.width = 1440
                tryVerify(() => view.column.left > 350)
                compare(topParagraph(), "p80")
            } finally {
                view.settlingChanged.disconnect(stall)
            }
        }
        function test_documentReadyBetweenLastPollAndTimeout() {
            const id = savedWith(paragraphs())
            try {
                openSaved(id)
                appJs("document.getElementById('p70').scrollIntoView(); scrollBy(0, 30); 1")
                selectParagraph(70)
                view.highlightSelection(false)
                tryVerify(() => view.highlights.length === 1)
                const mark = view.highlights[0]
                const position = appJs(view.readingPosition)
                verify(position)
                view.render(false, position)
                // Simulate the last probe still seeing the previous document.
                // The new document becomes available before the timeout tick.
                const pending = view.settling, doc = pending.document
                pending.document = -1
                tryVerify(() => pending.ticks > 1 && !web().loading
                          && appJs("document.querySelector('head meta[name=rill-document]')?.content") === String(doc))
                compare(topParagraph(), "p0")
                compare(marks().length, 0)
                pending.ticks = Number.MAX_SAFE_INTEGER
                pending.document = doc
                view.resumeSettlement()
                tryVerify(() => view.shownDocument === String(doc) && view.highlights !== null)
                compare(topParagraph(), "p70")
                compare(markedText(mark.id), mark.quote)
                appJs("document.getElementById('p80').scrollIntoView(); scrollBy(0, 30); 1")
                root.width = 1280
                tryVerify(() => view.column.left > 250)
                compare(topParagraph(), "p80")
            } finally {
                view.articleId = 0
                TestSeed.clearReadLater()
            }
        }
        function test_bylineKeepsPlainMetadataAndLocalTime() {
            Style.reduceMotion = true
            open(fixture("Metadata", "<p>Small</p>", "https://example.test/metadata"))
            tryVerify(() => view.shownDocument !== "" && !view.settling)
            const date = new Date(Date.UTC(2026, 11, 31, 23, 55))
            const locale = Qt.locale()
            const feed = "جريدة <b>News</b>"
            const author = "A. Writer & Co."
            view.info = Object.assign({}, view.info, {feedTitle: feed, author, publishedAt: date.getTime() / 1000})
            const source = findChild(view, "articleSource")
            const details = findChild(view, "articleDetails")
            verify(source && details)
            compare(source.textFormat, Text.PlainText)
            compare(details.textFormat, Text.PlainText)
            compare(source.text, feed)
            compare(source.color, Style.readable(Theme.accent, Theme.background))
            compare(details.color, Style.readable(Theme.lightForeground, Theme.background))
            verify(details.text.startsWith(author))
            verify(details.text.includes(date.toLocaleDateString(locale, "MMM")))
            verify(details.text.includes(date.toLocaleTimeString(locale, Locale.ShortFormat)))
            root.width = 400
            view.info = Object.assign({}, view.info, {feedTitle: (feed + "\n").repeat(10), author: (author + "\n").repeat(10)})
            tryVerify(() => details.text.endsWith(date.toLocaleString(locale, Locale.ShortFormat)))
            waitForItemPolished(source.parent)
            compare(source.lineCount, 1)
            compare(details.lineCount, 1)
            verify(source.truncated && details.truncated)
            verify(details.x >= source.x + source.width && details.x + details.width <= source.parent.width + 1)
            view.info = Object.assign({}, view.info, {feedTitle: "", author, publishedAt: 0})
            tryCompare(details, "x", 0)
            compare(details.text, author)
        }
        function viewportMatches(css, logical) {
            // At 125% a 400 px view can be 401.6 CSS px, which innerWidth
            // rounds again to 402. Compare the visual viewport with the device
            // pixels covering the Qt item, allowing one per edge for snapping.
            const dpr = root.Screen.devicePixelRatio
            const rendered = css * web().zoomFactor
            if (Number.isInteger(dpr)) return Math.abs(rendered - logical) <= 1
            return Math.abs(Math.round(rendered * dpr) - Math.ceil(logical * dpr)) <= 2
        }
        function test_columnResizeKeepsReadingPosition() {
            Style.reduceMotion = true
            // A wide table can keep contentsSize.width fixed across viewport changes.
            const table = "<table><tr>" + "<td>1</td>".repeat(80) + "</tr></table>"
            const id = fixture("Changing width", paragraphs() + table, "https://example.test/resize")
            open(id)
            tryVerify(() => view.shownDocument !== "" && !view.settling)
            const doc = view.shownDocument
            const title = findChild(view, "articleHeadline")
            const byline = findChild(view, "articleByline")
            appJs("document.getElementById('p70').scrollIntoView(); scrollBy(0, 30); 1")
            compare(topParagraph(), "p70")
            verify(appJs("scrollBy(300, 0); scrollX > 24"))
            // A two-pixel step can also be the previous viewport, even though
            // some fractional desktop scales have that much rounding.
            for (const width of [400, 670, 780, 778, 776, 1100]) {
                const previous = appJs("visualViewport.width")
                const column = view.column
                root.width = width
                tryCompare(web(), "width", width)
                tryVerify(() => {
                    const current = appJs("visualViewport.width")
                    return current !== previous && viewportMatches(current, width)
                })
                if (width === 400) {
                    verify(appJs("scrollX > 24"))
                    appJs("scrollTo(0, scrollY); 1")
                }
                compare(topParagraph(), "p70")
                const bounds = appJs("(() => {const r=document.querySelector('.rill-body').getBoundingClientRect();"
                                     + "return [r.left,r.width,visualViewport.width]})()")
                const scale = web().width / bounds[2]
                const left = web().mapToItem(view, bounds[0] * scale, 0).x
                tryVerify(() => view.column !== column && [title, byline].every(label =>
                              Math.abs(label.mapToItem(view, 0, 0).x - left) <= 1
                              && Math.abs(label.width - bounds[1] * scale) <= 1))
                compare(view.shownDocument, doc)
                compare(view.articleId, id)
            }
        }
        function test_expandingShortReaderKeepsFirstVisibleParagraph() {
            Style.reduceMotion = true
            root.width = 480
            root.height = 400
            try {
                App.settings.readingFontSize = 40
                App.settings.remoteImages = false
                open(fixture("A long title ".repeat(12), paragraphs(), "https://example.test/short"))
                tryVerify(() => view.shownDocument === String(view.renderGeneration) && !view.settling)
                const doc = view.shownDocument
                const top = "document.getElementById('p70').getBoundingClientRect().top"
                appJs("document.getElementById('p70').scrollIntoView(); scrollBy(0, 1); 1")
                const before = appJs(top)
                compare(topParagraph(), "p70")
                root.height = 850
                tryVerify(() => appJs("innerHeight") > 400)
                compare(view.shownDocument, doc)
                compare(topParagraph(), "p70")
                verify(Math.abs(appJs(top) - before) <= 1)
            } finally {
                root.height = 700
            }
        }
        function test_editorialRestyleWhileLoadingThenSwitchStories() {
            const image = '<img width="400" height="300" src="' + TestSeed.hungUrl() + '">'
            const saved = TestSeed.savePage(TestSeed.servePage("Saved story"), image + paragraphs())
            const other = fixture("Next article", paragraphs(), "https://example.test/next")
            const bionic = App.settings.bionic
            try {
                view.articleId = saved
                tryVerify(() => view.highlights !== null && view.shownDocument === String(view.renderGeneration))
                compare(appJs("getComputedStyle(document.body).fontFamily"), "serif")
                verify(appJs("!document.images[0].complete"))
                appJs("document.getElementById('p70').scrollIntoView(); scrollBy(0,30); 1")
                selectParagraph(70)
                view.highlightSelection(false)
                tryVerify(() => view.highlights.length === 1)
                const mark = view.highlights[0]
                const old = appJs(view.columnScript)
                placedAfter(() => { App.settings.readingStyle = "classic" })
                verify(appJs("getComputedStyle(document.body).fontFamily").endsWith("sans-serif"))
                compare(topParagraph(), "p70")
                compare(markedText(mark.id), mark.quote)
                placedAfter(() => {
                    App.settings.readingMeasure = 60
                    App.settings.readingFont = Theme.systemFontFamily
                    App.settings.readingStyle = "editorial"
                    App.settings.bionic = true
                    verify(TestSeed.setTheme(false, 12))
                })
                const font = appJs("getComputedStyle(document.body).fontFamily")
                verify(font.includes(Theme.systemFontFamily) && font.endsWith(", serif"), font)
                compare(topParagraph(), "p70")
                compare(markedText(mark.id), mark.quote)
                verify(appJs("!!document.querySelector('b.rb') && !document.images[0].complete"))
                const title = findChild(view, "articleHeadline")
                // On macOS the web view is only as wide as the column, centered in the pane.
                const left = webX() + appJs("document.querySelector('.rill-body').getBoundingClientRect().left")
                view.updateColumn(saved, old.document, old)  // late reply for the previous render of this story
                verify(Math.abs(title.mapToItem(view, 0, 0).x - left) <= 1)

                // Leave with both a measurement and the next position capture outstanding.
                view.measureColumn()
                App.settings.readingMeasure = -1
                view.rerender()
                verify(view.transitioning)
                view.articleId = other
                TestSeed.releaseHung()
                tryVerify(() => !view.settling && !view.transitioning && view.shownDocument === String(view.renderGeneration))
                compare(view.articleId, other)
                compare(appJs("document.URL"), "https://example.test/next")
                compare(topParagraph(), "p0")
                compare(marks().length, 0)
                compare(App.highlights(saved).length, 1)
                const here = appJs(view.columnScript)
                view.updateColumn(saved, here.document, Object.assign({}, old, {document: here.document}))
                view.updateColumn(other, here.document, old)
                verify(Math.abs(title.mapToItem(view, 0, 0).x - here.left) <= 1)
                compare(title.text, "Next article")
            } finally {
                TestSeed.releaseHung()
                view.articleId = 0
                TestSeed.clearReadLater()
                App.settings.bionic = bionic
                TestSeed.setTheme(true, 12)
            }
        }
        function test_readingCommandsAboveHeadline_data() {
            return [{tag: "dark", dark: true, size: 12, width: 900, height: 700},
                    {tag: "large light", dark: false, size: 20, width: 400, height: 360},
                    {tag: "largest reading font", dark: true, size: 20, width: 400, height: 360, fontSize: 40},
                    {tag: "Myanmar", dark: true, size: 20, width: 400, height: 360, fontSize: 40, sample: "မြန်မာစာ "},
                    {tag: "Myanmar byline", dark: true, size: 20, width: 480, height: 400, fontSize: 40, sample: "မြန်မာစာ ", byline: true},
                    {tag: "Tibetan", dark: false, size: 20, width: 480, height: 400, fontSize: 40, sample: "བོད་ཡིག་ "}]
        }
        function test_readingCommandsAboveHeadline(data) {
            const title = (data.sample || "رحلة إلى قمم الجبال ").repeat(10).trim()
            const saved = TestSeed.saveLink("https://saved.example/commands", title)
            try {
                Style.reduceMotion = true
                verify(TestSeed.setTheme(data.dark, data.size))
                root.width = data.width
                root.height = data.height
                App.settings.readingFontSize = data.fontSize || 17
                if (data.byline) App.settings.readingLineHeight = 200
                App.settings.remoteImages = false
                compare(App.tagArticle(saved, "Travel").error, "")
                const code = "<pre><code>" + "const sample = 1; ".repeat(100) + "</code></pre>"
                const intro = "<p>Reading starts here.</p>"
                verify(TestSeed.setSavedContent(saved, (data.byline ? "<article><section><div>" + intro + "</div></section></article>" : intro)
                                               + "<h2>Section</h2><section><p id='later'>Text</p></section>" + code))
                openSaved(saved)
                if (data.byline)
                    view.info = Object.assign({}, view.info, {author: data.sample})
                const bar = findChild(view, "articleToolbar")
                const headline = findChild(view, "articleHeadline")
                const tags = findChild(view, "articleTags")
                const once = findChild(view, "loadImagesOnce")
                verify(headline)
                verify(tags.visible && once.visible)
                // The title, byline and tags settle over several frames. Until then each can
                // still change the reader's height, and with it how far a page command goes.
                const laidOut = () => !isPolishScheduled(root.Window.window)
                tryVerify(laidOut)
                compare(bar.y, 0)
                compare(bar.height, Style.toolbarHeight)
                verify(bar.height >= 49)
                verify(headline.mapToItem(view, 0, 0).y >= bar.height)
                // At the largest setting in a short pane a complete line of
                // article text takes priority over the nominal headline size.
                if (!data.fontSize)
                    verify(headline.fontInfo.pixelSize > parseFloat(appJs("getComputedStyle(document.querySelector('h2')).fontSize")))
                verify(headline.fontInfo.pixelSize >= headline.minimumPixelSize)
                verify(appJs("parseFloat(getComputedStyle(document.getElementById('later')).marginTop) > 0"))
                compare(headline.effectiveHorizontalAlignment, data.sample ? Text.AlignLeft : Text.AlignRight)
                const byline = findChild(view, "articleByline")
                const source = findChild(view, "articleSource")
                compare(source.color, Style.readable(Theme.accent, Theme.background))
                verify(headline.lineCount > 0 && headline.mapToItem(byline, 0, headline.paintedHeight).y <= 0)
                verify(appJs("document.querySelector('pre').scrollWidth > document.querySelector('pre').clientWidth"
                             + " && document.documentElement.scrollWidth <= innerWidth"))
                verify(tags.mapToItem(view, 0, tags.height).y <= once.y)
                // Include body padding and the first paragraph's margin. A
                // positive viewport alone can leave every word below the fold.
                let line
                tryVerify(() => {
                    line = appJs("(() => {const r=document.createRange();r.selectNodeContents(document.querySelector('p'));"
                                 + "const b=r.getClientRects()[0];return [b.top,b.bottom,visualViewport.height]})()")
                    return laidOut() && viewportMatches(line[2], web().height)
                })
                // The complete line must fit in both the page and its Qt clip.
                verify(line[0] >= 0 && line[1] <= line[2] && line[1] * web().zoomFactor <= web().height,
                       "first line and reader height " + line + ", Qt " + web().height)
                verify(web().height >= 64, "remaining reader height " + web().height)
                if (data.sample) {
                    view.pageDown()
                    tryVerify(() => appJs("scrollY") > 0)
                    view.pageUp()
                    // Opposite 90% steps can round apart by one device pixel.
                    tryVerify(() => appJs("Math.abs(scrollY * devicePixelRatio) <= 1.001"))
                }
                let right = 0, count = 0
                function checkCommands(group) {
                    for (const child of group.children) {
                        if (!child.visible) continue
                        if (!(child instanceof ToolButton)) { checkCommands(child); continue }
                        const x = child.mapToItem(bar, 0, 0).x
                        verify(child.label && x >= right && x + child.width <= bar.width, child.label)
                        right = x + child.width
                        ++count
                    }
                }
                checkCommands(bar)
                compare(count, 9)
                view.browserLoads = false
                verify(view.openBrowser())
                verify(!headline.visible && !once.visible)
                compare(bar.y, 0)
                compare(bar.height, Style.toolbarHeight)
                compare(view.browser.mapToItem(view, 0, 0).y, bar.height)
            } finally {
                view.closeBrowser()
                view.articleId = 0
                TestSeed.clearReadLater()
                root.height = 700
                TestSeed.setTheme(true, 12)
            }
        }
        function test_typographyKeepsReadingPosition_data() {
            const changes = [
                { tag: "line spacing", change: () => { App.settings.readingLineHeight = 180 } },
                { tag: "column width", change: () => { App.settings.readingMeasure = 60 } },
                { tag: "fluid", change: () => { App.settings.readingMeasure = -1 } },
                { tag: "font size", change: () => { App.settings.readingFontSize = 21 } },
                { tag: "bionic", change: () => view.toggleBionic() },
            ]
            const rows = []
            for (const c of changes) for (const reduce of [false, true])
                rows.push({ tag: c.tag + (reduce ? " reduced motion" : ""), change: c.change, reduce: reduce })
            return rows
        }
        function test_typographyKeepsReadingPosition(data) {
            const bionic = App.settings.bionic
            try {
                Style.reduceMotion = data.reduce
                open(fixture("Position", paragraphs(), "https://example.test/position"))
                appJs("document.getElementById('p70').scrollIntoView(); scrollBy(0, document.getElementById('p70').offsetHeight * 0.4); 1")
                tryVerify(() => topParagraph() === "p70", 3000)
                const before = appJs("document.scrollingElement.scrollTop")
                verify(before > 0)
                expectLoad(data.change)
                tryVerify(() => topParagraph() === "p70", 3000, "top paragraph " + topParagraph())
                // Inside the paragraph, the reader keeps roughly the same part of it in view.
                const into = appJs("(function(){const r=document.getElementById('p70').getBoundingClientRect();return -r.top/r.height})()")
                verify(into > 0.2 && into < 0.6, "fraction " + into)
                // A second change while the first restyle is still loading keeps the same place.
                const again = function(c) {
                    if (c.status !== WebEngineView.LoadStartedStatus) return
                    web().loadingChanged.disconnect(again)
                    App.settings.readingMeasure = 72
                    view.rerender()
                }
                web().loadingChanged.connect(again)
                expectLoad(() => { App.settings.readingLineHeight = 150 })
                // Until it settles, the old document or the new one still at its top can be showing.
                tryVerify(() => App.settings.readingMeasure === 72 && view.renderedKey === view.renderKey && !view.transitioning && view.settling === null, 5000)
                tryVerify(() => topParagraph() === "p70", 3000, "top paragraph after two changes " + topParagraph())
                // The next restyle starts from the restored position too.
                expectLoad(() => { App.settings.readingLineHeight = 140 })
                tryVerify(() => topParagraph() === "p70", 3000, "top paragraph " + topParagraph())
                // The top of the article stays the top.
                appJs("scrollTo(0, 0); 1")
                expectLoad(() => { App.settings.readingMeasure = 84 })
                wait(100)
                compare(appJs("document.scrollingElement.scrollTop"), 0)
            } finally {
                App.settings.bionic = bionic
            }
        }
        // A change queued right after the restyle's document was handed over, before Chromium reports
        // the load as started, carries the same position on too.
        function test_typographyChangeRightAfterRestyle_data() { return [{ tag: "cross-fade", reduce: false }, { tag: "reduced motion", reduce: true }] }
        function test_typographyChangeRightAfterRestyle(data) {
            Style.reduceMotion = data.reduce
            open(fixture("Queued", paragraphs(), "https://example.test/queued"))
            appJs("document.getElementById('p70').scrollIntoView(); scrollBy(0, 40); 1")
            tryVerify(() => topParagraph() === "p70", 3000)
            let queued = false
            const next = function() {
                if (queued) return
                queued = true
                Qt.callLater(function() { App.settings.readingMeasure = 72; view.rerender() })
            }
            view.renderedKeyChanged.connect(next)
            try {
                App.settings.readingLineHeight = 180
                tryVerify(() => queued && App.settings.readingMeasure === 72 && view.renderedKey === view.renderKey && !view.transitioning && view.settling === null, 5000)
            } finally {
                view.renderedKeyChanged.disconnect(next)
            }
            tryVerify(() => topParagraph() === "p70", 3000, "top paragraph " + topParagraph())
        }
        // A restyle right as the previous one finishes loading starts from the restored place, and
        // the snapshot stays up until the document is back there.
        function test_typographyChangeAsRestyleLoads() {
            Style.reduceMotion = false
            open(fixture("Loaded", paragraphs(), "https://example.test/loaded"))
            appJs("document.getElementById('p70').scrollIntoView(); scrollBy(0, 40); 1")
            tryVerify(() => topParagraph() === "p70", 3000)
            const again = function(c) {
                if (c.status !== WebEngineView.LoadSucceededStatus) return
                web().loadingChanged.disconnect(again)
                App.settings.readingMeasure = 72
                view.rerender()
            }
            web().loadingChanged.connect(again)
            settleOpacities = []
            App.settings.readingLineHeight = 180
            tryVerify(() => App.settings.readingMeasure === 72 && view.renderedKey === view.renderKey && !view.transitioning && view.settling === null, 5000)
            tryVerify(() => topParagraph() === "p70", 3000, "top paragraph " + topParagraph())
            tryCompare(snapshot(), "opacity", 0, 2000)
            compare(settleOpacities, [1, 1])                    // each restyled document settled under a full snapshot
        }
        // Clicking through the choices: changes land while a capture, a snapshot, a load or a restore
        // of the previous one is under way, at many different moments. The place survives them all.
        function test_typographyRapidChanges_data() { return [{ tag: "cross-fade", reduce: false }, { tag: "reduced motion", reduce: true }] }
        function test_typographyRapidChanges(data) {
            const bionic = App.settings.bionic
            try {
                Style.reduceMotion = data.reduce
                open(fixture("Rapid", paragraphs(), "https://example.test/rapid"))
                appJs("document.getElementById('p70').scrollIntoView(); scrollBy(0, 40); 1")
                tryVerify(() => topParagraph() === "p70", 3000)
                const changes = [() => { App.settings.readingLineHeight = 180 }, () => { App.settings.readingMeasure = 60 },
                                 () => { App.settings.readingLineHeight = 140 }, () => view.toggleBionic(),
                                 () => { App.settings.readingMeasure = -1 }, () => { App.settings.readingFontSize = 21 },
                                 () => { App.settings.readingLineHeight = 160 }, () => { App.settings.readingMeasure = 84 }]
                for (let round = 0; round < 3; ++round) {
                    for (let i = 0; i < changes.length; ++i) {
                        changes[i]()
                        wait((i * 7 + round * 13) % 60)
                    }
                    tryVerify(() => view.renderedKey === view.renderKey && !view.transitioning && view.settling === null, 8000,
                              "round " + round + " did not settle: " + JSON.stringify({ rendered: view.renderedKey === view.renderKey, transitioning: view.transitioning,
                                                                                         settling: view.settling }))
                    tryVerify(() => topParagraph() === "p70", 3000, "round " + round + ": top paragraph " + topParagraph())
                    App.settings.readingFontSize = 17
                }
            } finally {
                App.settings.bionic = bionic
            }
        }
        // Another render right as a restyle's document loads (Load images once, T) never leaves the
        // old snapshot over the article.
        function test_typographySnapshotNeverStays_data() { return [{ tag: "load images once", act: () => view.render(true) }, { tag: "reader toggle", act: () => view.toggleReader() }] }
        function test_typographySnapshotNeverStays(data) {
            Style.reduceMotion = false
            const url = TestSeed.servePage("Story")
            const id = fixture("Stuck", paragraphs(), url)
            verify(TestSeed.cacheReader(id, url, paragraphs()))
            open(id)
            appJs("document.getElementById('p70').scrollIntoView(); scrollBy(0, 40); 1")
            tryVerify(() => topParagraph() === "p70", 3000)
            const again = function(c) {
                if (c.status !== WebEngineView.LoadSucceededStatus) return
                web().loadingChanged.disconnect(again)
                data.act()
            }
            web().loadingChanged.connect(again)
            statuses = []
            App.settings.readingLineHeight = 180
            tryVerify(() => statuses.filter(s => s === WebEngineView.LoadSucceededStatus).length >= 2, 5000)
            tryCompare(snapshot(), "opacity", 0, 1500)
        }
        // An image or embed that never finishes keeps the article's load open while its text is shown.
        // A restyle still applies at once and keeps the place.
        function test_typographyWhileAnImageLoads_data() { return [{ tag: "cross-fade", reduce: false }, { tag: "reduced motion", reduce: true }] }
        function test_typographyWhileAnImageLoads(data) {
            try {
                Style.reduceMotion = data.reduce
                const html = '<img src="' + TestSeed.hungUrl() + '" width="400" height="300">' + paragraphs() + '<img src="' + TestSeed.hungUrl() + '">'
                // Same loopback origin as the images, independent of Chromium's local network policy.
                const url = TestSeed.servePage("Hung image article")
                view.articleId = fixture("Hung", html, url)
                const doc = String(view.renderGeneration)
                // A script sent while the document commits can go unanswered: wait for the view to settle.
                tryVerify(() => view.settling === null && view.shownDocument === doc, 5000)
                compare(appJs("document.querySelector('head meta[name=\"rill-document\"]').content"), doc)
                compare(appJs("document.URL"), url)
                verify(appJs("!!document.getElementById('p119') && Array.from(document.images).some(img => !img.complete)"))
                verify(web().loading)                           // the hung images keep the load open
                appJs("document.getElementById('p70').scrollIntoView(); scrollBy(0, 40); 1")
                tryVerify(() => topParagraph() === "p70", 3000)
                App.settings.readingLineHeight = 180
                tryVerify(() => appJs("getComputedStyle(document.body).lineHeight") === (17 * 1.8) + "px", 1000)
                tryVerify(() => topParagraph() === "p70", 1000, "top paragraph " + topParagraph())
                // And again, while the restyled copy's images hang too.
                App.settings.readingMeasure = 60
                tryVerify(() => appJs("getComputedStyle(document.querySelector('.rill-body')).maxWidth") !== "680px", 1000)
                tryVerify(() => topParagraph() === "p70", 1000, "top paragraph " + topParagraph())
                if (!data.reduce) tryCompare(snapshot(), "opacity", 0, 1000)
            } finally {
                TestSeed.releaseHung()
            }
            // Finish this render before the next row. Otherwise its late load success
            // can clear WebEngine's loading flag while the next article's images hang.
            tryVerify(() => !web().loading && !view.settling && view.shownDocument === String(view.renderGeneration))
            verify(appJs("document.readyState === 'complete' && document.images.length === 2"
                         + " && Array.from(document.images).every(img => img.naturalWidth === 1)"))
            compare(topParagraph(), "p70")
        }
        // Re-rendering the same article for anything but a new selection keeps the reader's place too:
        // the remote-image setting, Load images once, leaving the article with a grant, T and a
        // Reader View that finishes extracting. Reader View has other markup, so there the place
        // is found by the paragraph's text.
        function readerCopy() {
            return '<div id="readability-page-1" class="page"><h1>Fixture title</h1><p>A lead paragraph that only the Reader copy has, before the story.</p>'
                 + paragraphs() + "</div>"
        }
        function settledAtP70(what) {
            tryVerify(() => !view.transitioning && view.settling === null && !view.restyleQueued, 5000, what + " did not settle")
            tryVerify(() => topParagraph() === "p70", 3000, what + ": top paragraph " + topParagraph())
        }
        function test_placeKeptAcrossRenders_data() {
            const rows = []
            for (const reduce of [false, true]) {
                const m = reduce ? " reduced motion" : ""
                rows.push({ tag: "remote images on" + m, reduce: reduce, images: false, act: () => { App.settings.remoteImages = true } })
                rows.push({ tag: "remote images off" + m, reduce: reduce, images: true, act: () => { App.settings.remoteImages = false } })
                rows.push({ tag: "load images once" + m, reduce: reduce, images: false, act: () => mouseClick(findChild(view, "loadImagesOnce")),
                            check: () => verify(view.imagesOnce) })
                rows.push({ tag: "reader view and back" + m, reduce: reduce, images: true, reader: true })
                rows.push({ tag: "leaving with a grant" + m, reduce: reduce, images: false, grant: true })
                rows.push({ tag: "reader extraction" + m, reduce: reduce, images: true, held: true })
            }
            return rows
        }
        function test_placeKeptAcrossRenders(data) {
            Style.reduceMotion = data.reduce
            App.settings.remoteImages = data.images
            const body = paragraphs() + '<img alt="Lake" src="/images/place">'
            let url = TestSeed.servePage("Place")
            if (data.held) url = url.replace(/\/page\d+$/, "/held/place")
            const id = fixture("Place", body, url)
            if (data.reader) verify(TestSeed.cacheReader(id, url, readerCopy()))
            open(id)
            appJs("document.getElementById('p70').scrollIntoView(); scrollBy(0, 40); 1")
            tryVerify(() => topParagraph() === "p70", 3000)
            if (data.act) {
                expectLoad(data.act)
                settledAtP70(data.tag)
                if (data.check) data.check()
            } else if (data.reader) {
                expectLoad(() => view.toggleReader())
                verify(view.readerView)
                settledAtP70("Reader View")
                compare(appJs("document.querySelector('h1') && document.querySelector('h1').textContent"), "Fixture title")
                expectLoad(() => view.toggleReader())
                verify(!view.readerView)
                settledAtP70("back to the feed text")
            } else if (data.grant) {
                expectLoad(() => mouseClick(findChild(view, "loadImagesOnce")))
                settledAtP70("the grant")
                verify(view.imagesOnce)
                view.browserLoads = false
                expectLoad(() => verify(view.openBrowser()))     // leaving ends the grant in place
                verify(!view.imagesOnce)
                settledAtP70("leaving")
                view.closeBrowser()
                compare(topParagraph(), "p70")
            } else if (data.held) {
                view.toggleReader()
                verify(view.readerLoading)
                tryVerify(() => TestSeed.heldReaders() === 1, 3000)
                expectLoad(() => verify(TestSeed.releaseReader(true, readerCopy())))
                verify(view.readerView)
                settledAtP70("the extracted Reader View")
            }
        }
        // T keeps the place when the top of the view is a one-word heading or an image, which have no
        // text of their own to find in the other copy: the next paragraph is the anchor.
        function test_readerKeepsPlaceAtShortBlocks_data() {
            return [{ tag: "heading", top: "news", after: "p70" }, { tag: "image", top: "photo", after: "p80" }]
        }
        function test_readerKeepsPlaceAtShortBlocks(data) {
            Style.reduceMotion = true
            const image = "data:image/svg+xml," + encodeURIComponent('<svg xmlns="http://www.w3.org/2000/svg" width="400" height="300"/>')
            const feed = paragraphs().replace('<p id="p70">', '<h2 id="news">News</h2><p id="p70">')
                                     .replace('<p id="p80">', '<img id="photo" src="' + image + '" width="400" height="300"><p id="p80">')
            const reader = '<div id="readability-page-1" class="page"><h1>Fixture title</h1><p>A lead paragraph that only the Reader copy has, before the story.</p>'
                         + feed + "</div>"
            const url = TestSeed.servePage("Short")
            const id = fixture("Short", feed, url)
            verify(TestSeed.cacheReader(id, url, reader))
            open(id)
            appJs("document.getElementById('" + data.top + "').scrollIntoView(); scrollBy(0, 2); 1")
            tryVerify(() => topParagraph() === data.after, 3000)
            const where = "Math.round(document.getElementById('" + data.after + "').getBoundingClientRect().top)"
            const before = appJs(where)
            expectLoad(() => view.toggleReader())
            verify(view.readerView)
            tryVerify(() => !view.transitioning && view.settling === null, 5000)
            tryVerify(() => topParagraph() === data.after, 3000, "Reader View: top paragraph " + topParagraph())
            verify(Math.abs(appJs(where) - before) <= 2, "paragraph moved from " + before + " to " + appJs(where))
            expectLoad(() => view.toggleReader())
            tryVerify(() => !view.transitioning && view.settling === null, 5000)
            tryVerify(() => topParagraph() === data.after, 3000, "feed text: top paragraph " + topParagraph())
        }
        // An emoji (two UTF-16 units) cut by the text's 80-character limit must not lose the place.
        function test_placeKeptWithAnEmojiAtTheCut() {
            Style.reduceMotion = true
            let html = ""
            for (let i = 0; i < 120; ++i)
                html += '<p id="p' + i + '">' + ("Paragraph " + i + " ").padEnd(79, "x") + "\u{1F600} and more words " + "flow ".repeat(60) + "</p>"
            open(fixture("Emoji", html, "https://example.test/emoji"))
            appJs("document.getElementById('p70').scrollIntoView(); scrollBy(0, 20); 1")
            tryVerify(() => topParagraph() === "p70", 3000)
            expectLoad(() => { App.settings.readingLineHeight = 180 })
            settledAtP70("the restyle")
        }
        // A Load images once whose place is still being read when the reader leaves the article
        // grants nothing: leaving ends the request as it ends a grant.
        function test_loadOnceEndsWhenLeavingWhileThePlaceIsRead() {
            const script = view.readingPosition
            App.settings.remoteImages = false
            try {
                Style.reduceMotion = true
                const id = fixture("Leaving", paragraphs() + '<img alt="Lake" src="/images/leaving">', TestSeed.servePage("Leaving"))
                open(id)
                tryVerify(() => view.settling === null, 3000)     // the place is read from a settled document
                const start = TestSeed.imageRequests().length
                view.readingPosition = "(function(){const t=Date.now();while(Date.now()-t<400);return null})()"
                mouseClick(findChild(view, "loadImagesOnce"))
                verify(view.transitioning)
                view.browserLoads = false
                verify(view.openBrowser())
                tryVerify(() => !view.transitioning && view.settling === null, 5000)
                verify(!view.imagesOnce)
                view.closeBrowser()
                wait(200)
                verify(!view.imagesOnce)
                compare(TestSeed.imageRequests().slice(start), [])
            } finally {
                view.readingPosition = script
            }
        }
        // Reader View wraps the article in a div (Readability's "page"), and images and code keep
        // their height while text reflows. In the margin between two paragraphs the reader is just
        // above the next one, not a fraction of the way through the wrapper.
        function test_typographyKeepsPositionInWrappedGaps_data() {
            return [{ tag: "in a gap", into: -6, top: "p70" }, { tag: "inside", into: 30, top: "p70" }]
        }
        function test_typographyKeepsPositionInWrappedGaps(data) {
            Style.reduceMotion = true
            const image = "data:image/svg+xml," + encodeURIComponent('<svg xmlns="http://www.w3.org/2000/svg" width="400" height="600"/>')
            const html = '<div id="readability-page-1" class="page">' + ('<img src="' + image + '" width="400" height="600">').repeat(10) + paragraphs() + "</div>"
            open(fixture("Wrapped", html, "https://example.test/wrapped"))
            const where = "document.getElementById('p70').getBoundingClientRect().top"
            // WebEngine snaps scroll offsets to its pixel grid. Measure where
            // this paragraph can actually be placed at the current scale.
            function place(top) {
                return appJs("scrollTo(0, 0); scrollBy(0, " + where + " - (" + top + ")); " + where)
            }
            const before = place(-data.into)
            verify(Math.abs(before + data.into) < 1, "initial paragraph top " + before)
            expectLoad(() => { App.settings.readingLineHeight = 180 })
            tryVerify(() => topParagraph() === data.top, 3000, "top paragraph " + topParagraph() + " at " + appJs(where))
            if (data.into < 0) {
                const restored = appJs(where)
                compare(restored, place(before))  // same gap on the reflowed page
            }
        }
        // A restyle never follows the reader to another article: the next one opens at its top.
        // Neither the pending answer nor its timeout restyles or scrolls the next article later.
        function test_typographyPositionStaysWithItsArticle() {
            Style.reduceMotion = false
            const first = fixture("Kept", paragraphs(), "https://example.test/kept")
            const second = fixture("Other", paragraphs(), "https://example.test/other")
            open(first)
            appJs("document.getElementById('p70').scrollIntoView(); 1")
            App.settings.readingLineHeight = 180
            view.rerender()
            verify(view.transitioning)
            open(second)
            compare(appJs("document.scrollingElement.scrollTop"), 0)
            appJs("document.getElementById('p30').scrollIntoView(); 1")
            tryVerify(() => topParagraph() === "p30", 3000)
            statuses = []
            compare(statuses, [])
            compare(topParagraph(), "p30")
            compare(view.articleId, second)
            verify(!view.transitioning)
        }
        // A page that does not answer in time is still restyled once, from the top.
        function test_typographyRestylesWhenThePageDoesNotAnswer() {
            const script = view.readingPosition
            try {
                Style.reduceMotion = true
                open(fixture("Busy", paragraphs(), "https://example.test/busy"))
                appJs("document.getElementById('p70').scrollIntoView(); 1")
                view.readingPosition = "(function(){const t=Date.now();while(Date.now()-t<1500);return {fraction:0.5}})()"
                statuses = []
                App.settings.readingLineHeight = 180
                view.rerender()
                verify(view.transitioning)
                tryVerify(() => statuses.indexOf(WebEngineView.LoadSucceededStatus) >= 0, 5000)
                wait(500)                                       // the late answer changes nothing
                compare(statuses.filter(s => s === WebEngineView.LoadStartedStatus).length, 1)
                verify(!view.transitioning)
                compare(appJs("getComputedStyle(document.body).lineHeight"), (17 * 1.8) + "px")
                compare(appJs("document.scrollingElement.scrollTop"), 0)
            } finally {
                view.readingPosition = script
            }
        }
        // Article typography is the rendered copy's own stylesheet; the live website keeps its own.
        function test_typographyLeavesWebsiteAlone() {
            Style.reduceMotion = true
            const url = TestSeed.servePage('<title>site</title><style>body { font-family: monospace; line-height: 22px; max-width: 500px }</style><p id="x">site text</p>')
            openPage(url)
            waitLoaded()
            const style = "(function(){const s=getComputedStyle(document.body);return s.fontFamily+' '+s.lineHeight+' '+s.maxWidth+' '+document.styleSheets.length})()"
            const before = browserJs(style)
            compare(before, "monospace 22px 500px 1")
            pageStatuses = []
            statuses = []
            App.settings.readingStyle = "classic"
            App.settings.readingLineHeight = 180
            App.settings.readingMeasure = 60
            tryVerify(() => statuses.indexOf(WebEngineView.LoadSucceededStatus) >= 0, 5000)    // the rendered copy restyles underneath
            wait(300)
            compare(pageStatuses, [])
            compare(browserJs("document.URL"), url)
            compare(browserJs(style), before)
            // The rendered copy carries the new typography for when the page closes.
            compare(appJs("getComputedStyle(document.body).lineHeight"), (17 * 1.8) + "px")
        }
        // Each column width at a wide and a narrow window: no sideways page scroll, long code
        // scrolls inside its block, images fit the column, and right-to-left text keeps its side.
        function test_typographyLayout_data() {
            const rows = []
            for (const width of [900, 360]) for (const measure of [0, 60, 72, 84, -1]) for (const bionic of [false, true])
                rows.push({ tag: width + " " + measure + (bionic ? " bionic" : ""), width: width, measure: measure, bionic: bionic })
            return rows
        }
        function test_typographyLayout(data) {
            const bionic = App.settings.bionic
            try {
                Style.reduceMotion = true
                App.settings.bionic = data.bionic
                App.settings.readingMeasure = data.measure
                App.settings.readingLineHeight = 140
                root.width = data.width
                const image = "data:image/svg+xml," + encodeURIComponent('<svg xmlns="http://www.w3.org/2000/svg" width="2000" height="400"/>')
                const html = '<p id="ltr">' + "words in a paragraph that wraps ".repeat(30) + "</p>"
                           + '<pre id="code">' + "const value = 'a very long line of code';".repeat(40) + "</pre>"
                           + '<img id="img" src="' + image + '" width="2000" height="400">'
                           + '<div dir="rtl"><p id="rtl">' + "שלום עולם טקסט בעברית ".repeat(30) + '</p><blockquote id="quote">ציטוט</blockquote></div>'
                           + '<p id="long">See https://example.test/' + "a-very-long-path-segment".repeat(12) + " and " + "Donaudampfschifffahrtsgesellschaft".repeat(6)
                           + " or <code>" + "unbroken_identifier_".repeat(15) + "</code>.</p>"
                open(fixture("Layout", html, "https://example.test/layout"))
                // With a chosen column the web view on macOS is as wide as that column with its margins and
                // room for a scrollbar, not as wide as the pane. In a narrower pane the column still fits the pane.
                const macColumn = Style.desktop.macOS && data.measure > 0
                const surface = () => macColumn ? Math.ceil(parseFloat(appJs("getComputedStyle(document.querySelector('.rill-body')).maxWidth")) + 48 + 20)
                                                : data.width
                tryVerify(() => view.shownDocument === String(view.renderGeneration) && !view.settling
                             && web().width === surface() && viewportMatches(appJs("visualViewport.width"), web().width), 5000)
                // Chromium snaps CSS borders to device pixels. Measure a plain
                // 2px control in the same viewport, including fractional scales.
                const m = appJs("(function(){const col=document.querySelector('.rill-body'),c=col.getBoundingClientRect(),r=e=>document.getElementById(e).getBoundingClientRect(),"
                              + "pre=document.getElementById('code'),q=getComputedStyle(document.getElementById('quote')),probe=document.createElement('span');"
                              + "probe.style.cssText='position:absolute;width:1ch';col.appendChild(probe);const ch=probe.getBoundingClientRect().width;"
                              + "probe.style.borderRight='2px solid';const border=getComputedStyle(probe).borderRightWidth;probe.remove();"
                              + "return {page:document.scrollingElement.scrollWidth,inner:innerWidth,colLeft:c.left,colRight:c.right,colWidth:c.width,ch:ch,border:border,"
                              + "preWidth:r('code').width,preScrolls:pre.scrollWidth>pre.clientWidth,imgWidth:r('img').width,imgRight:r('img').right,"
                              + "rtlRight:r('rtl').right,rtlLeft:r('rtl').left,ltrLeft:r('ltr').left,quoteRight:q.borderRightWidth,quoteLeft:q.borderLeftWidth,"
                              + "lineHeight:getComputedStyle(document.getElementById('ltr')).lineHeight,bionic:document.querySelectorAll('b.rb').length}})()")
                verify(m.page <= m.inner, "page scrolls sideways: " + JSON.stringify(m))
                verify(appJs("(function(){const e=document.getElementById('long');return e.scrollWidth<=e.clientWidth})()"), "long words stay in the column")
                const available = (macColumn ? Math.min(m.inner, data.width) : m.inner) - 48
                const expected = data.measure === 0 ? Math.min(680, available) : data.measure < 0 ? available : Math.min(data.measure * m.ch, available)
                verify(Math.abs(m.colWidth - expected) < 1.5, "column " + m.colWidth + " expected " + expected)
                verify(Math.abs((m.colLeft + m.colRight) / 2 - m.inner / 2) < 1.5, "column is centered")
                verify(m.preWidth <= m.colWidth + 0.5 && m.preScrolls, "code block: " + JSON.stringify(m))
                verify(m.imgWidth <= m.colWidth + 0.5 && m.imgRight <= m.colRight + 0.5, "image: " + JSON.stringify(m))
                verify(Math.abs(m.rtlRight - m.colRight) < 1 && Math.abs(m.ltrLeft - m.colLeft) < 1, "text sides: " + JSON.stringify(m))
                verify(parseFloat(m.border) > 0)
                compare(m.quoteRight, m.border); compare(m.quoteLeft, "0px")
                compare(m.lineHeight, (17 * 1.4).toFixed(1).replace(/\.0$/, "") + "px")
                compare(m.bionic > 0, data.bionic)
            } finally {
                App.settings.bionic = bionic
            }
        }

        // ---- browser view (Right from the list: the article's own web page) -----------------
        // Pages come from TestSeed's loopback server; nothing here reaches the network.
        property var pageStatuses: []
        function browserJs(code, world) { let r = "pending"; view.browser.runJavaScript(code, world, function(v) { r = v }); tryVerify(() => r !== "pending", 5000); return r }
        function openPage(url) {
            const id = fixture("Page", "", url)
            open(id)
            pageStatuses = []
            verify(view.openBrowser())
            tryVerify(() => view.browser !== null)
            view.browser.loadingChanged.connect(function(c) { tc.pageStatuses.push(c.status) })
            return id
        }
        function waitLoaded() { tryVerify(() => pageStatuses.indexOf(WebEngineView.LoadSucceededStatus) >= 0 || pageStatuses.indexOf(WebEngineView.LoadFailedStatus) >= 0, 15000) }
        function test_browserOpensOnlyForWebLinks() {
            open(fixture("Local", "<p>x</p>", "file:///etc/hostname"))
            verify(!view.openBrowser()); verify(!view.browserOpen)
            cleanup()
            open(fixture("No link", "", ""))
            verify(!view.openBrowser()); verify(!view.browserOpen)
            view.articleId = 0
            verify(!view.openBrowser())
        }
        // Anti-goals: a separate, off-the-record profile (not the rendered view's), a browser user
        // agent, and nothing beyond the web.
        function test_browserIsLockedDownAndSeparate() {
            view.browserLoads = false
            open(fixture("Locked", "", "https://example.test/locked"))
            verify(view.openBrowser())
            compare(view.browserUrl, "https://example.test/locked")
            const b = view.browser
            verify(b !== null); verify(b !== web())
            verify(b.profile !== web().profile)
            verify(b.profile.offTheRecord)
            verify(web().profile.offTheRecord)
            const ua = b.profile.httpUserAgent
            verify(ua.indexOf("Mozilla/5.0") === 0, ua)
            verify(ua.indexOf("Chrome/") > 0, ua)
            verify(ua.indexOf("Rill") < 0 && ua.indexOf("QtWebEngine") < 0, ua)
            compare(web().profile.httpUserAgent, "Rill")
            verify(b.settings.javascriptEnabled); verify(b.settings.localStorageEnabled)
            verify(!b.settings.javascriptCanOpenWindows); verify(!b.settings.localContentCanAccessFileUrls)
            verify(!b.settings.pluginsEnabled); verify(!b.settings.fullScreenSupportEnabled)
            compare(b.settings.unknownUrlSchemePolicy, WebEngineSettings.DisallowUnknownUrlSchemes)
            compare(String(b.url), "")                         // the seam: nothing loaded
        }
        function test_browserAgent_data() {
            const engine = " AppleWebKit/537.36 (KHTML, like Gecko) QtWebEngine/6.12.1 Chrome/140.0.0.0 Safari/537.36"
            const sent = " AppleWebKit/537.36 (KHTML, like Gecko) Chrome/140.0.0.0 Safari/537.36"
            return [{ tag: "macOS", system: "Macintosh; Intel Mac OS X 10_15_7", sends: "Macintosh; Intel Mac OS X 14_4" },
                    { tag: "Linux", system: "X11; Linux x86_64" }, { tag: "Windows", system: "Windows NT 10.0; Win64; x64" }]
                .map(d => ({ tag: d.tag, ua: "Mozilla/5.0 (" + d.system + ")" + engine, sent: "Mozilla/5.0 (" + (d.sends || d.system) + ")" + sent }))
        }
        function test_browserAgent(data) { compare(view.browserAgent(data.ua), data.sent) }
        function test_websiteCanvasInDarkTheme() {
            Style.reduceMotion = true
            const dark = Theme.dark
            try {
                verify(TestSeed.setTheme(true, 12))
                const url = TestSeed.servePage("<p>Plain page</p>")
                openPage(url)
                waitLoaded()
                compare(browserJs("document.body.innerText.trim()"), "Plain page")
                // A transparent page with default text relies on the browser's
                // white canvas. Only the rendered story uses the app backdrop.
                compare(view.browser.backgroundColor, Qt.rgba(1, 1, 1, 1))
                verify(TestSeed.setTheme(false, 12))
                compare(view.browser.backgroundColor, Qt.rgba(1, 1, 1, 1))
                compare(browserJs("document.URL"), url)
                view.closeBrowser()
                tryVerify(() => web().visible)
                compare(web().backgroundColor, Style.desktop.macOS ? Qt.rgba(0, 0, 0, 0) : Theme.background)
            } finally {
                TestSeed.setTheme(dark, 12)
            }
        }
        // A reply from the page can arrive after its view is gone, which crashed Rill.
        function test_websiteClosesWhileItLoads() {
            open(fixture("Closing", "", TestSeed.servePage("<p>Text</p>".repeat(50))))
            for (let i = 0; i < 40; ++i) {
                verify(view.openBrowser())
                tryVerify(() => view.browser !== null)
                wait(i * 3)
                view.closeBrowser()
            }
            wait(200)
            compare(view.browser, null)
        }
        function websiteStyles() {
            return [
                { tag: "none", style: "", color: "#ffffff" },
                { tag: "html", style: "html{background:#10202c}", color: "#10202c" },
                { tag: "body", style: "body{background:rgb(16 32 44)}", color: "#10202c" },
                { tag: "scheme", style: ":root{color-scheme:dark}", color: "#121212" },
                { tag: "shortbody", style: "html{background:#fff}body{background:#000}", color: "#ffffff" },
                { tag: "highbody", style: "html{background:#fff}body{background:#10202c;margin:0;min-height:100vh}", color: "#10202c" },
                { tag: "whitebody", style: "html{background:#000}body{background:#fff;margin:0;min-height:100vh}", color: "#ffffff" }
            ]
        }
        // The page's own background, as it is now and whatever the site itself writes to the console.
        function test_websiteBackgroundIsRead_data() { return websiteStyles() }
        function test_websiteBackgroundIsRead(data) {
            const reads = view.readsBackground
            view.readsBackground = true
            try {
                // It is read while Rill is the active application.
                readers.activate(root.Window.window)
                openPage(TestSeed.servePage("<!doctype html><style>" + data.style + "</style><p>Short</p>"))
                waitLoaded()
                const page = view.browser
                tryVerify(() => Qt.colorEqual(page.background, data.color))
                const colors = [], note = () => colors.push(String(page.background))
                page.backgroundChanged.connect(note)
                browserJs("console.log('rill background 1 2 3 255'); console.log('rill 1 2 3 255'); 1")
                wait(100)
                compare(colors, [])
                browserJs("document.documentElement.style.background = '#345678'; document.body.style.background = 'none'; 1")
                tryCompare(colors, "length", 1)
                compare(colors, ["#345678"])
            } finally { view.readsBackground = reads }
        }
        // The color read in a small view is the one the page then draws in the new part of a larger view.
        function test_websiteBackgroundIsThatOfTheNewPart_data() {
            const column = "html{background:#fff}body{background:#000;margin:auto;min-height:100vh;"
            const inverse = "html{background:#000}body{background:#fff;margin:0;min-height:100vh;"
            return websiteStyles().concat([
                { tag: "column", style: column + "max-width:300px}", color: "#ffffff" },
                { tag: "column that still fills the view", style: column + "max-width:640px}", color: "#ffffff" },
                { tag: "column a little narrower than the view", style: column + "max-width:498px}", color: "#ffffff" },
                { tag: "column a little wider than the view", style: column + "max-width:501px}", color: "#ffffff" },
                { tag: "column of a set width", style: column + "width:501px}", color: "#ffffff" },
                { tag: "column in percent", style: column + "max-width:80%}", color: "#ffffff" },
                { tag: "as wide as the view", style: inverse + "max-width:100vw}", color: "#ffffff" },
                { tag: "100 percent wide", style: inverse + "max-width:100%}", color: "#ffffff" },
                { tag: "very wide limit", style: inverse + "max-width:9999px}", color: "#ffffff" },
                { tag: "usual margin", style: "html{background:#000}body{background:#fff;min-height:100vh}", color: "#ffffff" },
                { tag: "more than the view", style: inverse + "}", color: "#ffffff", content: 450 },
                { tag: "in percent, more than the view", style: "html{background:#000;height:100%}body{background:#fff;margin:0;min-height:100%}", color: "#ffffff", content: 450 },
                { tag: "long", style: "html{background:#000}body{background:#fff;margin:0;height:9000px}", color: "#ffffff" },
                { tag: "ends soon", style: "html{background:#fff}body{background:#000;margin:0;height:calc(100vh + 60px)}", color: "#ffffff", fixed: true }
            ])
        }
        function test_websiteBackgroundIsThatOfTheNewPart(data) {
            const reads = view.readsBackground, width = root.width
            view.readsBackground = true
            try {
                readers.activate(root.Window.window)
                root.width = 500
                view.anchors.bottomMargin = 300
                openPage(TestSeed.servePage("<!doctype html><style>" + data.style + "</style><div style='height:" + (data.content || 0) + "px'></div>"))
                waitLoaded()
                const page = view.browser
                const fits = () => Math.abs(browserJs("innerHeight") - page.height) <= 1 && Math.abs(browserJs("innerWidth") - page.width) <= 1
                tryVerify(fits)
                // A body of a set height keeps it when the view grows, so it covers only the part beside it.
                if (data.fixed) browserJs("document.body.style.height = document.body.offsetHeight + 'px'; 1")
                tryVerify(() => Qt.colorEqual(page.background, data.color))
                const read = page.background, before = page.height
                root.width = 1000
                view.anchors.bottomMargin = 0
                tryVerify(fits)
                const inset = 24                               // off a scroll bar and the usual margin
                const right = page.mapToItem(null, page.width - inset, before / 2), bottom = page.mapToItem(null, inset, page.height - inset)
                if (!data.fixed) tryVerify(() => Qt.colorEqual(TestSeed.windowPixel(root.Window.window, right), read), 3000, "right " + TestSeed.windowPixel(root.Window.window, right))
                tryVerify(() => Qt.colorEqual(TestSeed.windowPixel(root.Window.window, bottom), read), 3000, "bottom " + TestSeed.windowPixel(root.Window.window, bottom))
            } finally { view.readsBackground = reads; view.anchors.bottomMargin = 0; root.width = width }
        }
        // By the time a page runs its first script, the page before it no longer counts.
        function test_websiteBackgroundIsNotThePreviousPages_data() {
            return [{ tag: "link", host: "127.0.0.1", link: true }, { tag: "link to another site", host: "other.localhost", link: true },
                    { tag: "next article", host: "127.0.0.1" }, { tag: "next article from another site", host: "other.localhost" }]
        }
        function test_websiteBackgroundIsNotThePreviousPages(data) {
            const reads = view.readsBackground
            view.readsBackground = true
            try {
                // The page is long enough for some time between its start and the first color of its own.
                const next = TestSeed.servePage("<!doctype html><script>console.log('started')</script><title>Next</title><style>html{background:#654321}</style>"
                                                + "<p>Text</p>".repeat(20000)).replace("127.0.0.1", data.host)
                openPage(TestSeed.servePage("<!doctype html><title>First</title><style>html{background:#102030}</style><a href='" + next + "'>Next</a>"))
                waitLoaded()
                const page = view.browser
                tryVerify(() => Qt.colorEqual(page.background, "#102030"))
                const colors = [], key = page.backgroundKey
                let atStart = ""
                page.backgroundChanged.connect(() => colors.push(String(page.background)))
                page.javaScriptConsoleMessage.connect((level, message) => { if (message === "started") atStart = String(page.background) })
                pageStatuses = []
                if (data.link) browserJs("document.querySelector('a').click(); 1")
                else view.articleId = fixture("Next", "", next)
                verify(view.browser === page)
                tryCompare(page, "title", "Next")
                compare(atStart, "#ffffff")
                waitLoaded()
                tryVerify(() => Qt.colorEqual(page.background, "#654321"))
                // An answer of the old process that comes only now.
                if (data.host !== "127.0.0.1") page.javaScriptConsoleMessage(WebEngineView.InfoMessageLevel, key + " 16 32 48 255", 1, "")
                wait(1200)                                     // with one more reading
                compare(colors, ["#ffffff", "#654321"])
            } finally { view.readsBackground = reads }
        }
        // As test_grownWebViewShowsThePane, but in the background of a page Rill does not style.
        function test_grownWebsiteShowsItsBackground_data() { return websiteStyles() }
        function test_grownWebsiteShowsItsBackground(data) {
            if (Qt.platform.os !== "osx") skip("Only AppKit resizes a window without Chromium drawing")
            try {
                view.anchors.bottomMargin = 300
                // The mark at the bottom of the view shows when Chromium has drawn the new part.
                openPage(TestSeed.servePage("<!doctype html><style>" + data.style + "i{position:fixed;bottom:0;left:0;width:40px;height:40px;background:#f0f}</style><p>Short</p>")
                                 .replace("127.0.0.1", data.tag + ".localhost"))
                waitLoaded()
                tryVerify(() => Math.abs(browserJs("innerHeight") - view.browser.height) <= 1)
                tryVerify(() => Qt.colorEqual(view.browser.background, data.color))
                wait(300)
                browserJs("addEventListener('resize', () => document.body.append(document.createElement('i'))); 1")
                const top = view.browser.mapToItem(view, 0, view.browser.height).y + 2
                view.anchors.bottomMargin = 0
                const added = view.mapToItem(null, 0, top, view.width, view.height - top)
                const others = () => TestSeed.otherPixels(root.Window.window, added, data.color)
                compare(others(), 0)
                tryVerify(() => others() > 0)
                // and it has drawn the same background
                const beside = view.mapToItem(null, 60, top, view.width - 60, view.height - top)
                compare(TestSeed.otherPixels(root.Window.window, beside, data.color), 0)
            } finally { view.anchors.bottomMargin = 0 }
        }
        function test_browserLoadsTheArticlePageAndScrolls() {
            Style.reduceMotion = true
            const second = TestSeed.servePage("<title>two</title><p>two</p>")
            const url = TestSeed.servePage('<title>one</title><a id="l" href="' + second + '">next</a><a id="f" href="file:///etc/hostname">file</a>' + "<p>line</p>".repeat(400))
            openPage(url)
            waitLoaded()
            compare(pageStatuses.indexOf(WebEngineView.LoadFailedStatus), -1)
            compare(browserJs("document.URL"), url)
            verify(!web().visible)
            const headline = findChild(view, "articleHeadline")
            compare(headline.text, "Page")
            verify(!headline.parent.visible)                   // the title/metadata header is hidden
            const ua = TestSeed.userAgents()
            verify(ua.length > 0)
            const sent = ua[ua.length - 1]
            verify(sent.indexOf("Rill") < 0 && sent.indexOf("QtWebEngine") < 0 && sent.indexOf("Chrome/") > 0, sent)
            verify(sent.indexOf("10_15_7") < 0, sent)
            compare(browserJs("navigator.userAgent"), sent)
            view.scrollLines(1)
            tryVerify(() => browserJs("document.scrollingElement.scrollTop") === view.lineStep, 3000)
            view.pageDown()
            tryVerify(() => browserJs("document.scrollingElement.scrollTop") > view.lineStep, 3000)
            browserJs("scrollTo(0, document.scrollingElement.scrollHeight); 1")
            view.pageDown(); wait(200)
            compare(endSpy.count, 0)                           // no next article from a live page
            // Only http(s) main-frame navigations: a file: link and a scripted file: load go nowhere.
            browserJs("document.getElementById('f').click(); 1", WebEngineScript.ApplicationWorld)
            browserJs("location.href = 'file:///etc/hostname'; 1")
            view.browser.url = "file:///etc/hostname"
            wait(500)
            compare(browserJs("document.URL"), url)
            browserJs("document.getElementById('l').click(); 1", WebEngineScript.ApplicationWorld)
            tryVerify(() => browserJs("document.URL") === second, 5000)
            compare(TestSeed.openedUrls(), [])
            view.toggleRead()                                  // the article's info re-read: the page stays
            wait(300)
            compare(browserJs("document.URL"), second)
        }
        // Off screen, on another workspace, Qt loses the picture of a page. Back on screen the page has to be
        // asked for a new one, or its place stays black. The article and a web page both, and nothing else changes.
        function test_pagesAreDrawnAgainWhenTheWindowIsBackOnScreen() {
            const window = root.Window.window
            const away = function(page, run, shown) {
                // A mark that a reload would lose, and a place in the page.
                run("window.mark = 'same page'; document.scrollingElement.scrollTop = 700; 1")
                const state = () => run("window.mark + ' at ' + document.scrollingElement.scrollTop")
                compare(state(), "same page at 700")
                const colors = [], note = function() { colors.push(String(page.backgroundColor)) }
                page.backgroundColorChanged.connect(note)
                try {
                    window.visible = false
                    wait(50)
                    compare(colors, [])
                    window.visible = true
                    tryVerify(() => colors.length === 2, 2000)
                    verify(colors[0] !== shown)
                    compare(colors[1], shown)
                } finally {
                    page.backgroundColorChanged.disconnect(note)
                }
                wait(100)
                compare(state(), "same page at 700")
            }
            open(fixture("Away", paragraphs(), "https://example.test/away"))
            away(web(), appJs, String(Style.desktop.macOS ? Qt.rgba(0, 0, 0, 0) : Theme.background))
            openPage(TestSeed.servePage("<title>live</title>" + paragraphs()))
            waitLoaded()
            away(view.browser, browserJs, "#ffffff")
        }
        // Chromium kills a renderer when one of its internal checks fails; the pane then says so and
        // a click reloads, instead of sitting blank.
        function test_rendererCrashShowsAMessageAndReloads() {
            open(fixture("Crashy", "<p>body</p>", "https://example.test/crashy"))
            const msg = () => find(view, o => o.objectName === "rendererStopped" && o.visible)
            verify(!msg())
            web().renderProcessTerminated(WebEngineView.CrashedTerminationStatus, 11)
            tryVerify(() => msg())
            statuses = []
            mouseClick(msg())
            tryVerify(() => statuses.indexOf(WebEngineView.LoadSucceededStatus) >= 0, 15000)
            verify(!msg())
            web().renderProcessTerminated(WebEngineView.NormalTerminationStatus, 0)   // a normal exit is not a crash
            wait(50); verify(!msg())
        }
        // A renderer that dies while a restyle settles answers no poll: the snapshot goes at once,
        // not after the 3 s give-up.
        function test_rendererCrashDuringRestyleDropsTheSnapshot() {
            Style.reduceMotion = false
            open(fixture("Crash restyle", paragraphs(), "https://example.test/crash-restyle"))
            let crashedAt = -1, settlingAfter = "unset"
            const crash = function() {
                if (view.settling === null || crashedAt >= 0) return
                crashedAt = snapshot().opacity
                web().renderProcessTerminated(WebEngineView.CrashedTerminationStatus, 11)
                settlingAfter = view.settling
            }
            view.settlingChanged.connect(crash)
            try {
                App.settings.readingLineHeight = 180
                tryVerify(() => crashedAt >= 0, 3000)
                compare(crashedAt, 1)
                compare(settlingAfter, null)                    // ended at the crash, not by a later poll
                tryCompare(snapshot(), "opacity", 0, 600)        // (the real renderer lives on and loads the restyle)
            } finally {
                view.settlingChanged.disconnect(crash)
            }
        }
        function test_browserRendererCrashShowsAMessageAndReloads() {
            const url = TestSeed.servePage("<title>live</title><p>live</p>")
            openPage(url)
            waitLoaded()
            const msg = () => find(view, o => o.objectName === "pageStopped" && o.visible)
            verify(!msg())
            view.browser.renderProcessTerminated(WebEngineView.KilledTerminationStatus, 9)
            tryVerify(() => msg())
            pageStatuses = []
            mouseClick(msg())
            waitLoaded()
            verify(!msg())
            compare(browserJs("document.URL"), url)
        }
        // Embedded players in feed HTML are cross-site iframes too: a click in one has to reach it.
        function test_renderedArticleClicksReachFrames() {
            const next = TestSeed.servePage("<p>played</p>").replace("127.0.0.1", "localhost")
            const frame = TestSeed.servePage('<body style="margin:0"><button style="width:300px;height:150px" onclick="location.href=\'' + next + '\'">play</button>').replace("127.0.0.1", "localhost")
            open(fixture("Player", '<iframe src="' + frame + '" style="border:0;width:300px;height:150px"></iframe>', "https://example.test/player"))
            tryVerify(() => TestSeed.userAgents().length > 0, 5000)
            wait(800)                                           // the frame loads and paints
            const before = TestSeed.userAgents().length
            const pos = appJs("(function(){const r=document.querySelector('iframe').getBoundingClientRect();return [r.left+r.width/2, r.top+r.height/2]})()")
            mouseClick(web(), pos[0], pos[1])
            tryVerify(() => TestSeed.userAgents().length > before, 5000)
        }
        // Cookie-consent popups are often a cross-site iframe: Chromium ignores clicks in it while
        // the page can't take focus. Here a button in a frame from localhost (another site than
        // 127.0.0.1) reports its click to the page.
        function test_browserClicksReachCrossSiteFrames() {
            Style.reduceMotion = true
            const frame = TestSeed.servePage('<button id="b" style="position:fixed;left:0;top:0;width:200px;height:120px" onclick="parent.postMessage(\'clicked\', \'*\')">OK</button>').replace("127.0.0.1", "localhost")
            const url = TestSeed.servePage('<title>waiting</title><body style="margin:0"><iframe src="' + frame + '" style="border:0;width:300px;height:200px"></iframe>'
                                           + '<script>addEventListener("message", e => { document.title = e.data })</script>')
            openPage(url)
            waitLoaded()
            tryVerify(() => browserJs("document.querySelector('iframe').contentWindow && 1") === 1, 5000)
            wait(500)                                           // the frame paints
            mouseClick(view.browser, 100, 60)
            tryVerify(() => view.browser.title === "clicked", 5000)
        }
        function test_browserFollowsTheArticleAndUnloadsOnClose() {
            const a = TestSeed.servePage("<p>a</p>"), b = TestSeed.servePage("<p>b</p>")
            openPage(a)
            waitLoaded()
            const other = TestSeed.addArticle("Other page", "", b)
            view.articleId = other
            verify(view.browserOpen); compare(view.browserUrl, b)
            tryVerify(() => browserJs("document.URL") === b, 5000)
            const none = TestSeed.addArticle("No page", "<p>x</p>", "")
            view.articleId = none
            verify(view.browserOpen); compare(view.browser, null)
            verify(find(view, o => o.text === "This article has no web page" && o.visible))
            view.articleId = other
            tryVerify(() => view.browser !== null)
            view.closeBrowser()
            verify(!view.browserOpen); compare(view.browser, null)   // unloaded, so audio and video stop
            verify(web().visible)
        }
        // A closed page is gone only in the next turn of the event loop. Qt crashes when a callback gets its reply before.
        function test_pageClosesWithAReplyOnItsWay_data() {
            const close = () => view.closeBrowser(), next = () => { view.articleId = TestSeed.addArticle("No page", "<p>x</p>", "") }
            return [{ tag: "Space", act: () => view.pageDown(), close: close },
                    { tag: "Space, next article", act: () => view.pageDown(), close: next },
                    { tag: "Shift+Space", act: () => view.pageUp(), close: close },
                    { tag: "Down", act: () => view.scrollLines(1), close: close },
                    { tag: "Undo", act: () => view.browser.undo(), close: close }]
        }
        function test_pageClosesWithAReplyOnItsWay(data) {
            openPage(TestSeed.servePage('<body style="height:5000px">'))
            waitLoaded()
            data.act()
            const end = Date.now() + 200
            while (Date.now() < end) {}                         // the page answers, but Rill is busy
            data.close()
            compare(view.browser, null)
            wait(200)
        }
        function test_websiteDefaultIsolatedAcrossSelections() {
            App.settings.remoteImages = false
            const offline = fixture("Old", "<p>Old</p>", TestSeed.closedUrl())
            const live = fixture("Live", images("hidden"), TestSeed.servePage('<img src="/images/live">'))
            const next = fixture("Feed", images("next"), TestSeed.servePage('<img src="/images/unwanted">'))
            const start = TestSeed.imageRequests().length
            App.openFeedMenuAction(fixtureFeed, "reading:website")
            view.articleId = offline
            view.articleId = live
            tryVerify(() => TestSeed.imageRequests().slice(start).includes("/images/live"))
            verify(view.browserOpen && view.browser.profile !== web().profile)
            App.openFeedMenuAction(fixtureFeed, "reading:feed")
            open(next)
            verify(!view.browserOpen && !view.imagesOnce)
            compare(TestSeed.imageRequests().slice(start), ["/images/live"])
        }
        function test_changedDefaultDuringExtraction_data() {
            return [{tag: "success", ok: true, stay: false}, {tag: "failure", ok: false, stay: false},
                    {tag: "stay-success", ok: true, stay: true}, {tag: "stay-failure", ok: false, stay: true}]
        }
        // The new default wins whether the reader leaves and returns or stays on the story.
        function test_changedDefaultDuringExtraction(data) {
            const id = fixture("Pending", "<p>Original</p>", "http://127.0.0.1/held/changed")
            App.openFeedMenuAction(fixtureFeed, "reading:reader")
            view.articleId = id
            verify(view.readerLoading)
            if (!data.stay) view.articleId = 0
            App.openFeedMenuAction(fixtureFeed, "reading:feed")
            if (!data.stay) view.articleId = id
            verify(!view.readerLoading)                  // T is available again at once
            verify(TestSeed.releaseReader(data.ok, "<p>Cached</p>"))
            verify(!view.readerView && !view.readerLoading)
            compare(view.displayedContent.body, "<p>Original</p>")
            compare(toastSpy.count, 0)
            compare(App.hasReaderHtml(id), data.ok)
        }
        // T after the default left Reader claims the extraction that is still running.
        function test_toggleAfterDefaultChangeAdoptsExtraction() {
            const id = fixture("Claimed", "<p>Original</p>", "http://127.0.0.1/held/claimed")
            App.openFeedMenuAction(fixtureFeed, "reading:reader")
            view.articleId = id
            App.openFeedMenuAction(fixtureFeed, "reading:feed")
            verify(!view.readerLoading)
            view.toggleReader()
            verify(view.readerLoading)
            verify(TestSeed.releaseReader(true, "<p>Cached</p>"))
            tryVerify(() => view.readerView && !view.readerLoading)
        }
        function test_websiteRefreshLosesLink() {
            view.browserLoads = false
            const id = fixture("Updated", "<p>Original</p>", TestSeed.servePage("Live"))
            App.openFeedMenuAction(fixtureFeed, "reading:website")
            view.articleId = id
            verify(view.browserOpen)
            compare(fixture("Updated", "<p>Updated</p>", ""), id)
            view.reload()
            verify(!view.browserOpen)
            verify(web().visible)
            view.articleId = fixture("Malformed", "<p>No host</p>", "https://")
            verify(!view.browserOpen)
        }
        function test_websiteDefaultFallsBack() {
            const offline = fixture("Offline", "<p>Fallback</p>", TestSeed.closedUrl())
            const missing = fixture("Missing", "<p>No link</p>", "")
            App.openFeedMenuAction(fixtureFeed, "reading:website")
            view.articleId = offline
            verify(view.browserOpen)
            tryVerify(() => !view.browserOpen, 15000)
            compare(toastSpy.count, 1)
            compare(toastSpy.signalArguments[0][0], "Could not load website. Showing feed text.")
            compare(view.displayedContent.body, "<p>Fallback</p>")
            view.articleId = missing
            verify(!view.browserOpen)
            compare(view.displayedContent.body, "<p>No link</p>")
            compare(App.feedDetails(fixtureFeed).readingMode, "website")
        }
        // An HTTP error status still renders the site's page, and only the first load can fall back:
        // a failed navigation inside a loaded page shows the pane's message, as for Right.
        function test_websiteDefaultKeepsRenderedPages_data() {
            return [{tag: "ok", suffix: ""}, {tag: "http-error", suffix: "-missing"}]   // 200, or 404 with a body
        }
        function test_websiteDefaultKeepsRenderedPages(data) {
            const url = TestSeed.servePage("<p>Live</p>") + data.suffix
            const id = fixture("Status", "<p>Feed</p>", url)
            App.openFeedMenuAction(fixtureFeed, "reading:website")
            view.articleId = id
            // WebEngine can clear `loading` before it reports the finished load. Wait until the
            // view has handled that report, or a later failure still counts as the first load.
            tryVerify(() => view.browser !== null && view.browser.url.toString() === url && !view.browser.loading
                            && !view.websiteFallback, 15000)
            verify(view.browserOpen && !view.browserFailed)
            view.browser.url = TestSeed.closedUrl()
            tryVerify(() => view.browserFailed, 15000)
            verify(view.browserOpen)
            compare(toastSpy.count, 0)
        }
        function test_browserLoadFailureShowsAMessage() {
            openPage(TestSeed.closedUrl())
            tryVerify(() => view.browserFailed, 15000)
            verify(find(view, o => typeof o.text === "string" && o.text.indexOf("press V to open it in the browser") >= 0 && o.text.indexOf("page") >= 0 && o.visible))
            view.closeBrowser()
            verify(!view.browserFailed)
        }
        // T closes the page and shows the Reader View instead.
        function test_readerViewClosesTheBrowser() {
            view.browserLoads = false
            open(fixture("Reader", "<p>x</p>", "https://example.test/reader"))
            verify(view.openBrowser())
            view.toggleReader()
            verify(!view.browserOpen)
            verify(view.readerLoading || toastSpy.count > 0 || view.readerView)
        }
        // A target=_blank link or a middle click goes to the system browser; a scripted popup
        // (no user gesture, or a sized popup window) goes nowhere.
        function test_browserNewWindows() {
            view.openNewWindow("https://example.test/tab", WebEngineNewWindowRequest.InNewTab, true)
            view.openNewWindow("https://example.test/bg", WebEngineNewWindowRequest.InNewBackgroundTab, true)
            view.openNewWindow("https://example.test/popup", WebEngineNewWindowRequest.InNewDialog, true)
            view.openNewWindow("https://example.test/script", WebEngineNewWindowRequest.InNewTab, false)
            view.openNewWindow("file:///etc/hostname", WebEngineNewWindowRequest.InNewTab, true)
            compare(TestSeed.openedUrls(), ["https://example.test/tab", "https://example.test/bg"])
        }
    }
}
