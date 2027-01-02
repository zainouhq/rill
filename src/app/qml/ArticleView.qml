import QtQuick
import QtWebEngine
import Rill

Rectangle {
    id: pane
    color: Theme.background
    property bool paneFocused: false
    property bool showLine: false            // Main.paneLine
    readonly property bool menuOpen: toolbar.menuOpen
    property Item toolbarHost
    property alias toolbar: toolbar
    // The stops of Tab in this pane, see Main.tabGroups().
    function tabGroups() {
        const shown = item => item && item.visible && item.enabled
        return [Style.tabStops(toolbar), [pane], [loadImages].filter(shown),
                articleId > 0 && !articleRemoved ? [scrollTarget()].filter(shown) : []]
    }
    readonly property bool webFocused: scrollTarget()?.activeFocus ?? false
    signal webLeft(int step)                 // Tab went past the last or first link of the page
    property bool showPrompt: true
    // Between two feeds or folders (see ArticleList.stepView): the pane names the one just opened.
    readonly property bool atStop: articleId <= 0 && App.articles.stop !== 0
    // With no article open the pane names the open view. Its count doesn't follow a search, so a search has the prompt.
    readonly property bool namesView: atStop || (articleId <= 0 && showPrompt && App.articles.searchQuery === "" && App.sidebar.heldTitle !== "")
    // A search, say, ends the stop with no article to go on with, so a web page kept open for it closes.
    onAtStopChanged: if (!atStop) Qt.callLater(() => { if (articleId <= 0 && !App.articles.stop) closeBrowser() })
    readonly property color messageColor: Style.readable(Theme.darkForeground, color)
    property var articleId: 0
    property var info: ({})
    // Deleted or pruned while open: nothing to show or act on until the next selection.
    readonly property bool articleRemoved: articleId > 0 && !info.id
    property bool readerView: false
    readonly property bool automaticImages: App.settings.remoteImages
    property bool imagesOnce: false
    readonly property bool awayFromArticle: browserOpen || (stackMode && !paneFocused)
    // Both take effect on the image policy at once, then re-render the same article in place.
    onAwayFromArticleChanged: {
        if (!awayFromArticle) return
        leaveFullScreen()
        if (imagesOnce) { revokeImagesNow(); keepPlace(function(p) { pane.render(false, p) }) }
        else if (hasVideo) web.runJavaScript(stopVideo, WebEngineScript.ApplicationWorld)
    }
    // The document outlives its place on the screen, so a video in it would play on unseen. A new player takes the
    // place of the old one, which would play until the new page arrived if it were only told to load again.
    readonly property string stopVideo: "document.querySelectorAll('.rill-body > iframe.rill-player').forEach(f => f.replaceWith(f.cloneNode()))"
    // The player can fill the screen: the web view then covers the window, which Main.qml makes full screen.
    // Nothing else in the article may, such as a video of the feed's own.
    property Item screenHost: null           // an item as large as the window
    property bool fullScreenAllowed: true
    property string playerOrigin: "https://www.youtube-nocookie.com"     // writable only as a test seam
    property bool refusesFullScreen: false
    readonly property bool fullScreen: web.isFullScreen && !refusesFullScreen
    property var windowedPlace: null         // where the reader was: Chromium goes to the top for full screen
    // The feed's styles could hide the player there and show something else in its place. Rill's own are in the head.
    readonly property string feedStyles: "(off => { for (const s of document.styleSheets) if (!document.head.contains(s.ownerNode) && (off ? !s.disabled : s.rillOff)) s.disabled = s.rillOff = off })"
    onFullScreenChanged: {
        if (!fullScreen) web.runJavaScript(feedStyles + "(false)", WebEngineScript.ApplicationWorld)
        web.forceActiveFocus()               // moving the view there and back takes the focus from it
        returnToPlace()
    }
    function returnToPlace() {
        if (fullScreen || !windowedPlace || !documentShown || rendererStopped) return
        const place = windowedPlace
        windowedPlace = null
        render(imagesOnce, place, true)
    }
    function leaveFullScreen() { if (web.isFullScreen) web.fullScreenCancelled() }
    onAutomaticImagesChanged: if (displayedContent) { revokeImagesNow(); keepPlace(function(p) { pane.render(false, p) }) }
    property bool readerLoading: false
    property bool textLoading: false         // a saved page that came through sync is getting its text
    property bool readerAutomatic: false     // readerLoading waits only on the feed's Reader default, not on T
    property bool loadFailed: false          // the article document itself failed to load (e.g. over Chromium's ~2 MB data: URL cap)
    signal articleFocusRequested()
    signal tagsRequested()                   // the tag editor for the open saved article
    signal highlightsRequested(var focusId)  // the open saved article's highlights, at one of them (0: none)
    // The feed's Website default opened the page, or that page closed. `returnFocus` is false when
    // the reader stays on the story (T shows it as Reader View instead).
    signal automaticWebsiteOpened()
    signal automaticWebsiteClosed(bool returnFocus)
    signal reachedEnd()
    signal linesScrolled(int dir)            // scrollLines() asked the page to scroll
    property int lineStep: 40                // px per Down/Up, Chromium's own arrow-key step

    // Stack mode: drag from the left edge to pop. Main.qml binds x: paneX + dragOffset.
    property bool stackMode: false
    property real dragOffset: 0
    property bool dragging: edgeDrag.active
    signal popRequested()

    // Browser view (Right from the list, Reeder-style): the article's own web page, live, in place
    // of the rendered article. A reading surface only: no address bar, tabs or history. It follows
    // the open article; closing unloads the page so audio and video stop. Main.qml owns the layout.
    property bool browserOpen: false
    property bool automaticWebsite: false
    property bool websiteFallback: false      // the automatic page's first load: a failure shows the feed text
    property bool browserLoads: true         // test seam: false builds the view but never loads `browserUrl`
    property bool browserFailed: false
    // Chromium ends a renderer on purpose when an internal check fails (a page bug in the engine, not
    // Rill's): the view goes blank, so the pane says so and a click reloads. The log leaves out the
    // page URL: links can carry private tokens, and Website mode opens every story of a feed.
    property bool rendererStopped: false      // the rendered article's renderer
    property bool pageStopped: false          // the web page's renderer
    function stopped(status, exitCode) {
        if (status === WebEngineView.NormalTerminationStatus) return false
        console.warn("web renderer stopped (status " + status + ", exit " + exitCode + ")")
        return true
    }
    // Qt's threaded renderer on Wayland drops the picture of a web view while its window is not shown, as on
    // another workspace, and a page that has not changed sends no new one: its place stays black. A color
    // that differs by one step behind the page, set and taken back at once, makes Chromium draw it again.
    // Unlike hiding the view for a moment, that leaves the page itself alone.
    property bool redrawing: false
    function redraw() { redrawing = true; redrawing = false }
    function canvas(c) { return redrawing ? Qt.rgba(c.r, c.g, c.b > 0.5 ? c.b - 1 / 255 : c.b + 1 / 255, c.a) : c }
    WindowReturn { window: pane.Window.window; onReturned: pane.redraw() }
    readonly property string browserUrl: browserOpen && isWebUrl(info.url) ? info.url : ""
    readonly property var browser: browserLoader.item
    function isWebUrl(u) { return /^https?:\/\//i.test(String(u || "")) }
    function openBrowser() { if (articleId <= 0 || !isWebUrl(info.url)) return false; browserOpen = true; return true }
    function closeBrowser(stayOnStory) {
        const automatic = automaticWebsite
        browserOpen = false; automaticWebsite = false; websiteFallback = false; browserFailed = false; pageStopped = false
        if (automatic) automaticWebsiteClosed(stayOnStory !== true)
    }
    // A link that wants a new window (target=_blank, middle click) goes to the system browser;
    // script popups (no user gesture) and sized popup windows go nowhere.
    function openNewWindow(url, destination, userInitiated) {
        if (!userInitiated || destination === WebEngineNewWindowRequest.InNewDialog || !isWebUrl(url)) return
        App.openInBrowser(url, false)
    }
    // Space, Shift+Space and Down/Up scroll whichever document is shown.
    function scrollTarget() { return browserOpen ? browser : loadFailed ? null : web }

    function reload() {
        const next = articleId > 0 ? App.articleDetails(articleId) : ({})
        if (automaticWebsite && !next.hasWebLink) closeBrowser()
        info = next
    }
    // Page scrolling runs as a one-off script in the ApplicationWorld, isolated from the page and
    // untouched by the document's `script-src 'none'` CSP. `step` is the JS expression for one unit
    // of `dir`; going down from the bottom the script returns true instead of scrolling.
    function scrollScript(dir, step) {
        return "(function(d){const r=document.scrollingElement||document.documentElement;if(d>0&&r.scrollTop+innerHeight>=r.scrollHeight-2)return true;"
             + "scrollBy({top:d*(" + step + "),behavior:'" + (Style.reduceMotion ? "auto" : "smooth") + "'});return false})(" + dir + ")"
    }
    // At the end of a live page Space stays put: jumping to the next article there would surprise. So nothing waits for
    // that page's answer. Qt would crash on an answer that is already on its way when the page closes.
    function pageDown() {
        // With no article there is nothing to scroll, and the hidden web view need not answer.
        if (articleId <= 0) { if (!browserOpen) reachedEnd(); return }
        const v = scrollTarget(), script = scrollScript(1, "innerHeight*0.9"), id = articleId
        if (!v) return
        if (v === browser) v.runJavaScript(script, WebEngineScript.ApplicationWorld)
        else v.runJavaScript(script, WebEngineScript.ApplicationWorld, function(atEnd) { if (atEnd === true && !pane.browserOpen && id === pane.articleId) pane.reachedEnd() })
    }
    function pageUp() { const v = scrollTarget(); if (v) v.runJavaScript(scrollScript(-1, "innerHeight*0.9"), WebEngineScript.ApplicationWorld) }
    // Down/Up: `dir` lines down (> 0) or up, stopping at either end (no next article, unlike Space).
    function scrollLines(dir) { const v = scrollTarget(); if (v) v.runJavaScript(scrollScript(dir, lineStep), WebEngineScript.ApplicationWorld); linesScrolled(dir) }
    function openInBrowser(background) { if (info.url) App.openInBrowser(info.url, background) }
    // The selected text of the article or web page, and the web page's own fields.
    function webAction(command) {
        const view = scrollTarget(), actions = { undo: WebEngineView.Undo, redo: WebEngineView.Redo, cut: WebEngineView.Cut,
                                                 copy: WebEngineView.Copy, paste: WebEngineView.Paste, selectAll: WebEngineView.SelectAll }
        return view ? view.action(actions[command]) : null
    }
    function canEdit(command) { return webAction(command)?.enabled ?? false }
    function edit(command) { webAction(command)?.trigger() }
    // Takes back the typing in a field of the web page, and Mark All as Read otherwise.
    function undo() { if (browser?.activeFocus) browser.undo(); else App.undoMarkRead() }
    function copyLink() { if (info.url) App.copyLink(info.url) }
    function addToReadLater() { if (info.url) App.addReadLater(info.url) }
    // Any open article: the editor tells a feed article's reader to save it to Read Later first.
    function editTags() { if (articleId > 0 && !articleRemoved) tagsRequested() }
    // Toggle from the store's current state, then re-read it: the open article need not be in the
    // current list (or may just have left it), so no list-model signal is guaranteed to refresh `info`.
    function toggleRead() { if (articleId > 0 && !articleRemoved) { App.setRead(articleId, !App.articleDetails(articleId).isRead); reload() } }
    function toggleStar() { if (articleId > 0 && !articleRemoved) { App.setStarred(articleId, !App.articleDetails(articleId).isStarred); reload() } }
    function toggleBionic() { App.settings.bionic = !App.settings.bionic }   // re-rendered through renderKey

    // Highlights (RILL-55) on a saved article's rendered text. Once a render is shown and back in
    // place (settled), its normalized text is read (App.highlightScript()), App places every
    // highlight in it, and the placed ones are marked. `highlights` lists them for that document:
    // [{id, uid, quote, note, start, end, placed}], null until they are placed. A reply for another
    // article or render is dropped: the next settle places them in the document then shown.
    property var highlights: null
    property string shownDocument: ""        // the rill-document mark of the render that last settled
    readonly property string savedOnly: "Highlights are for Read Later. Save this article with L, then highlight the saved copy there."
    function highlightCall(call) { return App.highlightScript() + ";window.rillHighlights." + call }
    function placeHighlights() {
        if (info.saved !== true || !displayedContent || articleRemoved || shownDocument === "") { highlights = null; return }
        const id = articleId, doc = shownDocument
        web.runJavaScript(highlightCall("text()"), WebEngineScript.ApplicationWorld, function(r) {
            if (!r || r.document !== doc || id !== pane.articleId || doc !== pane.shownDocument) return
            if (r.loading) { highlightRetry.restart(); return }    // a slow document that settled on the timeout
            const rows = App.placeHighlights(id, r.text)
            if (!rows) { App.toast("Could not read this article's highlights"); return }   // the marks shown stay
            const ranges = rows.filter(h => h.placed === true).map(h => ({ id: String(h.id), start: h.start, end: h.end, note: h.note !== "" }))
            web.runJavaScript(pane.highlightCall("apply(" + JSON.stringify(doc) + "," + JSON.stringify(ranges) + ")"), WebEngineScript.ApplicationWorld, function(marked) {
                if (typeof marked !== "number" || marked < 0 || id !== pane.articleId || doc !== pane.shownDocument) return
                pane.highlights = rows
                pane.noticeUnmatched(id, rows.filter(h => h.placed === false).length)
            })
        })
    }
    Timer { id: highlightRetry; interval: 250; onTriggered: pane.placeHighlights() }
    // Says once per article, and again when the number changes, that some highlights are not in the
    // text shown: they are listed apart in the highlights list, not marked.
    property var unmatchedNotice: ({ id: 0, count: 0 })
    function noticeUnmatched(id, count) {
        if (String(unmatchedNotice.id) === String(id) && unmatchedNotice.count === count) return
        unmatchedNotice = { id: id, count: count }
        if (count > 0) {
            const shortcut = KeyMap.label("Shift+H")
            App.toast(count === 1 ? `1 highlight is not in this version of the article (${shortcut} lists it)`
                                  : `${count} highlights are not in this version of the article (${shortcut} lists them)`)
        }
    }
    // H: highlights the selected text. With the caret or the selection on a highlight, opens that
    // one instead; with nothing selected, says how (or, from the toolbar, opens the list).
    function highlightSelection(listIfNone) {
        if (articleId <= 0 || articleRemoved) return
        if (info.saved !== true) { App.toast(savedOnly); return }
        if (browserOpen) { App.toast("Close the web page to highlight the article text"); return }
        if (!displayedContent || shownDocument === "") return              // still loading: nothing to select yet
        const id = articleId, doc = shownDocument
        web.runJavaScript(highlightCall("selection()"), WebEngineScript.ApplicationWorld, function(r) {
            if (!r || r.document !== doc || id !== pane.articleId || doc !== pane.shownDocument) return
            if (r.marks && r.marks.length > 0) { pane.highlightsRequested(r.marks[0]); return }
            if (r.none || !(r.start < r.end)) {
                if (listIfNone) pane.highlightsRequested(0)
                else App.toast("Select text in the article, then press H to highlight it")
                return
            }
            const result = App.addHighlight(id, r.text, r.start, r.end)
            if (result.error) { App.toast(result.error); return }
            web.runJavaScript(pane.highlightCall("clearSelection()"), WebEngineScript.ApplicationWorld)
        })
    }
    function showHighlights() {
        if (articleId <= 0 || articleRemoved) return
        if (info.saved !== true) { App.toast(savedOnly); return }
        highlightsRequested(0)
    }
    function jumpToHighlight(id) {
        if (browserOpen) closeBrowser(true)
        web.runJavaScript(highlightCall("jump(" + JSON.stringify(String(id)) + "," + !Style.reduceMotion + ")"), WebEngineScript.ApplicationWorld)
    }
    // Theme, font, size, spacing, column width and Bionic only restyle the displayed copy, so a grant
    // carries over, and the reader stays at the same place in the article (see keepPlace).
    function rerender() {
        if (articleId <= 0 || renderKey === renderedKey) return
        // Chromium can merge or lose a load that replaces one it has not shown yet, so a restyle
        // waits until the shown document is the latest render's (see settling), then restyles once
        // to the latest settings from the place it was brought back to.
        if (settling && settle.running) { restyleQueued = true; return }
        // A video goes on only in the document it plays in (see render).
        if (hasVideo && (automaticImages || imagesOnce) && documentShown) keepPlace(function(p) { pane.render(pane.imagesOnce, p, true) })
        else crossFade(true)
    }
    // Re-rendering the same article (a restyle, T, Reader ready, an image setting or grant) keeps
    // the reader's place: `then` gets the place read from the shown document (see readingPosition),
    // or the one a document still settling is being brought back to, or null for the top. Any
    // render meanwhile (another article, say) drops the answer.
    function keepPlace(then) {
        if (settling) { then(settling.position); return }
        if (articleId <= 0 || loadFailed || rendererStopped) { then(null); return }
        transitioning = true
        const id = articleId
        const generation = ++renderGeneration
        const proceed = function(position) {
            if (id !== pane.articleId || generation !== pane.renderGeneration) return
            positionTimeout.stop()
            then(position || null)
        }
        positionTimeout.proceed = proceed
        positionTimeout.restart()
        web.runJavaScript(readingPosition, WebEngineScript.ApplicationWorld, proceed)
    }
    // Ends a Load images once grant, and applies the remote-image setting, before anything async.
    function revokeImagesNow() {
        imagesOnce = false
        imagePolicy.setImagePolicy(!!displayedContent && automaticImages, false, savedAccount, shownCopies)
    }
    property var shownCopies: []       // the stored image copies the latest render names
    property bool restyleQueued: false
    // A page that never answers (its renderer just stopped, say) still gets re-rendered, from the top.
    Timer { id: positionTimeout; interval: 1000; property var proceed: null; onTriggered: if (proceed) proceed(null) }

    // Measure the actual CSS column, including the chosen face's ch and any page zoom.
    // A wide table can scroll the page sideways. Keep the document's inset,
    // independent of that temporary scroll offset.
    property var column: null
    // Let CSS reflow inside a stable Chromium surface, including when the pane
    // is narrower than the chosen measure. Apply this before restoring scroll.
    readonly property bool macColumn: Style.desktop.macOS && App.settings.readingMeasure > 0
    readonly property string fitColumn: macColumn
        ? "document.body.style.maxWidth='" + Math.max(1, width / web.zoomFactor - 48) + "px';document.body.style.marginInline='auto';" : ""
    onFitColumnChanged: Qt.callLater(measureColumn)
    // The CSS width limit the web view was last sized for (see fitSurface). Until a document
    // needs a surface of its own, the web view is as wide as the pane.
    property real surfaceLimit: 0
    readonly property bool ownSurface: macColumn && surfaceLimit > 0
    function surfaceX(width) { return Math.round((body.width - width) / 2) }
    // Gives the web view the width the measured document needs. Answers whether it was sized for it
    // already: if not, the document has yet to be laid out again and brought back to the reader's place.
    function fitSurface(bounds) {
        const limit = macColumn ? bounds.limit : 0
        const fits = !macColumn || limit === surfaceLimit
        surfaceLimit = limit
        return fits
    }
    readonly property string columnScript: "(() => {const m=document.querySelector('head meta[name=\"rill-document\"]'),"
        + "body=document.querySelector('body > .rill-body');if(!m||!body)return null;"
        + fitColumn
        + "const r=body.getBoundingClientRect();return {document:m.content,left:r.left+scrollX,width:r.width,limit:parseFloat(getComputedStyle(body).maxWidth)||0,viewport:innerWidth}})()"
    readonly property real cssViewport: web.width / web.zoomFactor
    // At fractional desktop scales Qt and Chromium can round a settled
    // viewport two logical pixels apart. innerWidth itself is in whole CSS pixels.
    readonly property real viewportTolerance: Math.max(1, 2 / web.zoomFactor)
    function viewportReady(bounds) {
        return bounds.viewport > 0 && bounds.width > 0 && Math.abs(bounds.viewport - cssViewport) <= viewportTolerance
    }
    function updateColumn(id, doc, bounds, attempt = 0) {
        if (id !== articleId || doc !== shownDocument || !bounds || bounds.document !== doc) return
        // Qt can resize before Chromium, even with no contentsSize change
        // (a wide table). Confirm a resize's first inexact measurement once
        // before treating a small difference as fractional-scale rounding.
        if ((attempt === 1 && bounds.viewport !== Math.round(cssViewport)) || !viewportReady(bounds)) {
            if (web.readerVisible && attempt < settle.limit) {
                columnRetry.attempt = attempt + 1
                columnRetry.restart()
            }
            return
        }
        if (!(bounds.left >= 0 && bounds.left + bounds.width <= bounds.viewport + 1)) return
        columnRetry.stop()
        const scale = web.width / bounds.viewport
        // `left` counts from the edge of the surface it was measured on. Keep that surface's width:
        // the web view can get another one before the next measurement.
        column = { left: bounds.left * scale, width: bounds.width * scale, surface: ownSurface ? web.width : 0 }
    }
    Timer {
        id: columnRetry
        interval: settle.interval
        property int attempt: 0
        onTriggered: pane.measureColumn(attempt)
    }
    function measureColumn(attempt = 1) {
        if (!web.readerVisible || web.width <= 0) return
        if (settling) { resumeSettlement(); return }
        if (!shownDocument) return
        const id = articleId, doc = shownDocument, viewport = cssViewport, fit = fitColumn
        web.runJavaScript(columnScript, WebEngineScript.ApplicationWorld, function(bounds) {
            if (web.readerVisible && pane.fitColumn === fit && pane.cssViewport === viewport) pane.updateColumn(id, doc, bounds, attempt)
        })
    }

    // {id, document, position, shot, ticks}: the latest render's document until it is shown and parsed. It
    // is then scrolled back to the reader's place (a restyle's `position`), and the snapshot it was
    // rendered under (`shot`) fades. Images and frames may still be loading; Chromium's load event
    // waits for them, so the document is polled instead. After 3 s release the
    // snapshot but keep the pending place until the page or viewport changes.
    property var settling: null
    property int snapshotId: 0
    function resumeSettlement() {
        if (!settling || settle.running || !web.readerVisible || web.width <= 0 || web.height <= 0) return
        settling.ticks = 0
        settle.start()
    }
    Timer {
        id: settle
        readonly property int limit: 100
        interval: 30; repeat: true
        onTriggered: {
            const s = pane.settling
            if (!s) { stop(); return }
            // Stop before the last probe. A readiness signal since the previous
            // probe is covered by this one, and any later signal can resume us.
            if (++s.ticks >= limit) {
                pane.endPolling(s)
                if (pane.settling !== s) return
            }
            const fit = pane.fitColumn, sized = pane.surfaceLimit
            // Only a document on a surface sized for it goes back to the place. Any other is just measured,
            // so a reply counts only while the surface is the one its probe was made for.
            const settled = pane.settleScript(s.position, s.document) + " && " + pane.columnScript
            const script = pane.macColumn
                ? "(b=>b&&b.limit!==" + sized + "?b:" + settled + ")(" + pane.columnScript + ")" : settled
            web.runJavaScript(script, WebEngineScript.ApplicationWorld, function(bounds) {
                if (pane.fitColumn === fit && pane.surfaceLimit === sized && pane.settling === s && pane.articleId === s.id && bounds && bounds.document === String(s.document)
                        && ((!s.position && !web.readerVisible) || pane.viewportReady(bounds))) {
                    if (pane.fitSurface(bounds)) pane.endPolling(s, bounds)
                    else pane.resumeSettlement()         // this may have been the last probe
                }
            })
        }
    }
    function endPolling(s, bounds) {
        settle.stop()
        if (bounds || loadFailed || rendererStopped) settling = null
        if (bounds) {
            loadFailed = false
            shownDocument = String(s.document)
            documentShown = true
            updateColumn(s.id, shownDocument, bounds)
            placeHighlights()
        }
        if (s.shot === snapshotId) snapshotFade.restart()
        if (restyleQueued) { restyleQueued = false; Qt.callLater(rerender) }
    }

    // A restyle reflows the article. Before it, readingPosition notes the innermost block at the
    // top of the viewport by its index among the article's blocks, and how far into it the reader
    // is. In the gap above the next block (also inside a wrapper such as Reader View's page div,
    // whose images and code do not reflow) it notes how far above that block the top is instead.
    // The new document scrolls back there once it is parsed (see settling). Bionic's markup is
    // inline, so the blocks and their order stay the same with it on or off. Both scripts run in
    // the ApplicationWorld, which the document's script-src 'none' does not govern.
    readonly property string blockSelector: ".rill-body :is(p, li, dt, dd, h1, h2, h3, h4, h5, h6, pre, blockquote, figure, figcaption, img, video, iframe, table, tr, hr, div, section, article, header, footer, aside)"
    // A block's text: its first 80 characters, spaces folded, never half a surrogate pair.
    readonly property string blockText: "const t=e=>{const s=(e.textContent||'').slice(0,1000).replace(/\\s+/g,' ').trim().slice(0,80);"
        + "return /[\\ud800-\\udbff]$/.test(s)?s.slice(0,-1):s};"
    // The place: the block's index among the article's blocks with how far into it (or above it)
    // the top is, and its own text to check that index against. A copy with other markup, such as
    // the Reader View of the feed text, is matched by a text anchor instead: the first block from
    // there on with text of its own (12 characters or more, so not an image or a one-word heading)
    // and its distance from the top. Writable only as a test seam, like browserLoads.
    property string readingPosition: "(function(){const r=document.scrollingElement||document.documentElement;if(r.scrollTop<=0)return null;" + blockText
        + "const all=document.querySelectorAll('" + blockSelector + "');let at=-1,top=-Infinity,next=-1,nextTop=Infinity;"
        + "for(let i=0;i<all.length;++i){const b=all[i].getBoundingClientRect();if(b.height<=0||b.bottom<=0)continue;"
        + "if(b.top<=0){if(b.top>=top){at=i;top=b.top}}else if(b.top<nextTop){next=i;nextTop=b.top}}"
        + "let p;if(at>=0&&!(next>=0&&all[at].contains(all[next]))){const b=all[at].getBoundingClientRect();p={index:at,count:all.length,into:-b.top/b.height,own:t(all[at])}}"
        + "else if(next>=0)p={index:next,count:all.length,gap:nextTop,own:t(all[next])};"
        + "else return {fraction:r.scrollTop/r.scrollHeight};"
        + "for(let i=p.index;i<all.length&&i<p.index+400;++i){const c=all[i];if(i+1<all.length&&c.contains(all[i+1]))continue;"
        + "const s=t(c);if(s.length>=12){p.text=s;p.offset=c.getBoundingClientRect().top;break}}"
        + "return p})()"
    // Answers whether the shown document is render `document`'s (its rill-document mark) and has been
    // parsed. The first time it is, it is scrolled back to `position`, if any; later polls leave it be:
    // by index when the blocks are the same, else by the text anchor (the innermost block starting
    // with its text, nearest the same relative place if several do), else by index all the same.
    function settleScript(position, document) {
        // A newly parsed page can still have a zero-sized or previous viewport.
        // A hidden article can be parsed without a viewport, but must never
        // consume a saved position until it can lay out at the current width.
        const viewport = (position && !fullScreen ? "if(document.fullscreenElement)return false;" : "")
            + (web.readerVisible || position ? "if(!innerWidth||!innerHeight||Math.abs(innerWidth-" + cssViewport + ")>" + viewportTolerance + ")return false;" : "")
        return "(function(p,d){const m=document.querySelector('head meta[name=\"rill-document\"]');"
             + "if(!m||m.content!==String(d)||document.readyState==='loading')return false;"
             + viewport + fitColumn
             + "if(window.rillSettled===d||!p)return (window.rillSettled=d,true);window.rillSettled=d;"
             + "const r=document.scrollingElement||document.documentElement;"
             + "if(p.fraction!==undefined){r.scrollTop=p.fraction*r.scrollHeight;return true}"
             + blockText + "const all=document.querySelectorAll('" + blockSelector + "');"
             + "const at=e=>{const b=e.getBoundingClientRect(),y=r.scrollTop+b.top;r.scrollTop=p.gap!==undefined?y-p.gap:y+p.into*b.height;return true};"
             + "const same=all.length===p.count?all[p.index]:null;if(same&&t(same)===p.own)return at(same);"
             + "if(p.text){let f=null,n=Infinity,far=Infinity;"
             + "for(let i=0;i<all.length;++i){const c=all[i];if(!t(c).startsWith(p.text))continue;"
             + "const l=(c.textContent||'').length,g=Math.abs(i/all.length-p.index/p.count);if(l<n||(l===n&&g<far)){n=l;far=g;f=c}}"
             + "if(f){r.scrollTop+=f.getBoundingClientRect().top-p.offset;return true}}"
             + "return same?at(same):true})(" + JSON.stringify(position) + "," + document + ")"
    }
    function toggleReader() {
        // From the web page, T closes it and shows the Reader View (already shown: just close).
        if (browserOpen) { closeBrowser(true); if (readerView) return }
        if (articleId <= 0 || articleRemoved || readerLoading || textLoading) return
        if (readerView) { selectContent(false); crossFade(); return }
        if (App.hasReaderHtml(articleId)) { selectContent(true); crossFade(); return }
        readerLoading = true
        readerAutomatic = false
        App.requestReader(articleId)
    }

    // Snapshot cross-fade: grab the current page, load the new document underneath, fade the snapshot
    // out once the new document is shown and back at the reader's place (settled), not before.
    // Guarded against the article changing while grabToImage's callback is still pending (async):
    // any other render, including a revocation, moves the generation on and drops the callback.
    // Without keepGrant a grant ends at once, before the place is read, and without a snapshot.
    // `position` undefined reads the place first (keepPlace).
    property int renderGeneration: 0
    property bool transitioning: false
    function crossFade(keepGrant = false, position, plain = false) {
        transitioning = true
        if (imagesOnce && !keepGrant) { revokeImagesNow(); plain = true }
        if (position === undefined) { keepPlace(function(p) { pane.crossFade(keepGrant, p, plain) }); return }
        const once = keepGrant && imagesOnce
        if (plain || Style.reduceMotion || articleId <= 0) { render(once, position); return }
        const id = articleId
        const generation = ++renderGeneration
        const surface = ownSurface ? web.width : 0
        const grabbing = web.grabToImage(function(result) {
            if (id !== pane.articleId || generation !== pane.renderGeneration) return
            snapshotFade.stop()                  // an older document's fade must not reveal this one
            ++pane.snapshotId
            snapshot.source = result.url
            snapshot.surface = surface
            snapshot.opacity = 1
            render(once, position)
        })
        if (!grabbing) render(once, position)    // e.g. window not shown: no snapshot, but still render
    }
    // Refresh can replace the stored URL and body under the same ID. Only a new
    // selection or mode switch reads a new copy. Grant and revoke on the same one.
    property var displayedContent: null
    // A saved page's Read Later account: its images may load from their stored copies.
    readonly property var savedAccount: displayedContent && displayedContent.savedAccount ? displayedContent.savedAccount : 0
    readonly property bool hasVideo: !!displayedContent && displayedContent.video === true
    function selectContent(reader) {
        readerView = reader
        const content = articleId > 0 ? App.articleContent(articleId, reader) : null
        displayedContent = content && content.body !== undefined ? content : null
    }
    // Chromium does not draw while AppKit animates the zoom of a window, and Qt fills the new part of the web view from
    // beyond Chromium's last picture: from memory not drawn in yet, which is black on an opaque page, or by repeating
    // the last row of pixels. So on a Mac the page is a trace short of opaque, for the pane to show there, and ends in
    // a row of plain background.
    readonly property string growingPage: Style.desktop.macOS
        ? "<style>html{background:" + Theme.background + "fe!important}html::after{content:'';position:fixed;inset:auto 0 0;"
          + "height:1px;background:" + Theme.background + ";z-index:2147483647;pointer-events:none}</style>" : ""
    // A website is not ours to style, so its whole view is that trace short of opaque instead, and an item behind it
    // has the background the page has now, read without a trace in it. That takes away the black, but not the last
    // row, nor what an earlier, larger picture left there, which growingPage does for an article.
    // That is the canvas of CSS: html's background, or body's if html has none. A body on top of html's background
    // counts if it will cover the new part too: its style lets it grow with the view, or it is as large as the screen.
    property bool readsBackground: Style.desktop.macOS      // tests turn it on elsewhere
    readonly property string pageBackground: "(key=>{const c=new OffscreenCanvas(1,1).getContext('2d',{willReadFrequently:true}),root=document.documentElement,body=document.body,"
        + "html=root?getComputedStyle(root):{backgroundColor:'transparent'},s=html.colorScheme,fill=color=>{c.fillStyle=color;c.fillRect(0,0,1,1)},pixel=()=>c.getImageData(0,0,1,1).data;fill(html.backgroundColor);"
        + "if(body){const style=body.computedStyleMap(),box=body.getBoundingClientRect(),grows=(name,view,most)=>{const v=String(style.get(name)),px=/px$/.test(v)?parseFloat(v):NaN;"
        + "return v==='auto'&&name==='width'||v==='none'||v==='100%'||Math.abs(px-view)<1||px>=most},wide=name=>grows(name,innerWidth,screen.width),high=name=>grows(name,innerHeight,screen.height);"
        + "if(!pixel()[3]||box.width>root.clientWidth-20&&wide('width')&&wide('max-width')&&box.height>root.clientHeight-20&&(high('height')||high('min-height')||box.height>=screen.height))"
        + "fill(getComputedStyle(body).backgroundColor)}"
        + "c.globalCompositeOperation='destination-over';fill(/dark/.test(s)&&!(/light/.test(s)&&matchMedia('(prefers-color-scheme:light)').matches)?'#121212':'white');"
        + "console.log(key,...pixel())})"
    property bool documentShown: false       // the last loaded document has settled, whatever restyled it since
    property var loaded: ({})                // what that document was made of, apart from its styles
    // With `restyle`, a document that only needs other styles gets them without being loaded again.
    function render(once = false, position = null, restyle = false) {
        if (!profileReady) return
        const inPlace = restyle && documentShown && !loadFailed && !rendererStopped && loaded.content === displayedContent
                        && loaded.text === textKey && loaded.images === automaticImages && loaded.once === once
        ++renderGeneration
        transitioning = false
        positionTimeout.stop()
        imagesOnce = once
        const html = displayedContent ? App.renderArticle(displayedContent, once) : ""
        if (!inPlace) shownCopies = displayedContent ? App.renderedCopies() : []
        imagePolicy.setImagePolicy(!!displayedContent && automaticImages, once, savedAccount, shownCopies, hasVideo)
        renderedKey = renderKey
        restyleQueued = false
        highlights = null
        columnRetry.stop()
        shownDocument = ""
        settling = displayedContent ? { id: articleId, document: renderGeneration, position: articleId > 0 ? position : null,
                                        shot: snapshot.opacity > 0 ? snapshotId : -1, ticks: 0 } : null
        if (settling) settle.restart(); else { settle.stop(); snapshotFade.restart() }
        const page = html.replace("<head>", "<head>" + growingPage)
        if (inPlace) {
            const styles = []
            page.slice(0, page.indexOf("</head>")).replace(/<style>([^]*?)<\/style>/g, (match, css) => { styles.push(css); return "" })
            // Without the width that fitColumn gave the body, as in a new document.
            web.runJavaScript("((d, css) => { document.querySelector('head meta[name=\"rill-document\"]').content = d;"
                + "document.head.querySelectorAll('style').forEach((s, i) => { s.textContent = css[i] });"
                + "document.body.removeAttribute('style') })("
                + renderGeneration + "," + JSON.stringify(styles) + ")", WebEngineScript.ApplicationWorld)
            return
        }
        loaded = { content: displayedContent, text: textKey, images: automaticImages, once: once }
        documentShown = false
        windowedPlace = null
        leaveFullScreen()
        if (!displayedContent) { web.loadHtml("", ""); return }
        // The rill-document mark tells settle which render's document is shown: until Chromium has
        // replaced it, the previous one still is.
        web.loadHtml(page.replace("<head>", '<head><meta name="rill-document" content="' + renderGeneration + '">'), displayedContent.documentUrl)
    }

    // Theme, reading font, size, line spacing, column width and Bionic changes re-render the open article (spec §15).
    // On a saved page so does turning stored image copies on or off, or clearing them: it then shows its
    // images' own addresses again. App.settings has one `changed` signal for every key, so only a change in these
    // values counts, compared with what the shown document was rendered with; callLater folds a theme
    // reload and a settings change arriving together into one render.
    property int themeGeneration: 0
    property string renderedKey: ""
    // What changes the text or its images. The rest is styles alone.
    readonly property string textKey: [App.settings.bionic,
                                       savedAccount ? [App.settings.offlineImages, App.offlineImages ? App.offlineImages.generation : 0].join(",") : ""].join("|")
    readonly property string renderKey: [themeGeneration, App.settings.readingStyle, App.settings.readingFont, App.settings.readingFontSize, App.settings.readingLineHeight,
                                         App.settings.readingMeasure, textKey].join("|")
    onRenderKeyChanged: Qt.callLater(pane.rerender)
    Connections { target: Theme; function onChanged() { pane.themeGeneration++ } }

    function resetDocument() {
        // After a stop the web page goes on with the next article. This can run before atStop is up to date.
        if (!info.id && !(articleId <= 0 && App.articles.stop)) closeBrowser()
        const reader = info.readingMode === "reader"
        const website = info.readingMode === "website"
        // A pending manual request can finish on a return visit. A Website
        // selection only caches that result until the user asks for Reader.
        readerLoading = !!info.id && !website && App.manualReaderPending(articleId)
        readerAutomatic = false
        snapshotFade.stop()
        snapshot.opacity = 0
        snapshot.source = ""
        selectContent(reader && App.hasReaderHtml(articleId))
        if (info.id) App.cacheSavedPage(articleId)
        textLoading = info.saved === true && App.readLater.fetchPage(articleId)
        if (reader && !readerView && !readerLoading) { readerLoading = readerAutomatic = true; App.requestReader(articleId, true) }
        render()
        if (website && !browserOpen && info.hasWebLink) {
            automaticWebsite = websiteFallback = true
            if (openBrowser()) automaticWebsiteOpened()
        }
        if (info.id) enter.restart()
    }
    onArticleIdChanged: {
        // Detach the old live page before publishing the next link. Otherwise
        // switching to a Feed story can briefly load its URL in the live profile.
        if (automaticWebsite) closeBrowser()
        column = null
        reload()
        resetDocument()
    }
    Connections {
        target: App
        function onArticleDetailsChanged() {
            if (pane.articleId <= 0) return
            pane.reload()
            if (!pane.info.id && pane.displayedContent) pane.resetDocument()
            // The default left Reader while its extraction runs: the result is only cached, as on a
            // return visit, and T works again at once.
            if (pane.readerAutomatic && pane.info.readingMode !== "reader") pane.readerLoading = pane.readerAutomatic = false
        }
        function onReaderReady(id) { if (id !== pane.articleId || pane.articleRemoved || !pane.readerLoading) return; pane.readerLoading = false; pane.selectContent(true); pane.crossFade() }
        function onHighlightsChanged(id) { if (String(id) === String(pane.articleId) && pane.shownDocument !== "") pane.placeHighlights() }
        function onReaderFailed(id, error) { if (id !== pane.articleId || pane.articleRemoved || !pane.readerLoading) return; pane.readerLoading = false; App.toast("Reader View: " + error) }
    }

    Connections {
        target: App.readLater
        function onPageFinished(id, error) {
            // A text may still arrive after an error: the page was also fetched by itself.
            if (id !== pane.articleId || pane.articleRemoved || (error && !pane.textLoading)) return
            pane.textLoading = false
            if (error) { App.toast("Could not get this page's text: " + error); return }
            // The other request may have brought it already: loading it anew would stop a video and hide its images.
            const content = App.articleContent(id, pane.readerView)
            if (pane.displayedContent && content.body === pane.displayedContent.body) return
            App.cacheSavedPage(id)
            pane.selectContent(pane.readerView)
            pane.crossFade()
        }
    }

    // The browser view's own profile, never the rendered article's: off the record (cookies and
    // storage last for the session only) and Chromium's user agent minus its "QtWebEngine/x" token,
    // so sites serve their normal page. Downloads are cancelled.
    WebEngineProfilePrototype { id: browserPrototype }
    WebEngineProfilePrototype { id: articlePrototype }
    ArticleImagePolicy { id: imagePolicy }
    property bool profileReady: false
    property WebEngineProfile browserProfile
    Component.onCompleted: {
        // instance() is only ready after the prototype completes. Never bind a
        // null profile into a WebEngineView while constructing the component.
        browserProfile = browserPrototype.instance()
        web.profile = articlePrototype.instance()
        web.profile.httpUserAgent = "Rill"
        imagePolicy.install(web.profile, App.offlineImages)
        profileReady = true
        if (articleId > 0) render()
        browserProfile.httpUserAgent = browserAgent(browserProfile.httpUserAgent)
    }
    // On a Mac, Chromium always names macOS 10.15.7. Some sites (zive.cz) answer that with an error if the Chrome version
    // is not a recent one, which Qt's never is. The oldest macOS that Rill runs on passes, and is the same for everyone.
    function browserAgent(ua) { return ua.replace(/\s*QtWebEngine\/\S+/, "").replace("Mac OS X 10_15_7", "Mac OS X 14_4") }
    Connections {
        target: pane.browserProfile
        function onDownloadRequested(download) { download.cancel() }
    }

    FocusInset { active: pane.showLine && pane.paneFocused }
    Item {
        anchors { left: parent.left; top: parent.top; bottom: parent.bottom }
        width: 24
        z: 20
        enabled: pane.stackMode
        // In stack mode the left 24 px is the reserved back-swipe zone (iOS/Reeder convention);
        // grabPermissions keeps any other handler beneath it from stealing this grab.
        DragHandler {
            id: edgeDrag
            target: null
            grabPermissions: PointerHandler.TakeOverForbidden
            xAxis.enabled: true; yAxis.enabled: false
            onTranslationChanged: if (active) pane.dragOffset = Math.max(0, translation.x)
            onActiveChanged: if (!active) { const pop = pane.dragOffset > 80; pane.dragOffset = 0; if (pop) pane.popRequested() }
        }
    }
    WheelHandler {
        id: swipeBack
        enabled: pane.stackMode
        acceptedDevices: PointerDevice.TouchPad
        orientation: Qt.Horizontal
        property real accumulated: 0
        onWheel: function(event) {
            if (Math.abs(event.pixelDelta.x) <= Math.abs(event.pixelDelta.y)) return     // scrolling, with some drift
            accumulated += event.pixelDelta.x
            if (accumulated > 120) { accumulated = 0; pane.popRequested() }
            swipeReset.restart()
        }
    }
    Timer { id: swipeReset; interval: 300; onTriggered: swipeBack.accumulated = 0 }

    Item {
        id: body
        clip: pane.macColumn
        anchors.fill: parent
        opacity: 1
        // anchors.fill pins y to the parent, so animating body.y directly is a no-op; a Translate
        // moves the painted content without touching the anchored geometry.
        transform: Translate { id: rise; y: 0 }
        // Article-in transition: fade + 8 px rise (spec §14).
        ParallelAnimation {
            id: enter
            NumberAnimation { target: body; property: "opacity"; from: 0; to: 1; duration: Style.d(Style.articleFade); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.almostLinear }
            NumberAnimation { target: rise; property: "y"; from: 8; to: 0; duration: Style.d(Style.articleIn); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint }
        }

        // Under everything else here, so it gets only what nothing else took: the title, and on a Mac the margins.
        WheelRelay {
            anchors { left: parent.left; right: parent.right; top: toolbarSpace.bottom; bottom: parent.bottom }
            page: web
        }
        Column {
            id: header
            anchors { top: toolbarSpace.bottom; topMargin: pane.height >= 500 ? 32 : 10 }
            x: pane.column ? pane.surfaceX(pane.column.surface || parent.width) + pane.column.left : 24
            width: Math.max(0, pane.column ? Math.min(pane.column.width, parent.width - x) : parent.width - 2 * x)
            opacity: pane.column || pane.loadFailed || !settle.running ? 1 : 0
            spacing: pane.height < 400 ? 4 : 7
            visible: pane.articleId > 0 && !pane.articleRemoved && !pane.browserOpen
            Item {
                width: parent.width
                // Fit complete lines in the remaining space. A single line of
                // fallback glyphs may be taller, so lay out the byline below the ink.
                height: headline.paintedHeight
                Text {
                    id: headline
                    objectName: "articleHeadline"
                    width: parent.width
                    // Reserve a full 40 px line at double spacing and its inset.
                    readonly property real available: pane.height - header.y - byline.height - header.spacing
                        - (tags.visible ? tags.height + header.spacing : 0)
                        - loadImages.height - loadImages.anchors.topMargin - 112
                    height: Math.min(implicitHeight, Math.max(minimumPixelSize, available))
                    text: pane.info.title || ""
                    textFormat: Text.PlainText
                    color: Theme.brightForeground
                    font.family: Style.desktop.readingFamily
                    readonly property bool macSans: Style.desktop.macOS && App.settings.readingStyle === "classic"
                    font.pixelSize: Math.max(Math.ceil(App.settings.readingFontSize * 1.6),
                                             Math.min(Style.px(macSans ? 32 : 38), Math.round(width / 12)))
                    font.weight: macSans ? Font.Bold : Font.Medium
                    wrapMode: Text.Wrap
                    // Drop lines before scaling the headline. A fallback font
                    // can be more than twice as tall as its nominal pixel size.
                    FontMetrics { id: titleMetrics; font: headline.font }
                    readonly property real naturalLine: Math.max(titleMetrics.height, titleMetrics.boundingRect(text.slice(0, 64)).height)
                    maximumLineCount: Math.max(1, Math.min(3, Math.floor(available / naturalLine)))
                    fontSizeMode: Text.VerticalFit
                    minimumPixelSize: Math.min(font.pixelSize, Style.px(12))
                    elide: Text.ElideRight
                }
                TapHandler { onTapped: pane.openInBrowser(false) }
                HoverHandler { cursorShape: Qt.PointingHandCursor }
            }
            Row {
                id: byline
                objectName: "articleByline"
                width: parent.width
                readonly property bool hasDetails: !!pane.info.author || !!pane.info.publishedAt
                readonly property color secondary: Style.readable(Theme.lightForeground, Theme.background)
                Text {
                    id: publication
                    objectName: "articleSource"
                    width: Math.min(Math.ceil(implicitWidth), byline.hasDetails ? byline.width / 2 : byline.width)
                    text: pane.info.feedTitle || ""
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    maximumLineCount: 1
                    color: Style.readable(Theme.accent, Theme.background)
                    font: Style.desktop.macOS ? Style.desktop.metadata.font : Style.desktop.label.font
                }
                Text {
                    id: separator
                    visible: !!publication.text && byline.hasDetails
                    text: "  ·  "
                    color: byline.secondary
                    font: publication.font
                }
                Text {
                    objectName: "articleDetails"
                    width: Math.max(0, byline.width - publication.width - (separator.visible ? separator.width : 0))
                    textFormat: Text.PlainText
                    horizontalAlignment: Text.AlignLeft
                    elide: Text.ElideRight
                    maximumLineCount: 1
                    color: byline.secondary
                    font: publication.font
                    text: {
                        const author = pane.info.author || ""
                        if (!pane.info.publishedAt) return author
                        const date = new Date(pane.info.publishedAt * 1000), locale = Qt.locale()
                        const pattern = locale.dateFormat(Locale.ShortFormat)
                        const order = pattern.startsWith("y") ? "yyyy MMM d" : pattern.startsWith("M") ? "MMM d, yyyy" : "d MMM yyyy"
                        const prefix = author ? author + "  ·  " : ""
                        const full = prefix + date.toLocaleString(locale, order + " " + locale.timeFormat(Locale.ShortFormat))
                        return Style.desktop.label.advanceWidth(full) <= width ? full : prefix + date.toLocaleString(locale, Locale.ShortFormat)
                    }
                }
            }
            Text {
                id: tags
                objectName: "articleTags"
                width: parent.width; elide: Text.ElideRight
                maximumLineCount: 1
                visible: pane.info.saved === true && (pane.info.tags || []).length > 0
                text: (pane.info.tags || []).join(", ")
                leftPadding: tagIcon.width + 6
                textFormat: Text.PlainText
                color: Theme.foreground; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(12)
                Icon { id: tagIcon; anchors.verticalCenter: parent.verticalCenter; source: Icons.tag; color: Theme.foreground }
                TapHandler { onTapped: pane.editTags() }
                HoverHandler { cursorShape: Qt.PointingHandCursor }
            }
        }
        Item {
            id: toolbarSpace
            width: parent.width
            height: pane.toolbarHost ? 0 : Style.toolbarHeight
        }
        ArticleToolbar {
            id: toolbar
            objectName: "articleToolbar"
            parent: pane.toolbarHost || toolbarSpace
            anchors.fill: parent
            visible: pane.articleId > 0 && !pane.articleRemoved
            info: pane.info
            readerView: pane.readerView
            readerLoading: pane.readerLoading || pane.textLoading
            bionic: App.settings.bionic
            onReaderToggled: pane.toggleReader()
            onBionicToggled: pane.toggleBionic()
            onStarToggled: pane.toggleStar()
            onReadToggled: pane.toggleRead()
            onOpenRequested: function(background) { pane.openInBrowser(background) }
            onCopyRequested: pane.copyLink()
            onReadLaterRequested: pane.addToReadLater()
            onTagsRequested: pane.editTags()
            onHighlightRequested: pane.highlightSelection(true)
        }
        ToolButton {
            objectName: "loadImagesOnce"
            id: loadImages
            anchors { horizontalCenter: parent.horizontalCenter; top: header.bottom; topMargin: visible ? 8 : 0 }
            visible: !!pane.displayedContent && !pane.automaticImages && !pane.imagesOnce
                     && !pane.awayFromArticle && !pane.loadFailed && !pane.rendererStopped
            enabled: !pane.readerLoading && !pane.transitioning && !web.loading
            targetGeneration: pane.renderGeneration
            width: Math.min(parent.width, Style.fit(pane.hasVideo ? 230 : 180))
            height: visible ? Style.fit(30) : 0
            glyph: pane.hasVideo ? "Load video and images once" : "Load images once"
            font.family: Style.desktop.uiFamily
            label: pane.hasVideo ? "Load the video and remote images for this article only" : "Load remote images for this article only"
            Accessible.name: glyph
            unmodifiedKeysOnly: true
            onClicked: {
                if (!visible || !enabled || pane.articleRemoved) return
                pane.forceActiveFocus()
                pane.articleFocusRequested()
                // Leaving the article before the place is read ends the request with it.
                pane.keepPlace(function(p) { pane.render(!pane.awayFromArticle, p) })
            }
        }
        Rectangle {
            id: screen
            parent: pane.screenHost || pane
            anchors.fill: parent
            z: 900                               // above everything but Main's own watch on presses
            color: pane.fullScreen ? "black" : "transparent"
        }
        // Chromium moves Tab between links by itself, and then on to the item beside its view.
        Item { activeFocusOnTab: true; onActiveFocusChanged: if (activeFocus && !pane.fullScreen) pane.webLeft(-1) }
        Item {
            id: webPlace
            // Move a centered surface during live Mac resizes. Resizing Chromium
            // for every extra pixel of empty margin can expose stale image tiles.
            // Use Chromium's own computed ch width plus the CSS body padding
            // and scrollbar space. Narrow panes and Fluid still reflow normally.
            width: pane.ownSurface ? Math.ceil((pane.surfaceLimit + 48 + 20) * web.zoomFactor) : parent.width
            x: pane.surfaceX(width)
            anchors { top: pane.articleId > 0 && !pane.articleRemoved ? loadImages.bottom : parent.top; bottom: parent.bottom }
        }
        WebEngineView {
            id: web
            parent: pane.fullScreen ? screen : webPlace
            anchors.fill: parent
            // Chromium includes potentially private resource URLs in CSP diagnostics.
            onJavaScriptConsoleMessage: function(level, message, line, source) {}
            clip: Style.desktop.macOS
            // Without an article this would be an empty page as large as the pane, and on a Mac Chromium leaves
            // part of it black for a moment when the window grows. A rejected loadHtml can leave the previous
            // article in Chromium.
            visible: pane.articleId > 0 && !pane.articleRemoved && !pane.browserOpen && !pane.loadFailed
            // A click gives the view focus, or Chromium drops clicks in cross-site iframes (embedded
            // players); Rill's window shortcuts still win over the focused view.
            activeFocusOnPress: true
            backgroundColor: pane.canvas(Style.desktop.macOS ? Qt.color("transparent") : Theme.background)   // see growingPage
            // Spec §10: JavaScript stays on so embedded players (their own origin, in iframes) work; the
            // article document's `script-src 'none'` CSP keeps feed HTML's scripts and on* handlers inert.
            settings.javascriptEnabled: true
            settings.javascriptCanOpenWindows: false
            settings.localContentCanAccessFileUrls: false
            settings.localStorageEnabled: false
            settings.pluginsEnabled: false
            settings.showScrollBars: false
            settings.fullScreenSupportEnabled: pane.hasVideo
            onFullScreenRequested: function(request) {
                if (!request.toggleOn) { request.accept(); return }
                const id = pane.articleId
                pane.windowedPlace = null
                runJavaScript(pane.readingPosition, WebEngineScript.ApplicationWorld, function(place) {
                    if (id !== pane.articleId || !pane.documentShown) return
                    pane.windowedPlace = place || null
                    pane.returnToPlace()                     // it may be over already
                })
                // After reject() Chromium would never ask again. So one that is refused is over at once instead.
                pane.refusesFullScreen = !pane.hasVideo || !pane.fullScreenAllowed || !pane.documentShown || pane.awayFromArticle
                                         || String(request.origin).replace(/\/$/, "") !== pane.playerOrigin
                if (!pane.refusesFullScreen) runJavaScript(pane.feedStyles + "(true)", WebEngineScript.ApplicationWorld)
                request.accept()
                if (!pane.refusesFullScreen) return
                fullScreenCancelled()
                pane.refusesFullScreen = false
            }
            // A pane animation can still resize a hidden or closing window.
            // Measure again on return, including when a Website closes.
            readonly property bool readerVisible: visible && !!Window.window && Window.window.visible
            onReaderVisibleChanged: if (readerVisible) Qt.callLater(pane.measureColumn)
            onWidthChanged: Qt.callLater(pane.measureColumn)
            onZoomFactorChanged: Qt.callLater(pane.measureColumn)
            onHeightChanged: pane.resumeSettlement()
            onContentsSizeChanged: pane.resumeSettlement()
            onNavigationRequested: function(request) {
                // The article body is set via setHtml (a data: URL) as the one navigation we
                // want the view to actually perform. Everything else — redirects, meta-refresh,
                // script-driven navigation, clicks — is cancelled; a clicked link is instead
                // opened in the system browser.
                const isInitialLoad = request.navigationType === WebEngineView.TypedNavigation && String(request.url).startsWith("data:")
                if (request.isMainFrame === false || isInitialLoad) return
                request.reject()
                if (request.navigationType === WebEngineView.LinkClickedNavigation) App.openInBrowser(String(request.url), false)
            }
            // Spec §10: a middle click (background-tab request) copies the link; any other new-window
            // request (a target=_blank link, shift-click) opens it in the browser like a plain click.
            onNewWindowRequested: function(request) {
                const u = request.requestedUrl.toString()
                if (request.destination === WebEngineNewWindowRequest.InNewBackgroundTab) App.copyLink(u)
                else App.openInBrowser(u, false)
            }
            onRenderProcessTerminated: function(status, exitCode) {
                if (!pane.stopped(status, exitCode)) return
                pane.rendererStopped = true
                pane.leaveFullScreen()
                if (pane.settling) pane.endPolling(pane.settling)   // no answer will come: drop the snapshot now
            }
            onLoadingChanged: function(change) {
                if (change.status === WebEngineView.LoadStartedStatus) { pane.loadFailed = false; pane.rendererStopped = false; return }
                if (change.status === WebEngineView.LoadStoppedStatus) return          // superseded by a newer load
                // A failed load can belong to a superseded story, even at the
                // same URL. Show the error without consuming the next render's
                // position, measurements or highlights. Only its marker can settle it.
                pane.loadFailed = change.status === WebEngineView.LoadFailedStatus && !!pane.settling
                if (pane.loadFailed) {
                    snapshotFade.restart()
                    // The previous article is still there, hidden, and could play on.
                    web.runJavaScript("(d => { const m = document.querySelector('head meta[name=\"rill-document\"]');"
                        + "if (m && Number(m.content) < d) document.body.replaceChildren() })(" + pane.settling.document + ")", WebEngineScript.ApplicationWorld)
                }
                else pane.resumeSettlement()
            }
        }
        Image {
            id: snapshot
            // As wide as the web view was when it was taken (0: as the pane), whatever its width is by now.
            property real surface: 0
            width: surface || parent.width
            x: pane.surfaceX(width)
            anchors { top: webPlace.top; bottom: webPlace.bottom }
            opacity: 0
            visible: opacity > 0 && !pane.browserOpen && !pane.loadFailed
            NumberAnimation { id: snapshotFade; target: snapshot; property: "opacity"; to: 0; duration: Style.d(200); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.almostLinear }
        }
        Text {
            anchors.centerIn: webPlace
            width: Math.min(420, parent.width - 48)
            visible: pane.loadFailed && !pane.browserOpen
            horizontalAlignment: Text.AlignHCenter; wrapMode: Text.WordWrap
            text: "This article is too large to display — press V to open it in the browser"
            color: Theme.foreground; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(13)
        }
        Text {
            objectName: "articleRemoved"
            anchors.centerIn: webPlace
            width: Math.min(420, parent.width - 48)
            visible: pane.articleRemoved && !pane.browserOpen
            horizontalAlignment: Text.AlignHCenter; wrapMode: Text.WordWrap
            text: "This article was removed from your library"
            color: pane.messageColor; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(13)
        }
        Text {
            objectName: "rendererStopped"
            anchors.centerIn: webPlace
            width: Math.min(420, parent.width - 48)
            visible: pane.rendererStopped && !pane.browserOpen
            horizontalAlignment: Text.AlignHCenter; wrapMode: Text.WordWrap
            text: "This article stopped displaying — click to reload"
            color: pane.messageColor; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(13)
            TapHandler { onTapped: { pane.rendererStopped = false; pane.render() } }
            HoverHandler { cursorShape: Qt.PointingHandCursor }
        }

        // ---- browser view ----------------------------------------------------------------
        // Created only while the page is shown: closing it destroys the page (audio and video stop).
        Rectangle { anchors.fill: browserLoader; color: pane.browser && !pane.pageStopped ? pane.browser.background : "transparent" }   // see pageBackground
        Loader {
            id: browserLoader
            anchors { left: parent.left; right: parent.right; top: toolbarSpace.bottom; bottom: parent.bottom }
            opacity: Style.desktop.macOS ? 0.998 : 1   // see pageBackground; Qt takes more than 0.999 for opaque
            active: pane.browserOpen && pane.browserUrl !== ""
            sourceComponent: WebEngineView {
                id: page
                // A click gives the page focus: without it Chromium drops clicks in cross-site
                // iframes, where most cookie-consent popups live. Rill's window shortcuts still win
                // over the focused page, so single keys, arrows and Space keep acting on Rill; the
                // cost (spec non-goal) is that a page form or search box can't be typed into.
                // White is the default of a browser. Pages with no CSS background
                // can otherwise paint black text on a dark theme.
                backgroundColor: pane.canvas(Qt.color("white"))
                activeFocusOnPress: true
                profile: pane.browserProfile
                // As for the article view: a live site's console output names its URLs and resources.
                onJavaScriptConsoleMessage: function(level, message, line, source) {
                    const [key, r, g, b] = message.split(" ", 4)
                    if (key !== backgroundKey) return
                    if (r !== "undo") background = Qt.rgba(r / 255, g / 255, b / 255, 1)
                    else if (g === "true") pane.edit("undo")
                    else App.undoMarkRead()
                }
                // Qt offers Undo on any page, typed in or not, so this asks the page whether a field has the keys.
                function undo() {
                    runJavaScript("(() => { let e = document.activeElement; while (e?.shadowRoot?.activeElement) e = e.shadowRoot.activeElement;"
                        + "console.log('" + backgroundKey + " undo ' + (!!e && (e.isContentEditable || /^(INPUT|TEXTAREA|IFRAME)$/.test(e.tagName)))) })()",
                        WebEngineScript.ApplicationWorld)
                }
                // The script logs its answer: Qt crashes when the reply to a callback finds the page closed.
                // The site cannot see the key, so it cannot answer for the script.
                property string backgroundKey: "rill" + Math.random()
                property color background: "transparent"
                readonly property string readBackground: pane.pageBackground + "('" + backgroundKey + "')"
                // First as a document starts, still empty and white, so that it never has the color of the page before it.
                userScripts.collection: pane.readsBackground ? [{ name: "background", sourceCode: readBackground,
                    injectionPoint: WebEngineScript.DocumentCreation, worldId: WebEngineScript.ApplicationWorld }] : []
                // Qt does not run that script in the first document of a new process, as another site gets one. With a new
                // key, a late answer from the old process does not count either.
                onRenderProcessPidChanged: if (pane.readsBackground) { background = "white"; backgroundKey = "rill" + Math.random() }
                onLoadProgressChanged: if (pane.readsBackground) runJavaScript(readBackground, WebEngineScript.ApplicationWorld)
                // A page can change its colors at any time, and once the window grows it is too late to ask.
                Timer {
                    interval: 1000; repeat: true; triggeredOnStart: true
                    running: pane.readsBackground && page.loadProgress > 0 && !pane.pageStopped && Qt.application.state === Qt.ApplicationActive
                    onTriggered: page.runJavaScript(page.readBackground, WebEngineScript.ApplicationWorld)
                }
                settings.javascriptEnabled: true
                settings.localStorageEnabled: true
                settings.javascriptCanOpenWindows: false
                settings.localContentCanAccessFileUrls: false
                settings.pluginsEnabled: false
                settings.fullScreenSupportEnabled: false
                settings.errorPageEnabled: false         // a failed load shows the pane's own message
                // Without this, a click on e.g. a steam:// or xdg custom-scheme link is handed to the
                // desktop's handler for it.
                settings.unknownUrlSchemePolicy: WebEngineSettings.DisallowUnknownUrlSchemes

                // Loads the open article's page when the article (or its link) changes, not when its
                // info is merely re-read (M, S, a sync), which would undo in-page navigation.
                property string loadedFor: ""
                function follow() {
                    const key = pane.articleId + " " + pane.browserUrl
                    if (!pane.browserLoads || pane.browserUrl === "" || key === loadedFor) return
                    loadedFor = key
                    pane.browserFailed = false
                    url = pane.browserUrl
                }
                Component.onCompleted: follow()
                Connections { target: pane; function onBrowserUrlChanged() { page.follow() } function onArticleIdChanged() { page.follow() } }

                // Only http(s) in the main frame; iframes (embedded players) are the page's business.
                onNavigationRequested: function(request) { if (request.isMainFrame !== false && !pane.isWebUrl(request.url)) request.reject() }
                onNewWindowRequested: function(request) { pane.openNewWindow(request.requestedUrl.toString(), request.destination, request.userInitiated) }
                // Camera, mic, location, notifications, screen capture...: always no. No files go in,
                // no full screen, no protocol handlers.
                onPermissionRequested: function(permission) { permission.deny() }
                onDesktopMediaRequested: function(request) { request.cancel() }
                onFileDialogRequested: function(request) { request.accepted = true; request.dialogReject() }
                onFullScreenRequested: function(request) { request.reject() }
                onRegisterProtocolHandlerRequested: function(request) { request.reject() }
                // An HTTP error page (404, a bot check) still renders the site's own page; only a load
                // that produced nothing shows the message.
                onRenderProcessTerminated: function(status, exitCode) { if (page === pane.browser && pane.stopped(status, exitCode)) pane.pageStopped = true }
                onLoadingChanged: function(change) {
                    if (page !== pane.browser) return
                    // Only a first load that produced nothing falls back; an HTTP error status still
                    // renders the site's page, and later in-page navigation is the page's business.
                    const nothing = change.status === WebEngineView.LoadFailedStatus && change.errorDomain !== WebEngineLoadingInfo.HttpStatusCodeDomain
                    if (nothing && pane.websiteFallback) {
                        pane.closeBrowser()
                        App.toast("Could not load website. Showing feed text.")
                        return
                    }
                    if (change.status !== WebEngineView.LoadStartedStatus) pane.websiteFallback = false   // finished, failed or stopped
                    if (change.status === WebEngineView.LoadStartedStatus) pane.pageStopped = false
                    if (change.status === WebEngineView.LoadStartedStatus || change.status === WebEngineView.LoadSucceededStatus) pane.browserFailed = false
                    else if (change.status === WebEngineView.LoadFailedStatus && change.errorDomain !== WebEngineLoadingInfo.HttpStatusCodeDomain) pane.browserFailed = true
                }
            }
        }
        Item { activeFocusOnTab: true; onActiveFocusChanged: if (activeFocus && !pane.fullScreen) pane.webLeft(1) }
        Rectangle {
            id: progress
            anchors { left: browserLoader.left; top: browserLoader.top }
            height: 2
            z: 1
            visible: pane.browser !== null && pane.browser.loading
            width: pane.browser ? browserLoader.width * pane.browser.loadProgress / 100 : 0
            color: Theme.accent
            Behavior on width { NumberAnimation { duration: Style.d(Style.fade); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint } }
        }
        Text {
            anchors.centerIn: browserLoader
            width: Math.min(420, browserLoader.width - 48)
            visible: pane.browserOpen && !pane.atStop && (pane.browserFailed || pane.browserUrl === "")
            horizontalAlignment: Text.AlignHCenter; wrapMode: Text.WordWrap
            text: pane.browserUrl === "" ? "This article has no web page" : "This page could not be loaded — press V to open it in the browser"
            color: pane.messageColor; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(13)
        }
        Text {
            objectName: "pageStopped"
            anchors.centerIn: browserLoader
            width: Math.min(420, browserLoader.width - 48)
            visible: pane.browserOpen && pane.pageStopped && pane.browser !== null
            horizontalAlignment: Text.AlignHCenter; wrapMode: Text.WordWrap
            text: "This page stopped unexpectedly — click to reload, or press V to open it in the browser"
            color: pane.messageColor; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(13)
            TapHandler { onTapped: { pane.pageStopped = false; pane.browser.reload() } }
            HoverHandler { cursorShape: Qt.PointingHandCursor }
        }
        Text {
            objectName: "articlePrompt"
            anchors.centerIn: parent
            visible: pane.articleId <= 0 && pane.showPrompt && !pane.namesView
            text: "Select an article"
            color: pane.messageColor; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(13)
        }
        Column {
            objectName: "viewStop"
            anchors.centerIn: parent
            width: Math.min(420, parent.width - 48)
            visible: pane.namesView
            spacing: 4
            Text {
                objectName: "viewStopTitle"
                width: parent.width
                text: App.sidebar.heldTitle
                textFormat: Text.PlainText
                horizontalAlignment: Text.AlignHCenter; wrapMode: Text.Wrap; maximumLineCount: 3; elide: Text.ElideRight
                color: Theme.brightForeground; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(18); font.weight: Font.DemiBold
            }
            Text {
                objectName: "viewStopCount"
                readonly property int count: App.sidebar.heldCount
                width: parent.width
                text: (count || "No") + (App.viewMode === 2 ? " starred" : " unread") + (count === 1 ? " article" : " articles")
                horizontalAlignment: Text.AlignHCenter; wrapMode: Text.WordWrap
                color: pane.messageColor; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(13)
            }
        }
    }
}
