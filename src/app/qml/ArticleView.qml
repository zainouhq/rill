import QtQuick
import QtWebEngine
import Rill

Rectangle {
    id: pane
    color: Theme.background
    property bool paneFocused: false
    property var articleId: 0
    property var info: ({})
    // Deleted or pruned while open: nothing to show or act on until the next selection.
    readonly property bool articleRemoved: articleId > 0 && !info.id
    property bool readerView: false
    readonly property bool automaticImages: App.settings.remoteImages
    property bool imagesOnce: false
    readonly property bool awayFromArticle: browserOpen || (stackMode && !paneFocused)
    onAwayFromArticleChanged: if (awayFromArticle && imagesOnce) render()
    onAutomaticImagesChanged: if (displayedContent) render()
    property bool readerLoading: false
    property bool readerAutomatic: false     // readerLoading waits only on the feed's Reader default, not on T
    property bool loadFailed: false          // the article document itself failed to load (e.g. over Chromium's ~2 MB data: URL cap)
    property var fadeFor: 0                  // article whose pending load ends the snapshot cross-fade
    signal articleFocusRequested()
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
    function scrollTarget() { return browserOpen ? browser : web }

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
    // At the end of a live page Space stays put: jumping to the next article there would surprise.
    function pageDown() {
        const v = scrollTarget(), live = browserOpen, id = articleId
        if (v) v.runJavaScript(scrollScript(1, "innerHeight*0.9"), WebEngineScript.ApplicationWorld, function(atEnd) { if (atEnd === true && !live && !pane.browserOpen && id === pane.articleId) pane.reachedEnd() })
    }
    function pageUp() { const v = scrollTarget(); if (v) v.runJavaScript(scrollScript(-1, "innerHeight*0.9"), WebEngineScript.ApplicationWorld) }
    // Down/Up: `dir` lines down (> 0) or up, stopping at either end (no next article, unlike Space).
    function scrollLines(dir) { const v = scrollTarget(); if (v) v.runJavaScript(scrollScript(dir, lineStep), WebEngineScript.ApplicationWorld); linesScrolled(dir) }
    function openInBrowser(background) { if (info.url) App.openInBrowser(info.url, background) }
    function copyLink() { if (info.url) App.copyLink(info.url) }
    function addToReadLater() { if (info.url) App.addReadLater(info.url) }
    // Toggle from the store's current state, then re-read it: the open article need not be in the
    // current list (or may just have left it), so no list-model signal is guaranteed to refresh `info`.
    function toggleRead() { if (articleId > 0 && !articleRemoved) { App.setRead(articleId, !App.articleDetails(articleId).isRead); reload() } }
    function toggleStar() { if (articleId > 0 && !articleRemoved) { App.setStarred(articleId, !App.articleDetails(articleId).isStarred); reload() } }
    function toggleBionic() { App.settings.bionic = !App.settings.bionic }   // re-rendered through renderKey
    // Theme, font, size, spacing, column width and Bionic only restyle the displayed copy, so a grant
    // carries over, and the reader stays at the same place in the article (see readingPosition).
    function rerender() {
        if (articleId <= 0 || renderKey === renderedKey) return
        // Chromium can drop or merge a load that replaces one still in flight, so a restyle waits for
        // the current document to finish loading and then restyles once to the latest settings.
        if (documentLoading) { restyleQueued = true; restyleWait.restart(); return }
        // Until a restyle's document is back at the reader's place, the shown document may still be
        // at its top: the next restyle carries that place on instead of reading it again.
        const pending = pendingPosition && pendingPosition.id === articleId ? pendingPosition.position : null
        if (pending || !displayedContent || web.loading || loadFailed || rendererStopped) { crossFade(true, pending); return }
        transitioning = true
        const id = articleId
        const generation = ++renderGeneration
        const proceed = function(position) {
            if (id !== pane.articleId || generation !== pane.renderGeneration) return
            positionTimeout.stop()
            pane.crossFade(true, position || null)
        }
        positionTimeout.proceed = proceed
        positionTimeout.restart()
        web.runJavaScript(readingPosition, WebEngineScript.ApplicationWorld, proceed)
    }
    property bool documentLoading: false     // a render's document has not finished loading yet
    property bool restyleQueued: false
    // A load that never reports its end does not hold restyles back for good.
    Timer { id: restyleWait; interval: 2000; onTriggered: if (pane.restyleQueued) { pane.documentLoading = false; pane.restyleQueued = false; pane.rerender() } }
    // A page that never answers (its renderer just stopped, say) still gets restyled, from the top.
    Timer { id: positionTimeout; interval: 1000; property var proceed: null; onTriggered: if (proceed) proceed(null) }
    // Fades the snapshot even if the restore never answers, as the load itself used to.
    Timer { id: fadeFallback; interval: 300; onTriggered: snapshotFade.restart() }

    // A restyle reflows the article. Before it, readingPosition notes the innermost block at the
    // top of the viewport by its index among the article's blocks, and how far into it the reader
    // is. In the gap above the next block (also inside a wrapper such as Reader View's page div,
    // whose images and code do not reflow) it notes how far above that block the top is instead.
    // The new document scrolls back there once it has loaded. Bionic's markup is inline, so the
    // blocks and their order stay the same with it on or off. Both scripts run in the
    // ApplicationWorld, which the document's script-src 'none' does not govern.
    readonly property string blockSelector: ".rill-body :is(p, li, dt, dd, h1, h2, h3, h4, h5, h6, pre, blockquote, figure, figcaption, img, video, iframe, table, tr, hr, div, section, article, header, footer, aside)"
    // Writable only as a test seam, like browserLoads.
    property string readingPosition: "(function(){const r=document.scrollingElement||document.documentElement;if(r.scrollTop<=0)return null;"
        + "const all=document.querySelectorAll('" + blockSelector + "');let at=-1,top=-Infinity,next=-1,nextTop=Infinity;"
        + "for(let i=0;i<all.length;++i){const b=all[i].getBoundingClientRect();if(b.height<=0||b.bottom<=0)continue;"
        + "if(b.top<=0){if(b.top>=top){at=i;top=b.top}}else if(b.top<nextTop){next=i;nextTop=b.top}}"
        + "if(at>=0&&!(next>=0&&all[at].contains(all[next]))){const b=all[at].getBoundingClientRect();return {index:at,count:all.length,into:-b.top/b.height}}"
        + "if(next>=0)return {index:next,count:all.length,gap:nextTop};"
        + "return {fraction:r.scrollTop/r.scrollHeight}})()"
    // Answers whether `document` (a render's mark) is the document it ran in; only then is it restored.
    function restorePosition(position, document) {
        return "(function(p,d){const m=document.querySelector('head meta[name=\"rill-document\"]');if(!m||m.content!==String(d))return false;"
             + "const r=document.scrollingElement||document.documentElement;"
             + "if(p.fraction!==undefined){r.scrollTop=p.fraction*r.scrollHeight;return true}"
             + "const all=document.querySelectorAll('" + blockSelector + "');if(all.length!==p.count||!all[p.index])return true;"
             + "const b=all[p.index].getBoundingClientRect(),y=r.scrollTop+b.top;"
             + "r.scrollTop=p.gap!==undefined?y-p.gap:y+p.into*b.height;return true})(" + JSON.stringify(position) + "," + document + ")"
    }
    // {id, position, document}: the reader's place in this article, set by a restyle's render and
    // kept until that render's own document has been scrolled back there. Any other render clears it.
    property var pendingPosition: null
    function toggleReader() {
        // From the web page, T closes it and shows the Reader View (already shown: just close).
        if (browserOpen) { closeBrowser(true); if (readerView) return }
        if (articleId <= 0 || articleRemoved || readerLoading) return
        if (readerView) { selectContent(false); crossFade(); return }
        if (App.hasReaderHtml(articleId)) { selectContent(true); crossFade(); return }
        readerLoading = true
        readerAutomatic = false
        App.requestReader(articleId)
    }

    // Snapshot cross-fade: grab the current page, load the new document underneath, fade the snapshot
    // out once that load has finished (onLoadingChanged), not before the new page exists.
    // Guarded against the article changing while grabToImage's callback is still pending (async):
    // any other render, including a revocation, moves the generation on and drops the callback.
    // Without keepGrant a grant ends at once, before any snapshot.
    property int renderGeneration: 0
    property bool transitioning: false
    function crossFade(keepGrant = false, position = null) {
        transitioning = true
        const once = keepGrant && imagesOnce
        if ((imagesOnce && !once) || Style.reduceMotion || articleId <= 0) { render(once, position); return }
        const id = articleId
        const generation = ++renderGeneration
        const grabbing = web.grabToImage(function(result) {
            if (id !== pane.articleId || generation !== pane.renderGeneration) return
            snapshot.source = result.url
            snapshot.opacity = 1
            pane.fadeFor = id
            render(once, position)
        })
        if (!grabbing) render(once, position)    // e.g. window not shown: no snapshot, but still render
    }
    // Refresh can replace the stored URL and body under the same ID. Only a new
    // selection or mode switch reads a new copy. Grant and revoke on the same one.
    property var displayedContent: null
    function selectContent(reader) {
        readerView = reader
        const content = articleId > 0 ? App.articleContent(articleId, reader) : null
        displayedContent = content && content.body !== undefined ? content : null
    }
    function render(once = false, position = null) {
        if (!profileReady) return
        ++renderGeneration
        transitioning = false
        positionTimeout.stop()
        pendingPosition = position && articleId > 0 ? { id: articleId, position: position, document: renderGeneration } : null
        imagesOnce = once
        imagePolicy.setImagePolicy(!!displayedContent && automaticImages, once)
        renderedKey = renderKey
        restyleQueued = false
        restyleWait.stop()
        documentLoading = !!displayedContent
        if (!displayedContent) { web.loadHtml("", ""); return }
        // The rill-document mark tells a restore which render's document it is running in: a load
        // can report success after the next render has already replaced its document.
        web.loadHtml(App.renderArticle(displayedContent, once).replace("<head>", '<head><meta name="rill-document" content="' + renderGeneration + '">'),
                     displayedContent.baseUrl)
    }

    // Theme, reading font, size, line spacing, column width and Bionic changes re-render the open article (spec §15). App.settings
    // has one `changed` signal for every key, so only a change in these values counts, compared with
    // what the shown document was rendered with; callLater folds a theme reload and a settings change
    // arriving together into one render.
    property int themeGeneration: 0
    property string renderedKey: ""
    readonly property string renderKey: [themeGeneration, App.settings.readingFont, App.settings.readingFontSize, App.settings.readingLineHeight,
                                         App.settings.readingMeasure, App.settings.bionic].join("|")
    onRenderKeyChanged: Qt.callLater(pane.rerender)
    Connections { target: Theme; function onChanged() { pane.themeGeneration++ } }

    function resetDocument() {
        if (!info.id) closeBrowser()
        const reader = info.readingMode === "reader"
        const website = info.readingMode === "website"
        // A pending manual request can finish on a return visit. A Website
        // selection only caches that result until the user asks for Reader.
        readerLoading = !!info.id && !website && App.manualReaderPending(articleId)
        readerAutomatic = false
        snapshotFade.stop()
        snapshot.opacity = 0
        snapshot.source = ""
        fadeFor = 0
        selectContent(reader && App.hasReaderHtml(articleId))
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
        function onReaderFailed(id, error) { if (id !== pane.articleId || pane.articleRemoved || !pane.readerLoading) return; pane.readerLoading = false; App.toast("Reader View: " + error) }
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
        imagePolicy.install(web.profile)
        profileReady = true
        if (articleId > 0) render()
        browserProfile.httpUserAgent = browserProfile.httpUserAgent.replace(/\s*QtWebEngine\/\S+/, "")
    }
    Connections {
        target: pane.browserProfile
        function onDownloadRequested(download) { download.cancel() }
    }

    FocusInset { active: pane.paneFocused }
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
        onWheel: function(event) { accumulated += event.pixelDelta.x; if (accumulated > 120) { accumulated = 0; pane.popRequested() } swipeReset.restart() }
    }
    Timer { id: swipeReset; interval: 300; onTriggered: swipeBack.accumulated = 0 }

    Item {
        id: body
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

        Column {
            id: header
            anchors { left: parent.left; right: parent.right; top: parent.top; margins: 24 }
            spacing: 6
            visible: pane.articleId > 0 && !pane.articleRemoved && !pane.browserOpen
            Text {
                width: parent.width; text: pane.info.title || ""; textFormat: Text.PlainText; color: Theme.brightForeground; font.family: Theme.fontFamily; font.pixelSize: Style.px(20); font.bold: true; wrapMode: Text.Wrap; maximumLineCount: 3; elide: Text.ElideRight
                TapHandler { onTapped: pane.openInBrowser(false) }
                HoverHandler { cursorShape: Qt.PointingHandCursor }
            }
            Text {
                width: parent.width; elide: Text.ElideRight
                text: [pane.info.feedTitle, pane.info.author, pane.info.publishedAt ? new Date(pane.info.publishedAt * 1000).toLocaleString(Qt.locale(), Locale.ShortFormat) : ""].filter(function(s) { return !!s }).join("  ·  ")
                textFormat: Text.PlainText
                color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: Style.px(12)
            }
        }
        ArticleToolbar {
            id: toolbar
            objectName: "articleToolbar"
            // On the web page the header goes and the toolbar moves up, still in reach of the mouse.
            anchors { left: parent.left; right: parent.right; top: pane.browserOpen ? parent.top : header.bottom; topMargin: pane.browserOpen ? 0 : 12 }
            visible: pane.articleId > 0 && !pane.articleRemoved
            info: pane.info
            readerView: pane.readerView
            readerLoading: pane.readerLoading
            bionic: App.settings.bionic
            onReaderToggled: pane.toggleReader()
            onBionicToggled: pane.toggleBionic()
            onStarToggled: pane.toggleStar()
            onReadToggled: pane.toggleRead()
            onOpenRequested: function(background) { pane.openInBrowser(background) }
            onCopyRequested: pane.copyLink()
            onReadLaterRequested: pane.addToReadLater()
        }
        ToolButton {
            objectName: "loadImagesOnce"
            id: loadImages
            anchors { horizontalCenter: parent.horizontalCenter; top: toolbar.bottom }
            visible: !!pane.displayedContent && !pane.automaticImages && !pane.imagesOnce
                     && !pane.awayFromArticle && !pane.loadFailed && !pane.rendererStopped
            enabled: !pane.readerLoading && !pane.transitioning && !web.loading
            activateSpaceOnRelease: true
            targetGeneration: pane.renderGeneration
            width: Math.min(parent.width, Style.fit(180))
            height: visible ? Style.fit(30) : 0
            glyph: "Load images once"
            label: "Load remote images for this article only"
            Accessible.name: glyph
            unmodifiedKeysOnly: true
            Keys.onShortcutOverride: event => {
                if (event.modifiers & ~Qt.KeypadModifier) return
                if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter || event.key === Qt.Key_Space)
                    event.accepted = true
            }
            onClicked: {
                if (!visible || !enabled || pane.articleRemoved) return
                pane.forceActiveFocus()
                pane.articleFocusRequested()
                pane.render(true)
            }
        }
        WebEngineView {
            id: web
            // Chromium includes potentially private resource URLs in CSP diagnostics.
            onJavaScriptConsoleMessage: function(level, message, line, source) {}
            anchors { left: parent.left; right: parent.right; top: pane.articleId > 0 && !pane.articleRemoved ? loadImages.bottom : parent.top; bottom: parent.bottom }
            visible: !pane.browserOpen               // kept loaded underneath, so closing the page is instant
            // A click gives the view focus, or Chromium drops clicks in cross-site iframes (embedded
            // players); Rill's window shortcuts still win over the focused view.
            activeFocusOnPress: true
            backgroundColor: Theme.background
            // Spec §10: JavaScript stays on so embedded players (their own origin, in iframes) work; the
            // article document's `script-src 'none'` CSP keeps feed HTML's scripts and on* handlers inert.
            settings.javascriptEnabled: true
            settings.javascriptCanOpenWindows: false
            settings.localContentCanAccessFileUrls: false
            settings.localStorageEnabled: false
            settings.pluginsEnabled: false
            settings.showScrollBars: false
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
            onRenderProcessTerminated: function(status, exitCode) { if (pane.stopped(status, exitCode)) pane.rendererStopped = true }
            onLoadingChanged: function(change) {
                if (change.status === WebEngineView.LoadStartedStatus) { pane.loadFailed = false; pane.rendererStopped = false; return }
                if (change.status === WebEngineView.LoadStoppedStatus) return          // superseded by a newer load
                pane.loadFailed = change.status === WebEngineView.LoadFailedStatus && pane.articleId > 0
                pane.documentLoading = false
                const restore = pane.pendingPosition
                const fade = pane.fadeFor > 0 && pane.fadeFor === pane.articleId
                if (fade) pane.fadeFor = 0
                if (restore && change.status === WebEngineView.LoadSucceededStatus && restore.id === pane.articleId) {
                    // The snapshot covers the new document until it is back at the reader's place.
                    if (fade) fadeFallback.restart()
                    runJavaScript(pane.restorePosition(restore.position, restore.document), WebEngineScript.ApplicationWorld, function(restored) {
                        if (restored !== true) return            // an older document; its successor restores
                        if (pane.pendingPosition === restore) pane.pendingPosition = null
                        if (!fade) return
                        fadeFallback.stop()
                        snapshotFade.restart()
                    })
                } else {
                    if (restore && change.status === WebEngineView.LoadFailedStatus) pane.pendingPosition = null
                    if (fade) snapshotFade.restart()
                }
                // After the restore above: the queued restyle carries the same place on.
                if (pane.restyleQueued) { pane.restyleQueued = false; restyleWait.stop(); Qt.callLater(pane.rerender) }
            }
        }
        Image {
            id: snapshot
            anchors.fill: web
            opacity: 0
            visible: opacity > 0 && !pane.browserOpen
            NumberAnimation { id: snapshotFade; target: snapshot; property: "opacity"; to: 0; duration: Style.d(200); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.almostLinear }
        }
        Text {
            anchors.centerIn: web
            width: Math.min(420, web.width - 48)
            visible: pane.loadFailed && !pane.browserOpen
            horizontalAlignment: Text.AlignHCenter; wrapMode: Text.WordWrap
            text: "This article is too large to display — press V to open it in the browser"
            color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: Style.px(13)
        }
        Text {
            objectName: "articleRemoved"
            anchors.centerIn: web
            width: Math.min(420, web.width - 48)
            visible: pane.articleRemoved && !pane.browserOpen
            horizontalAlignment: Text.AlignHCenter; wrapMode: Text.WordWrap
            text: "This article was removed from your library"
            color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: Style.px(13)
        }
        Text {
            objectName: "rendererStopped"
            anchors.centerIn: web
            width: Math.min(420, web.width - 48)
            visible: pane.rendererStopped && !pane.browserOpen
            horizontalAlignment: Text.AlignHCenter; wrapMode: Text.WordWrap
            text: "This article stopped displaying — click to reload"
            color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: Style.px(13)
            TapHandler { onTapped: { pane.rendererStopped = false; pane.render() } }
            HoverHandler { cursorShape: Qt.PointingHandCursor }
        }

        // ---- browser view ----------------------------------------------------------------
        // Created only while the page is shown: closing it destroys the page (audio and video stop).
        Loader {
            id: browserLoader
            anchors { left: parent.left; right: parent.right; top: toolbar.bottom; bottom: parent.bottom }
            active: pane.browserOpen && pane.browserUrl !== ""
            sourceComponent: WebEngineView {
                id: page
                // A click gives the page focus: without it Chromium drops clicks in cross-site
                // iframes, where most cookie-consent popups live. Rill's window shortcuts still win
                // over the focused page, so single keys, arrows and Space keep acting on Rill; the
                // cost (spec non-goal) is that a page form or search box can't be typed into.
                activeFocusOnPress: true
                backgroundColor: Theme.background
                profile: pane.browserProfile
                // As for the article view: a live site's console output names its URLs and resources.
                onJavaScriptConsoleMessage: function(level, message, line, source) {}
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
            visible: pane.browserOpen && (pane.browserFailed || pane.browserUrl === "")
            horizontalAlignment: Text.AlignHCenter; wrapMode: Text.WordWrap
            text: pane.browserUrl === "" ? "This article has no web page" : "This page could not be loaded — press V to open it in the browser"
            color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: Style.px(13)
        }
        Text {
            objectName: "pageStopped"
            anchors.centerIn: browserLoader
            width: Math.min(420, browserLoader.width - 48)
            visible: pane.browserOpen && pane.pageStopped && pane.browser !== null
            horizontalAlignment: Text.AlignHCenter; wrapMode: Text.WordWrap
            text: "This page stopped unexpectedly — click to reload, or press V to open it in the browser"
            color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: Style.px(13)
            TapHandler { onTapped: { pane.pageStopped = false; pane.browser.reload() } }
            HoverHandler { cursorShape: Qt.PointingHandCursor }
        }
        Text {
            anchors.centerIn: parent
            visible: pane.articleId <= 0
            text: "Select an article"
            color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: Style.px(13)
        }
    }
}
