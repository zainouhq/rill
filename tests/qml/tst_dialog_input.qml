import QtQuick
import QtTest
import Rill

// Dialog input: modal clicks, single submit, slide-in, Tab order, URL validation, FreshRSS session handling.
Item {
    id: root
    width: 800; height: 600

    property int underTaps: 0
    property int underWheels: 0
    // Stands in for the panes behind a dialog.
    Rectangle {
        anchors.fill: parent; color: "gray"
        TapHandler { acceptedButtons: Qt.LeftButton | Qt.RightButton; onTapped: root.underTaps++ }
        WheelHandler { onWheel: root.underWheels++ }
    }
    TextInput { id: outside; width: 100; height: 20; activeFocusOnTab: true }   // a tab stop behind the modal

    ConfirmDialog { id: confirm; message: "Sure?" }
    AccountDialog { id: fresh; provider: "freshrss" }
    AccountDialog { id: mini; provider: "miniflux" }
    AddUrlDialog { id: addUrl }
    AddFeedDialog { id: addFeed }
    SignalSpy { id: acceptedSpy; target: confirm; signalName: "accepted" }
    SignalSpy { id: closedSpy; target: confirm; signalName: "closed" }
    SignalSpy { id: subscriptionFailures; target: App; signalName: "feedSubscriptionFailed" }
    SignalSpy { id: toastSpy; target: App; signalName: "toast" }
    SignalSpy { id: failedSpy; target: App; signalName: "accountSetupFailed" }
    SignalSpy { id: freshSaved; target: App; signalName: "accountSetupSucceeded" }
    SignalSpy { id: miniResult; target: App; signalName: "minifluxSetupFinished" }

    function find(it, pred) {
        if (pred(it)) return it
        for (let i = 0; i < it.children.length; ++i) { const r = find(it.children[i], pred); if (r) return r }
        return null
    }
    function cardOf(dlg) { return find(dlg, c => c.parent === dlg && c.width > 0 && c.width < dlg.width) }
    function button(dlg, label) { return find(dlg, c => c.label === label) }
    function field(dlg, placeholder) { return find(dlg, c => c.placeholder === placeholder) }
    function errorText(dlg) { return find(dlg, c => c.objectName === "dialogFeedback").text }
    function localAccountId() {
        for (let i = 0; i < App.accounts.rowCount(); ++i)
            if (App.accounts.data(App.accounts.index(i, 0), Qt.UserRole + 3) === "local") return App.accounts.data(App.accounts.index(i, 0), Qt.UserRole + 1)
        return 0
    }

    TestCase {
        id: tc
        name: "DialogInput"
        when: windowShown
        ReaderWindows { id: readers; testCase: tc }
        function initTestCase() {
            if (Qt.platform.os === "osx") readers.activate(root.Window.window)
        }

        function init() { Style.reduceMotion = false; acceptedSpy.clear(); closedSpy.clear(); toastSpy.clear(); failedSpy.clear(); root.underTaps = 0; root.underWheels = 0 }
        function cleanup() {
            for (const d of [confirm, fresh, mini, addUrl, addFeed]) d.close()
            tryVerify(() => !confirm.visible && !fresh.visible && !mini.visible && !addUrl.visible && !addFeed.visible, 2000)
        }

        function test_subscriptionAccount_data() {
            return test_compactChooserFollowsSelectionAndCancelsOnEdit_data()
        }
        function test_subscriptionAccount(data) {
            const account = TestSeed.addRemoteAccount(false, true)
            const unsupported = TestSeed.addRemoteAccount()
            const w = root.width
            try {
                verify(TestSeed.setTheme(data.dark, data.size))
                root.width = 360
                addFeed.show()
                const destination = findChild(addFeed, "subscriptionAccount")
                compare(destination.count, 2)
                compare(destination.currentValue, localAccountId())
                destination.forceActiveFocus()
                keyClick(Qt.Key_Down)
                tryCompare(destination, "currentValue", account)
                addFeed.close()
                addFeed.show()
                compare(destination.currentValue, localAccountId())
            } finally {
                root.width = w
                TestSeed.removeAccount(account)
                TestSeed.removeAccount(unsupported)
                TestSeed.setTheme(true, 12)
            }
        }

        function test_footerGrowsAndShrinksWithTheText() {
            try {
                root.width = 480
                root.height = 400
                verify(TestSeed.setTheme(true, 12))
                const cancel = root.button(fresh, "Cancel (Esc)")
                const signIn = root.button(fresh, "Test connection")
                const initial = signIn.width
                for (const size of [20, 9, 12]) {
                    verify(TestSeed.setTheme(true, size))
                    fresh.show()
                    tryCompare(fresh, "opacity", 1)
                    const left = root.find(cancel, c => c.text === "Cancel")
                    const right = root.find(signIn, c => c.text === "Test")
                    verify(left.contentWidth <= cancel.width && right.contentWidth <= signIn.width)
                    verify(left.mapToItem(right, left.contentWidth, 0).x < 0)
                    if (size === 9) verify(signIn.width < initial)
                    if (size === 12) compare(signIn.width, initial)
                    keyClick(Qt.Key_Escape)
                    tryVerify(() => !fresh.visible)
                }
            } finally {
                root.width = 800
                root.height = 600
                TestSeed.setTheme(true, 12)
            }
        }
        function test_backdropClosesAndSwallowsInput() {
            confirm.show(); tryCompare(confirm, "opacity", 1)
            mouseClick(root, 5, 300)
            verify(!confirm.open)
            mouseClick(root, 5, 300, Qt.RightButton)            // still fading out: swallowed too
            mouseWheel(root, 5, 300, 0, -120)
            compare(root.underTaps, 0); compare(root.underWheels, 0)
            tryVerify(() => !confirm.visible)
            mouseClick(root, 5, 300); compare(root.underTaps, 1)  // the detector itself works once the dialog is gone
        }
        function test_cardClickKeepsDialogOpen() {
            confirm.show(); tryCompare(confirm, "opacity", 1)
            const card = cardOf(confirm)
            mouseClick(card, 10, card.height - 8)
            mouseClick(card, 10, card.height - 8, Qt.RightButton)
            mouseWheel(card, 10, card.height - 8, 0, -120)
            verify(confirm.open)
            mouseClick(button(confirm, "Cancel (Esc)"))
            verify(!confirm.open)
            compare(root.underTaps, 0); compare(root.underWheels, 0)
        }
        function test_doubleClickConfirmAcceptsOnce() {
            confirm.show(); tryCompare(confirm, "opacity", 1)
            const ok = button(confirm, "Confirm (Enter)")
            mouseClick(ok); mouseClick(ok)
            compare(acceptedSpy.count, 1); compare(closedSpy.count, 1)
            compare(root.underTaps, 0)
        }
        function test_returnDuringFadeOutAcceptsOnce() {
            confirm.show(); verify(confirm.activeFocus)
            // The Enter used to request the confirmation may still be down.
            verify(TestSeed.repeatKey(Qt.Key_Return))
            verify(TestSeed.repeatKey(Qt.Key_Enter))
            verify(confirm.open)
            compare(acceptedSpy.count, 0)
            keyClick(Qt.Key_Return); keyClick(Qt.Key_Return)
            compare(acceptedSpy.count, 1)
            confirm.close(); compare(closedSpy.count, 1)        // close() on a closed dialog doesn't emit again
        }
        function test_cardSlidesIn() {
            const card = cardOf(confirm), t = card.transform[0]
            verify(t); compare(t.y, 12)
            confirm.show()
            const seen = []
            for (let i = 0; i < 12; ++i) { seen.push(t.y); wait(16) }
            verify(seen.some(y => y > 0 && y < 12), JSON.stringify(seen))
            tryCompare(t, "y", 0)
            verify(Math.abs(card.y - (confirm.height - card.height) / 2) <= 0.5) // anchors snap to whole pixels
        }
        function test_tabCyclesInsideDialog() {
            fresh.accountId = 0; fresh.show()
            const f = ["Account name", "Server URL", "Username or email", "API password"].map(p => field(fresh, p))
            const cancel = button(fresh, "Cancel (Esc)"), signIn = button(fresh, "Test connection")
            verify(f[1].inputFocused)
            keyClick(Qt.Key_Tab); verify(f[2].inputFocused)
            keyClick(Qt.Key_Tab); verify(f[3].inputFocused)
            keyClick(Qt.Key_Tab); verify(cancel.activeFocus)
            keyClick(Qt.Key_Tab); verify(button(fresh, "Back").activeFocus)
            keyClick(Qt.Key_Tab); verify(signIn.activeFocus)
            keyClick(Qt.Key_Tab); verify(f[0].inputFocused)          // wraps instead of leaving the modal
            keyClick(Qt.Key_Backtab); verify(signIn.activeFocus)
            keyClick(Qt.Key_Tab, Qt.ShiftModifier); verify(button(fresh, "Back").activeFocus)
            keyClick(Qt.Key_Tab, Qt.ShiftModifier); verify(cancel.activeFocus)
            verify(!outside.activeFocus)
            keyClick(Qt.Key_Space); verify(!fresh.open)               // Space activates the focused button
        }
        function test_tabSkipsDisabledFields() {
            fresh.accountId = localAccountId(); verify(fresh.accountId > 0)
            fresh.show(); verify(fresh.open)
            const password = field(fresh, "API password"), cancel = button(fresh, "Cancel (Esc)"), signIn = button(fresh, "Sign in (Enter)")
            verify(password.inputFocused)
            keyClick(Qt.Key_Tab); verify(cancel.activeFocus)
            keyClick(Qt.Key_Tab); verify(signIn.activeFocus)
            keyClick(Qt.Key_Tab); verify(password.inputFocused)
            fresh.accountId = 0
        }
        function test_reloginForRemovedAccountCloses() {
            fresh.accountId = 987654; fresh.show()
            verify(!fresh.open); compare(toastSpy.count, 1)
            fresh.accountId = 0
        }
        function test_duplicateActions() {
            for (const dialog of [fresh, mini]) {
                const id = TestSeed.addRemoteAccount(false, true, dialog.provider)
                const secret = field(dialog, dialog === fresh ? "API password" : "API key")
                try {
                    for (const action of ["View account", "Sign in again"]) {
                        dialog.accountId = 0
                        dialog.show()
                        secret.text = "private"
                        dialog.busy = true
                        App.accountAlreadyConnected(dialog.provider, id)
                        compare(dialog.title, "This account is already connected")
                        compare(secret.text, "")
                        verify(button(dialog, action).visible)
                        button(dialog, action).clicked()
                        if (action === "View account") verify(!dialog.open)
                        else {
                            verify(dialog.open)
                            compare(dialog.accountId, id)
                            compare(dialog.duplicateId, 0)
                            compare(secret.text, "")
                        }
                    }
                } finally {
                    dialog.close()
                    dialog.accountId = 0
                    TestSeed.removeAccount(id)
                }
            }
        }
        function test_staleSignInResultIgnored() {
            fresh.accountId = 0; fresh.show()
            const server = field(fresh, "Server URL"), email = field(fresh, "Username or email"), password = field(fresh, "API password")
            server.text = "http://127.0.0.1:9"; email.text = "u"; password.text = "p"
            fresh.submit(); verify(fresh.busy)
            fresh.close(); compare(password.text, "")
            fresh.show(); verify(!fresh.busy)
            server.text = "http://127.0.0.1:9"; email.text = "u"; password.text = "p"
            fresh.submit(); verify(fresh.busy)
            tryVerify(() => !fresh.busy, 25000)
            compare(failedSpy.count, 1)
            verify(fresh.open); verify(errorText(fresh) !== "")
            fresh.close(); fresh.show()
            compare(errorText(fresh), ""); compare(password.text, "")  // no stale error or password on reopen
        }
        function test_accountFeedbackContrast_data() {
            return [{tag: "FreshRSS", dialog: fresh}, {tag: "Miniflux", dialog: mini}]
        }
        function test_accountFeedbackContrast(data) {
            const dialog = data.dialog
            const dark = Theme.dark
            try {
                Style.reduceMotion = true
                dialog.show()
                let expected
                if (dialog === fresh) {
                    keyClick(Qt.Key_Return)
                    expected = "Enter your API password."
                } else {
                    miniResult.clear()
                    root.field(mini, "Server URL").text = "://"
                    root.field(mini, "API key").text = "example"
                    mini.submit()
                    tryCompare(miniResult, "count", 1)
                    expected = miniResult.signalArguments[0][0]
                }
                verify(expected.length > 0)
                const error = root.find(dialog, c => c.text === expected)
                const hint = root.find(dialog, c => typeof c.text === "string" && c.text.startsWith(
                                       dialog === fresh ? "In FreshRSS" : "In Miniflux"))
                verify(error && hint)
                // Change to Flexoki Light while the error is on the screen.
                const palette = 'background = "#fffcf0"\nforeground = "#100f0f"\ndark_background = "#f2efe4"\n'
                              + 'dark_foreground = "#878580"\ncolor1 = "#d14d41"\n'
                verify(TestSeed.writeTempFile("colors.toml", palette).length > 0)
                verify(TestSeed.setTheme(false, 20))
                const bg = Style.luminance(root.cardOf(dialog).color)
                for (const label of [error, hint]) {
                    const fg = Style.luminance(label.color)
                    const ratio = (Math.max(bg, fg) + 0.05) / (Math.min(bg, fg) + 0.05)
                    verify(ratio >= 4.5, label.text + " contrast " + ratio)
                }
                compare(error.text, expected)
                verify(dialog.activeFocus)
                // A generated palette may also need the bright fallback for a selected action.
                const solarized = 'background = "#fdf6e3"\nforeground = "#657b83"\naccent = "#268bd2"\n'
                verify(TestSeed.writeTempFile("colors.toml", solarized).length > 0)
                verify(TestSeed.setTheme(false, 12))
                const primary = root.find(dialog, c => c.active === true && c.glyph)
                const title = root.find(primary, c => c.text === primary.glyph)
                compare(title.color, Style.activeButtonText(root.cardOf(dialog).color))
            } finally {
                dialog.close()
                TestSeed.clearDesktopLibrary(0, dark)
            }
        }
        function test_rejectedRetry_data() {
            return test_accountFeedbackContrast_data()
        }
        function test_rejectedRetry(data) {
            const d = data.dialog
            const isFresh = d === fresh
            const count = App.accounts.rowCount()
            const secret = field(d, isFresh ? "API password" : "API key")
            const server = field(d, "Server URL")
            const name = field(d, "Account name")
            freshSaved.clear()
            miniResult.clear()
            const url = TestSeed.loginServer(isFresh)
            const fill = () => {
                server.text = url
                name.text = "Work"
                if (isFresh) field(d, "Username or email").text = "reader"
                secret.text = "synthetic-secret"
                secret.focusInput()
            }
            try {
                Style.reduceMotion = true
                verify(TestSeed.setTheme(true, 20))
                root.width = 480
                root.height = 400
                d.show()
                fill()
                secret.text = "corrected"
                keyClick(Qt.Key_Return)
                verify(d.busy)
                verify(!secret.enabled)
                keyClick(Qt.Key_Return)
                tryVerify(() => TestSeed.pendingLogins() === 1)
                d.close()
                d.show()
                fill()
                keyClick(Qt.Key_Return)
                TestSeed.releaseLogins()
                for (const again of [false, true]) {
                    if (again) {
                        d.accountId = TestSeed.loginId(d.provider)
                        verify(d.accountId > 0)
                        d.show()
                        secret.text = "synthetic-secret"
                        keyClick(Qt.Key_Return)
                    }
                    tryVerify(() => !d.busy)
                    verify(d.open)
                    compare(App.accounts.rowCount(), count + Number(again))
                    compare(secret.text, "")
                    compare(name.text, "Work")
                    compare(server.text, url)
                    verify(secret.inputFocused)
                    const error = findChild(d, "dialogFeedback")
                    verify(error.text.includes(secret.placeholder), error.text)
                    compare(secret.feedback, error.text)
                    verify(!error.text.includes("synthetic-secret"))
                    const area = findChild(d, "dialogContent")
                    tryVerify(() => secret.mapToItem(area, 0, 0).y >= 0
                              && secret.mapToItem(area, 0, secret.height).y <= area.height)
                    d.scrollToTop()
                    keyClick(Qt.Key_Tab)
                    wait(100)
                    verify(error.mapToItem(area, 0, 0).y >= area.height)
                    verify(error.mapToItem(d, 0, error.height).y <= d.height)
                    secret.focusInput()
                    secret.text = "corrected"
                    if (!again) {
                        for (const input of [name, server, secret]) {
                            keyClick(Qt.Key_Return)
                            tryVerify(() => !d.busy)
                            verify(d.open && d.feedback.includes("Connected"))
                            compare(TestSeed.loginId(d.provider), 0)
                            const original = input.text
                            input.text += "x"
                            compare(d.feedback, "")
                            input.text = original
                            compare(d.feedback, "")
                        }
                        keyClick(Qt.Key_Return)
                        tryVerify(() => !d.busy && d.feedback.includes("Connected"))
                        compare(TestSeed.loginId(d.provider), 0)
                    }
                    keyClick(Qt.Key_Return)
                    tryVerify(() => !d.open)
                    compare(App.accounts.rowCount(), count + 1)
                    if (isFresh) compare(freshSaved.count, again ? 2 : 1)
                    else {
                        compare(miniResult.count, again ? 8 : 6)
                        compare(miniResult.signalArguments[miniResult.count - 1][0], "")
                    }
                }
            } finally {
                d.close()
                TestSeed.releaseLogins()
                const id = TestSeed.loginId(d.provider)
                if (id) TestSeed.removeAccount(id)
                d.accountId = 0
                root.width = 800
                root.height = 600
                TestSeed.setTheme(true, 12)
            }
        }
        function test_signInFocusFollowsCorrection() {
            try {
                verify(TestSeed.setTheme(false, 20))
                root.width = 480
                root.height = 400
                fresh.accountId = 0
                fresh.show()
                const password = root.field(fresh, "API password")
                const area = findChild(fresh, "dialogContent")
                const error = findChild(fresh, "dialogFeedback")
                const inView = field => field.inputFocused && field.mapToItem(area, 0, 0).y >= 0
                               && field.mapToItem(area, 0, field.height).y <= area.height
                               && error.visible && field.feedback === error.text
                const server = root.field(fresh, "Server URL")
                server.text = TestSeed.closedUrl()
                root.field(fresh, "Username or email").text = "test"
                keyClick(Qt.Key_Backtab)
                keyClick(Qt.Key_Backtab)
                verify(root.button(fresh, "Test connection").activeFocus)
                keyClick(Qt.Key_Return)
                tryVerify(() => inView(password))
                compare(failedSpy.count, 0)
                keyClick("p")
                compare(error.text, "")
                keyClick(Qt.Key_Return)
                tryCompare(failedSpy, "count", 1)
                tryVerify(() => inView(server))
                verify(error.text.includes("connect"))
                keyClick(Qt.Key_Escape)
                verify(!fresh.open)
            } finally {
                fresh.close()
                root.width = 800
                root.height = 600
                TestSeed.setTheme(true, 12)
            }
        }
        function test_invalidReadLaterUrlKeepsDialogOpen() {
            addUrl.show()
            const u = field(addUrl, "https://…")
            verify(u.inputFocused)
            u.text = "javascript:void(0)"; keyClick(Qt.Key_Return)
            verify(addUrl.open); compare(u.text, "javascript:void(0)")
            compare(errorText(addUrl), toastSpy.signalArguments[toastSpy.count - 1][0])   // the reason App gave
            keyClick("x"); compare(errorText(addUrl), "")
            addUrl.close(); addUrl.show(); compare(u.text, ""); compare(errorText(addUrl), "")
        }
        function test_websiteWithoutFeedsAllowsManualRetry() {
            addFeed.show()
            const u = field(addFeed, "Website or feed URL")
            const page = TestSeed.servePage("<html><head><title>News</title></head></html>")
            u.text = page
            keyClick(Qt.Key_Return)
            tryVerify(() => !addFeed.open || errorText(addFeed) !== "")
            compare(addFeed.open, true)
            compare(u.text, page)
            verify(errorText(addFeed).includes("feed URL"))
            compare(TestSeed.localFeedId(page), 0)
            const rss = TestSeed.servePage("<rss><channel><title>Daily</title></channel></rss>")
            u.text = rss
            keyClick(Qt.Key_Return)
            tryCompare(addFeed, "open", false)
            const id = TestSeed.localFeedId(rss)
            verify(id > 0)
            TestSeed.removeFeed(id)
            compare(TestSeed.localFeedId(rss), 0)
        }
        function test_heldEnterDoesNotRepeatSubmission() {
            addFeed.show()
            const input = field(addFeed, "Website or feed URL")
            input.text = "javascript:void(0)"
            subscriptionFailures.clear()
            keyClick(Qt.Key_Return)
            compare(subscriptionFailures.count, 1)
            for (const control of [input, field(addFeed, "Title (optional)"), button(addFeed, "Add (Enter)")]) {
                if (control.focusInput) control.focusInput()
                else control.forceActiveFocus()
                verify(TestSeed.repeatKey(Qt.Key_Return))
                verify(TestSeed.repeatKey(Qt.Key_Enter))
                compare(subscriptionFailures.count, 1)
            }
            keyClick(Qt.Key_Return)
            compare(subscriptionFailures.count, 2)
        }
        function test_choiceTitleFallback_data() {
            return [{tag: "advertised", feed: "", manual: "", expected: "Daily & more"},
                    {tag: "published", feed: "Published", manual: "", expected: "Published"},
                    {tag: "manual", feed: "Published", manual: " Custom ", expected: "Custom"}]
        }
        function test_choiceTitleFallback(data) {
            const feed = TestSeed.servePage("<rss><channel><title>" + data.feed + "</title></channel></rss>")
            const site = TestSeed.servePage('<link rel="alternate" type="application/rss+xml" title="Daily &amp; more" href="' + feed + '">')
            App.handleInstanceMessage("subscribe " + site)
            const list = findChild(addFeed, "feedChoices")
            tryCompare(list, "activeFocus", true)
            const name = field(addFeed, "Title (optional)")
            keyClick(Qt.Key_Backtab)
            tryCompare(name, "inputFocused", true)
            name.text = data.manual
            keyClick(Qt.Key_Tab)
            tryCompare(list, "activeFocus", true)
            keyClick(Qt.Key_Return)
            tryCompare(addFeed, "open", false)
            const id = TestSeed.localFeedId(feed)
            verify(id > 0)
            try { compare(TestSeed.feedTitle(id), data.expected) }
            finally { TestSeed.removeFeed(id) }
        }
        function test_forwardedCredentialsStayOutOfField() {
            const feed = TestSeed.servePage("<rss><channel/></rss>")
            const privateUrl = feed.replace("://", "://demo:sample@")
            const u = field(addFeed, "Website or feed URL")
            App.handleInstanceMessage("subscribe " + privateUrl)
            compare(u.text, feed)
            tryCompare(addFeed, "open", false)
            const id = TestSeed.localFeedId(privateUrl)
            verify(id > 0)
            // A duplicate fails synchronously. Retry without editing the redacted field.
            tryCompare(addFeed, "visible", false)
            App.handleInstanceMessage("subscribe feed:" + privateUrl)
            tryVerify(() => errorText(addFeed) !== "")
            compare(u.text, feed)
            TestSeed.removeFeed(id)
            keyClick(Qt.Key_Return)
            tryCompare(addFeed, "open", false)
            const retried = TestSeed.localFeedId(privateUrl)
            verify(retried > 0)
            TestSeed.removeFeed(retried)
        }
        function test_forwardedFeedWaitsForDestination() {
            const account = TestSeed.addRemoteAccount(false, true)
            const feed = TestSeed.servePage("<rss><channel/></rss>")
            const privateUrl = feed.replace("://", "://demo:sample@")
            const u = field(addFeed, "Website or feed URL")
            const destination = findChild(addFeed, "subscriptionAccount")
            try {
                App.handleInstanceMessage("subscribe " + privateUrl)
                tryCompare(addFeed, "open", true)
                compare(u.text, feed)
                verify(!addFeed.busy)
                compare(TestSeed.localFeedId(privateUrl), 0)
                // Choosing a destination keeps the forwarded address and its credentials.
                destination.forceActiveFocus()
                keyClick(Qt.Key_Down)
                tryCompare(destination, "currentValue", account)
                keyClick(Qt.Key_Up)
                tryCompare(destination, "currentValue", localAccountId())
                // Enter in the open list picks an account without submitting.
                keyClick(Qt.Key_Space)
                tryCompare(destination.popup, "opened", true)
                keyClick(Qt.Key_Down)
                keyClick(Qt.Key_Return)
                tryCompare(destination.popup, "visible", false)
                compare(destination.currentValue, account)
                verify(addFeed.open && !addFeed.busy)
                keyClick(Qt.Key_Up)
                tryCompare(destination, "currentValue", localAccountId())
                verify(!addFeed.busy)
                keyClick(Qt.Key_Return)
                tryCompare(addFeed, "open", false)
                const id = TestSeed.localFeedId(privateUrl)
                verify(id > 0)
                TestSeed.removeFeed(id)
            } finally {
                if (addFeed.open) addFeed.close()
                TestSeed.removeAccount(account)
            }
        }
        function test_forwardedCredentialsClearedOnEdit() {
            const bad = TestSeed.servePage("<html>No links</html>")
            const feed = TestSeed.servePage("<rss><channel/></rss>")
            const u = field(addFeed, "Website or feed URL")
            App.handleInstanceMessage("subscribe " + bad.replace("://", "://demo:sample@"))
            tryVerify(() => errorText(addFeed) !== "")
            compare(u.text, bad)
            u.text = feed
            keyClick(Qt.Key_Return)
            tryCompare(addFeed, "open", false)
            const id = TestSeed.localFeedId(feed)
            verify(id > 0)
            TestSeed.removeFeed(id)
        }
        function test_choiceHidesUserInfoButKeepsRequestUrl_data() {
            return [{tag: "untitled", title: ""}, {tag: "titled", title: "News"}]
        }
        function test_choiceHidesUserInfoButKeepsRequestUrl(data) {
            const feed = TestSeed.servePage("<rss><channel/></rss>")
            const privateUrl = feed.replace("://", "://demo:sample@")
            const site = TestSeed.servePage('<link rel="alternate" type="application/rss+xml" title="' + data.title + '" href="' + privateUrl + '">')
            App.handleInstanceMessage("subscribe " + site)
            const list = findChild(addFeed, "feedChoices")
            tryCompare(list, "activeFocus", true)
            tryVerify(() => list.currentItem !== null)
            verify(!find(list.currentItem, c => typeof c.text === "string" && c.text.includes("demo:sample")))
            verify(!!find(list.currentItem, c => c.text === feed))
            keyClick(Qt.Key_Return)
            tryCompare(addFeed, "open", false)
            const id = TestSeed.localFeedId(privateUrl)
            verify(id > 0)
            TestSeed.removeFeed(id)
        }
        function test_chooseOnlyAValidFeed() {
            const bad = TestSeed.servePage("<html>Not a feed</html>")
            const good = TestSeed.servePage('{"version":"https://jsonfeed.org/version/1.1","title":"Weekly","items":[]}')
            const site = TestSeed.servePage('<link rel="alternate" type="application/rss+xml" href="' + bad +
                                            '"><link rel="alternate" type="application/feed+json" href="' + good + '">')
            App.handleInstanceMessage("subscribe " + site)
            const list = findChild(addFeed, "feedChoices")
            tryCompare(list, "count", 2)
            tryCompare(list, "activeFocus", true)
            compare(TestSeed.localFeedId(site), 0)
            compare(TestSeed.localFeedId(good), 0)
            keyClick(Qt.Key_Return)
            tryVerify(() => errorText(addFeed) !== "")
            compare(TestSeed.localFeedId(bad), 0)
            compare(addFeed.open, true)
            keyClick(Qt.Key_Down)
            compare(list.currentIndex, 1)
            keyClick(Qt.Key_Return)
            tryCompare(addFeed, "open", false)
            const id = TestSeed.localFeedId(good)
            verify(id > 0)
            TestSeed.removeFeed(id)
            compare(TestSeed.localFeedId(bad), 0)
        }
        function test_compactChooserFollowsSelectionAndCancelsOnEdit_data() {
            return [{tag: "dark-small", dark: true, size: 12}, {tag: "dark-large", dark: true, size: 20},
                    {tag: "light-small", dark: false, size: 12}, {tag: "light-large", dark: false, size: 20}]
        }
        function test_compactChooserFollowsSelectionAndCancelsOnEdit(data) {
            const links = []
            for (let i = 0; i < 6; ++i)
                links.push('<link rel="alternate" type="application/rss+xml" href="/rss' + i + '">')
            const site = TestSeed.servePage(links.join(""))
            const originalHeight = root.height
            try {
                verify(TestSeed.setTheme(data.dark, data.size))
                root.height = 320
                addFeed.show()
                const u = field(addFeed, "Website or feed URL")
                u.text = site
                addFeed.submit()
                const list = findChild(addFeed, "feedChoices")
                tryCompare(list, "count", 6)
                tryCompare(list, "activeFocus", true)
                keyClick(Qt.Key_Up)
                tryCompare(list, "currentIndex", 5)
                tryVerify(() => list.currentItem.mapToItem(list, 0, list.currentItem.height).y <= list.height)
                const card = cardOf(addFeed)
                verify(list.mapToItem(card, 0, list.height).y <= card.height)
                u.text = site + "/new"
                tryCompare(list, "count", 0)
                compare(TestSeed.localFeedId(site), 0)
            } finally {
                root.height = originalHeight
                TestSeed.setTheme(true, 12)
            }
        }
        function test_forwardedFeedSurvivesCancellingChooser() {
            Style.reduceMotion = true
            const feed = TestSeed.servePage("<rss><channel><title>Next</title></channel></rss>")
            const page = TestSeed.servePage('<link rel="alternate" type="application/rss+xml" href="/other">')
            const list = findChild(addFeed, "feedChoices")
            App.handleInstanceMessage("subscribe " + page)
            tryCompare(list, "activeFocus", true)
            App.handleInstanceMessage("subscribe " + feed)
            verify(list.activeFocus)
            keyClick(Qt.Key_Escape)
            tryVerify(() => TestSeed.localFeedId(feed) > 0)
            compare(TestSeed.localFeedId(page), 0)
            TestSeed.removeFeed(TestSeed.localFeedId(feed))
        }
        function test_cancelAndReopenDropsTheFirstResponse() {
            const feed = TestSeed.servePage("<rss><channel><title>Old</title></channel></rss>")
            addFeed.show()
            const u = field(addFeed, "Website or feed URL")
            u.text = feed
            addFeed.submit()
            verify(addFeed.busy)
            keyClick(Qt.Key_Escape)
            compare(addFeed.open, false)
            addFeed.show()
            u.text = TestSeed.servePage("<html>No links</html>")
            addFeed.submit()
            tryVerify(() => errorText(addFeed) !== "")
            compare(TestSeed.localFeedId(feed), 0)
            compare(addFeed.open, true)
        }
        function test_labeledSubscriptionRetry() {
            const feed = TestSeed.servePage("<rss><channel><title>Retry</title></channel></rss>")
            const account = TestSeed.addRemoteAccount(false, true)
            try {
                verify(TestSeed.setTheme(false, 20))
                root.width = 480
                root.height = 400
                addFeed.show()
                tryCompare(addFeed, "opacity", 1)
                const url = root.field(addFeed, "Website or feed URL")
                const submit = root.button(addFeed, "Add (Enter)")
                compare(submit.glyph, "Subscribe")
                verify(!submit.enabled)
                const combo = findChild(addFeed, "subscriptionAccount")
                keyClick(Qt.Key_Backtab)
                verify(combo.activeFocus)
                keyClick(Qt.Key_Space)
                tryCompare(combo.popup, "visible", true)
                keyClick(Qt.Key_Escape)
                tryCompare(combo.popup, "visible", false)
                verify(addFeed.open && combo.activeFocus)
                keyClick(Qt.Key_Tab)
                verify(url.inputFocused)
                url.text = "https://alpha.example/feed"
                keyClick(Qt.Key_Return)
                compare(root.errorText(addFeed), "Already subscribed or invalid URL")
                verify(addFeed.open && url.inputFocused)
                const error = root.find(addFeed, c => c.text === "Already subscribed or invalid URL")
                const area = findChild(addFeed, "dialogContent")
                tryVerify(() => error.mapToItem(area, 0, error.height).y <= area.height)
                url.text = feed
                compare(root.errorText(addFeed), "")
                for (let i = 0; i < 6 && !submit.activeFocus; ++i) keyClick(Qt.Key_Tab)
                verify(submit.activeFocus && submit.enabled)
                const viewport = root.cardOf(addFeed)
                tryVerify(() => submit.mapToItem(viewport, 0, 0).y >= 0
                          && submit.mapToItem(viewport, submit.width, submit.height).y <= viewport.height
                          && submit.mapToItem(viewport, submit.width, submit.height).x <= viewport.width)
                keyClick(Qt.Key_Return)
                tryCompare(addFeed, "open", false)
                verify(TestSeed.localFeedId(feed) > 0)
            } finally {
                addFeed.close()
                const id = TestSeed.localFeedId(feed)
                if (id) TestSeed.removeFeed(id)
                TestSeed.removeAccount(account)
                root.width = 800
                root.height = 600
                TestSeed.setTheme(true, 12)
            }
        }
        function test_duplicateFeedKeepsDialogOpen() {
            addFeed.show()
            const u = field(addFeed, "Website or feed URL")
            for (const url of ["https://alpha.example/feed", "alpha.example/feed"]) {   // the second one only matches once normalised
                u.text = url; addFeed.submit()
                verify(addFeed.open, url); compare(errorText(addFeed), "Already subscribed or invalid URL")
            }
        }
    }
}
