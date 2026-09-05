import QtQuick
import QtWebEngine
import Rill

Rectangle {
    id: pane
    color: Theme.background
    property bool paneFocused: false
    property int articleId: 0
    property var info: ({})
    property bool readerView: false
    property bool readerLoading: false
    signal reachedEnd()

    // Stack mode: drag from the left edge to pop. Main.qml binds x: paneX + dragOffset.
    property bool stackMode: false
    property real dragOffset: 0
    property bool dragging: edgeDrag.active
    signal popRequested()

    function reload() { info = articleId > 0 ? App.articleDetails(articleId) : ({}) }
    function pageDown() { web.runJavaScript("window.rill ? window.rill.pageDown() : true", WebEngineScript.ApplicationWorld, function(atEnd) { if (atEnd === true) pane.reachedEnd() }) }
    function pageUp() { web.runJavaScript("window.rill && window.rill.pageUp()", WebEngineScript.ApplicationWorld) }
    function openInBrowser(background) { if (info.url) App.openInBrowser(info.url, background) }
    function copyLink() { if (info.url) App.copyLink(info.url) }
    function addToReadLater() { if (info.url) App.addReadLater(info.url) }
    function toggleRead() { if (articleId > 0) App.setRead(articleId, !info.isRead) }
    function toggleStar() { if (articleId > 0) App.setStarred(articleId, !info.isStarred) }
    function toggleBionic() { App.settings.bionic = !App.settings.bionic; crossFadeTo(readerView) }
    function toggleReader() {
        if (articleId <= 0 || readerLoading) return
        if (readerView) { readerView = false; crossFadeTo(false); return }
        if (App.hasReaderHtml(articleId)) { readerView = true; crossFadeTo(true); return }
        readerLoading = true
        App.requestReader(articleId)
    }

    // Snapshot cross-fade: grab the current page, load the new document underneath, fade the snapshot out.
    // Guarded against the article changing while grabToImage's callback is still pending (async).
    function crossFadeTo(reader) {
        if (Style.reduceMotion || articleId <= 0) { load(reader); return }
        const id = articleId
        const wantReader = reader
        web.grabToImage(function(result) {
            if (id !== pane.articleId) return
            snapshot.source = result.url
            snapshot.opacity = 1
            load(wantReader)
            snapshotFade.restart()
        })
    }
    function load(reader) {
        if (articleId <= 0) { web.loadHtml("", ""); return }
        web.loadHtml(App.articleHtml(articleId, reader), info.url ? info.url : "")
    }

    onArticleIdChanged: {
        reload()
        readerLoading = false
        snapshotFade.stop()
        snapshot.opacity = 0
        readerView = info.alwaysReaderView === true && App.hasReaderHtml(articleId)
        if (info.alwaysReaderView === true && !readerView && articleId > 0) { readerLoading = true; App.requestReader(articleId) }
        load(readerView)
        if (articleId > 0) enter.restart()
    }
    Connections { target: App.articles; function onDataChanged() { pane.reload() } }
    Connections {
        target: App
        function onReaderReady(id) { if (id !== pane.articleId) return; pane.readerLoading = false; pane.readerView = true; pane.crossFadeTo(true) }
        function onReaderFailed(id, error) { if (id !== pane.articleId) return; pane.readerLoading = false; App.toast("Reader View: " + error) }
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
            visible: pane.articleId > 0
            Text {
                width: parent.width; text: pane.info.title || ""; color: Theme.brightForeground; font.family: Theme.fontFamily; font.pixelSize: 20; font.bold: true; wrapMode: Text.WordWrap
                TapHandler { onTapped: pane.openInBrowser(false) }
                HoverHandler { cursorShape: Qt.PointingHandCursor }
            }
            Text {
                width: parent.width; elide: Text.ElideRight
                text: [pane.info.feedTitle, pane.info.author, pane.info.publishedAt ? new Date(pane.info.publishedAt * 1000).toLocaleString(Qt.locale(), Locale.ShortFormat) : ""].filter(function(s) { return !!s }).join("  ·  ")
                color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: 12
            }
        }
        ArticleToolbar {
            id: toolbar
            anchors { left: parent.left; right: parent.right; top: header.bottom; topMargin: 12 }
            visible: pane.articleId > 0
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
        WebEngineView {
            id: web
            anchors { left: parent.left; right: parent.right; top: pane.articleId > 0 ? toolbar.bottom : parent.top; bottom: parent.bottom }
            activeFocusOnPress: false
            backgroundColor: Theme.background
            settings.javascriptCanOpenWindows: false
            settings.localStorageEnabled: false
            settings.pluginsEnabled: false
            settings.showScrollBars: false
            // Deviation from brief: Qt 6.11 QML cannot instantiate `WebEngineScript { }` directly,
            // so userScripts.collection is built from a plain JS object literal instead. Also,
            // Qt 6.11 prints a WebEngineProfile deprecation notice suggesting WebEngineProfilePrototype,
            // but that type (QtWebEngine 6.9) has no offTheRecord/httpUserAgent/userScripts properties
            // in this Qt version, so it is not a drop-in replacement; WebEngineProfile is kept.
            profile: WebEngineProfile {
                offTheRecord: true
                httpUserAgent: "Rill"
                userScripts.collection: [
                    { sourceUrl: "qrc:/rill/reader/rill-reader.js", injectionPoint: WebEngineScript.DocumentCreation, worldId: WebEngineScript.ApplicationWorld, runsOnSubFrames: false }
                ]
            }
            onNavigationRequested: function(request) {
                // The article body is set via setHtml (a data: URL) as the one navigation we
                // want the view to actually perform. Everything else — redirects, meta-refresh,
                // script-driven navigation, clicks — is cancelled; a clicked link is instead
                // opened in the system browser.
                const isInitialLoad = request.navigationType === WebEngineView.TypedNavigation && String(request.url).startsWith("data:")
                if (request.isMainFrame === false || isInitialLoad) return
                request.action = WebEngineNavigationRequest.IgnoreRequest
                if (request.navigationType === WebEngineView.LinkClickedNavigation) App.openInBrowser(String(request.url), false)
            }
            onNewWindowRequested: function(request) { App.copyLink(request.requestedUrl.toString()) }
        }
        Image {
            id: snapshot
            anchors.fill: web
            opacity: 0
            visible: opacity > 0
            NumberAnimation { id: snapshotFade; target: snapshot; property: "opacity"; to: 0; duration: Style.d(200); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.almostLinear }
        }
        Text {
            anchors.centerIn: parent
            visible: pane.articleId <= 0
            text: "Select an article"
            color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: 13
        }
    }
}
