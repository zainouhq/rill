import QtQuick
import QtTest
import QtWebEngine
import Rill

// The view sits outside the TestCase (which is invisible) so the web view renders and grabs.
// Synthetic mouse input does not reach the page under the offscreen platform, so link clicks are
// scripted from the ApplicationWorld; a ctrl-click carries the same background-tab disposition as
// a real middle click.
Item {
    id: root
    width: 900; height: 700
    ArticleView { id: view; anchors.fill: parent }

    TestCase {
        id: tc
        name: "ArticleView"
        when: windowShown
        SignalSpy { id: toastSpy; target: App; signalName: "toast" }
        SignalSpy { id: endSpy; target: view; signalName: "reachedEnd" }

        property int fixtureFeed: 0
        property var statuses: []
        function web() {
            for (let i = 0; i < view.children.length; ++i) {
                const body = view.children[i]
                for (let j = 0; j < body.children.length; ++j) if (typeof body.children[j].loadHtml === "function") return body.children[j]
            }
            return null
        }
        function snapshot() {
            const body = web().parent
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
        function open(id) {
            statuses = []
            view.articleId = id
            tryVerify(() => statuses.indexOf(WebEngineView.LoadSucceededStatus) >= 0 || statuses.indexOf(WebEngineView.LoadFailedStatus) >= 0, 15000)
        }
        function initTestCase() { web().loadingChanged.connect(function(c) { tc.statuses.push(c.status) }) }
        function init() { TestSeed.resetArticles(); TestSeed.clearOpenedUrls(); toastSpy.clear(); endSpy.clear(); Style.reduceMotion = false }
        function cleanup() {
            view.articleId = 0
            web().settings.javascriptCanOpenWindows = false
            if (fixtureFeed > 0) { TestSeed.removeFeed(fixtureFeed); fixtureFeed = 0 }
            App.settings.readingFontSize = 17; App.settings.listWidth = 320
        }

        // M3: every new-window request used to be copied; only a middle click (background tab) copies.
        function test_newWindowRequestsOpenOrCopy() {
            open(fixture("Links", '<a id="b" target="_blank" href="https://example.test/blank">blank</a> <a id="p" href="https://example.test/plain">plain</a>', "https://example.test/links"))
            web().settings.javascriptCanOpenWindows = true      // scripted clicks carry no user gesture
            appJs("document.getElementById('b').click(); 1")
            tryVerify(() => TestSeed.openedUrls().indexOf("https://example.test/blank") >= 0, 3000)
            compare(toastSpy.count, 0)
            TestSeed.clearOpenedUrls()
            appJs("document.getElementById('p').dispatchEvent(new MouseEvent('click', {ctrlKey: true, bubbles: true, cancelable: true})); 1")
            tryCompare(toastSpy, "count", 1, 3000)
            compare(toastSpy.signalArguments[0][0], "Link copied")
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
            open(fixture("Huge", "<p>" + "x".repeat(2200000) + "</p>", "https://example.test/huge"))
            tryVerify(() => view.loadFailed, 5000)
            open(App.articles.articleIdAt(0))
            verify(!view.loadFailed)
        }
        // L8 + L7: reading settings re-render the open article (unrelated settings do not), and the
        // cross-fade snapshot stays fully opaque until the new document has loaded, then fades out.
        function test_readingSettingsRerender() {
            open(App.articles.articleIdAt(0))
            wait(300)
            let opacityAtLoad = -1
            const onLoad = function(c) { if (c.status === WebEngineView.LoadSucceededStatus) opacityAtLoad = snapshot().opacity }
            web().loadingChanged.connect(onLoad)
            statuses = []
            App.settings.listWidth = 300
            wait(300)
            compare(statuses, [])
            App.settings.readingFontSize = 21
            tryVerify(() => statuses.indexOf(WebEngineView.LoadSucceededStatus) >= 0, 5000)
            web().loadingChanged.disconnect(onLoad)
            compare(opacityAtLoad, 1)
            tryCompare(snapshot(), "opacity", 0, 2000)
            compare(statuses.filter(s => s === WebEngineView.LoadStartedStatus).length, 1)
        }
    }
}
