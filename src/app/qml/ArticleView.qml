import QtQuick
import QtWebEngine
import Rill

Rectangle {
    id: pane
    color: Theme.background
    property bool paneFocused: false
    property int articleId: 0
    property var info: ({})
    property int version: 0

    function reload() { info = articleId > 0 ? App.articleDetails(articleId) : ({}) }
    function pageDown() { web.runJavaScript("window.rill ? window.rill.pageDown() : true", WebEngineScript.ApplicationWorld, function(atEnd) { if (atEnd === true) pane.reachedEnd() }) }
    function pageUp() { web.runJavaScript("window.rill && window.rill.pageUp()", WebEngineScript.ApplicationWorld) }
    function openInBrowser(background) { if (info.url) App.openInBrowser(info.url, background) }
    function copyLink() { if (info.url) App.copyLink(info.url) }
    signal reachedEnd()

    onArticleIdChanged: { reload(); load() }
    function load() {
        if (articleId <= 0) { web.loadHtml("", ""); return }
        web.expectedUrl = info.url ? info.url : "about:blank"
        web.loadHtml(App.articleHtml(articleId, false), info.url ? info.url : "")
    }
    Connections { target: App.articles; function onDataChanged() { pane.reload() } }

    FocusInset { active: pane.paneFocused }

    Column {
        id: header
        anchors { left: parent.left; right: parent.right; top: parent.top; margins: 24 }
        spacing: 6
        visible: pane.articleId > 0
        Text { width: parent.width; text: pane.info.title || ""; color: Theme.brightForeground; font.family: Theme.fontFamily; font.pixelSize: 20; font.bold: true; wrapMode: Text.WordWrap }
        Text {
            width: parent.width; elide: Text.ElideRight
            text: [pane.info.feedTitle, pane.info.author, pane.info.publishedAt ? new Date(pane.info.publishedAt * 1000).toLocaleString(Qt.locale(), Locale.ShortFormat) : ""].filter(function(s) { return !!s }).join("  ·  ")
            color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: 12
        }
    }
    Rectangle { id: rule; anchors { left: parent.left; right: parent.right; top: header.bottom; topMargin: 16 } height: 1; color: Theme.withAlpha(Theme.foreground, Style.borderAlpha); visible: pane.articleId > 0 }

    WebEngineView {
        id: web
        anchors { left: parent.left; right: parent.right; top: rule.bottom; bottom: parent.bottom }
        property string expectedUrl: ""
        activeFocusOnPress: false
        backgroundColor: Theme.background
        settings.javascriptCanOpenWindows: false
        settings.localStorageEnabled: false
        settings.pluginsEnabled: false
        profile: WebEngineProfile {
            offTheRecord: true
            httpUserAgent: "Rill"
            userScripts.collection: [
                { sourceUrl: "qrc:/rill/reader/rill-reader.js", injectionPoint: WebEngineScript.DocumentCreation, worldId: WebEngineScript.ApplicationWorld, runsOnSubFrames: false }
            ]
        }
        onNavigationRequested: function(request) {
            if (request.navigationType === WebEngineView.LinkClickedNavigation) {
                request.action = WebEngineNavigationRequest.IgnoreRequest
                App.openInBrowser(request.url.toString(), false)
            }
        }
        onNewWindowRequested: function(request) { App.copyLink(request.requestedUrl.toString()) }
        Text {
            anchors.centerIn: parent
            visible: pane.articleId <= 0
            text: "Select an article"
            color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: 13
        }
    }
}
