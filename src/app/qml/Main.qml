import QtQuick
import QtQuick.Controls.Basic
import Rill

ApplicationWindow {
    id: win
    width: 1280; height: 800
    minimumWidth: 480; minimumHeight: 400
    visible: true
    title: "Rill"
    color: Theme.background
    font.family: Theme.fontFamily
    font.pixelSize: 13

    Binding { target: Style; property: "reduceMotion"; value: App.settings.reduceMotion }

    // ---- state ----------------------------------------------------------------
    readonly property int mode: Style.modeFor(width)           // 3 panes, 2 overlay, 1 stack
    property bool accountsVisible: App.settings.accountsVisible
    property bool sidebarCollapsed: App.settings.sidebarCollapsed
    property bool overlayOpen: false
    property int stackDepth: 2                                 // 0 accounts, 1 sidebar, 2 list, 3 article
    property int focusedPane: 2
    property int currentArticleId: 0
    property alias confirmDialog: confirm
    property alias banner: banner
    readonly property bool typing: activeFocusItem !== null && activeFocusItem !== undefined
                                   && typeof activeFocusItem.cursorPosition === "number"
    readonly property bool modal: dialogs.open

    onModeChanged: { overlayOpen = false; if (mode === 1) stackDepth = currentArticleId > 0 ? 3 : 2 }
    onAccountsVisibleChanged: App.settings.accountsVisible = accountsVisible
    onSidebarCollapsedChanged: App.settings.sidebarCollapsed = sidebarCollapsed

    function visiblePanes() {
        if (mode === 1) return [stackDepth]
        if (mode === 2) return overlayOpen ? (accountsVisible ? [0, 1] : [1]) : [2, 3]
        const v = []
        if (accountsVisible) v.push(0)
        if (!sidebarCollapsed) v.push(1)
        v.push(2); v.push(3)
        return v
    }
    function focusPane(p) {
        focusedPane = p
        if (p === 0) accountsPane.forceActiveFocus()
        else if (p === 1) sidebar.forceActiveFocus()
        else if (p === 2) articleList.forceActiveFocus()
        else articleView.forceActiveFocus()
    }
    function moveFocus(step) {
        if (mode === 1) { stackDepth = Math.max(accountsVisible ? 0 : 1, Math.min(3, stackDepth + step)); focusPane(stackDepth); return }
        if (mode === 2 && !overlayOpen && step < 0 && focusedPane === 2) { overlayOpen = true; focusPane(1); return }
        if (mode === 2 && overlayOpen && step > 0 && focusedPane === 1) { overlayOpen = false; focusPane(2); return }
        const v = visiblePanes()
        let i = v.indexOf(focusedPane); if (i < 0) i = 0
        focusPane(v[Math.max(0, Math.min(v.length - 1, i + step))])
    }
    function showArticle(id) {
        currentArticleId = id
        if (mode === 1) { stackDepth = 3; focusPane(3) }
    }
    function toggleAccounts() {
        accountsVisible = !accountsVisible
        if (accountsVisible) focusPane(0)
        else if (focusedPane === 0) focusPane(1)
    }
    function popStack() {
        if (mode === 1 && stackDepth > (accountsVisible ? 0 : 1)) { stackDepth--; focusPane(stackDepth); return true }
        if (mode === 2 && overlayOpen) { overlayOpen = false; focusPane(2); return true }
        return false
    }

    // ---- panes ------------------------------------------------------------------
    Item {
        id: panes
        anchors { left: parent.left; right: parent.right; top: parent.top; bottom: footer.top }

        readonly property int accountsW: win.accountsVisible ? (accountsSplit.dragging ? accountsSplit.dragValue : App.settings.accountsWidth) : 0
        readonly property int sidebarW: win.sidebarCollapsed ? 0 : (sidebarSplit.dragging ? sidebarSplit.dragValue : App.settings.sidebarWidth)
        readonly property int listW: listSplit.dragging ? listSplit.dragValue : App.settings.listWidth
        readonly property bool animate: !accountsSplit.dragging && !sidebarSplit.dragging && !listSplit.dragging && !articleList.dragging && !articleView.dragging

        function paneX(i) {
            if (win.mode === 3) return i === 0 ? 0 : i === 1 ? accountsW : i === 2 ? accountsW + sidebarW + (sidebarW > 0 ? 1 : 0) : accountsW + sidebarW + (sidebarW > 0 ? 1 : 0) + listW + 1
            if (win.mode === 2) {
                if (i === 0) return win.overlayOpen ? 0 : -(accountsW + sidebarW)
                if (i === 1) return win.overlayOpen ? accountsW : -sidebarW
                return i === 2 ? 0 : listW + 1
            }
            return i < win.stackDepth ? -width / 3 : i === win.stackDepth ? 0 : width
        }
        function paneW(i) {
            if (win.mode === 1) return width
            if (i === 0) return accountsW
            if (i === 1) return win.mode === 2 ? App.settings.sidebarWidth : sidebarW
            if (i === 2) return listW
            return win.mode === 3 ? width - paneX(3) : width - listW - 1
        }
        function paneOpacity(i) { return win.mode === 1 && i < win.stackDepth ? 0.6 : 1 }

        AccountsPane {
            id: accountsPane
            x: panes.paneX(0); width: panes.paneW(0); height: parent.height; z: win.mode === 2 ? 5 : 1
            opacity: panes.paneOpacity(0); clip: true
            paneFocused: win.focusedPane === 0
            Behavior on x { enabled: panes.animate; NumberAnimation { duration: Style.d(win.mode === 1 ? Style.stackPush : Style.paneSlide); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint } }
            Behavior on width { enabled: panes.animate; NumberAnimation { duration: Style.d(Style.paneSlide); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint } }
            Behavior on opacity { NumberAnimation { duration: Style.d(Style.fade) } }
        }
        Sidebar {
            id: sidebar
            x: panes.paneX(1); width: panes.paneW(1); height: parent.height; z: win.mode === 2 ? 5 : 1
            opacity: panes.paneOpacity(1); clip: true
            paneFocused: win.focusedPane === 1
            onViewSelected: function(kind, id) { if (win.mode === 1) { win.stackDepth = 2; win.focusPane(2) } else if (win.mode === 2) { win.overlayOpen = false; win.focusPane(2) } }
            onRenameRequested: function(feedId) { win.renameFeed(feedId) }
            Behavior on x { enabled: panes.animate; NumberAnimation { duration: Style.d(win.mode === 1 ? Style.stackPush : win.mode === 2 ? Style.overlaySlide : Style.paneSlide); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint } }
            Behavior on width { enabled: panes.animate; NumberAnimation { duration: Style.d(Style.paneSlide); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint } }
            Behavior on opacity { NumberAnimation { duration: Style.d(Style.fade) } }
        }
        Scrim { shown: win.mode === 2 && win.overlayOpen; z: 4; onClicked: win.popStack() }
        ArticleList {
            id: articleList
            x: panes.paneX(2) + articleList.dragOffset; width: panes.paneW(2); height: parent.height
            opacity: panes.paneOpacity(2); clip: true
            paneFocused: win.focusedPane === 2
            stackMode: win.mode === 1
            onArticleActivated: function(id) { win.showArticle(id) }
            onPopRequested: win.popStack()
            Behavior on x { enabled: panes.animate; NumberAnimation { duration: Style.d(win.mode === 1 ? Style.stackPush : Style.paneSlide); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint } }
            Behavior on width { enabled: panes.animate; NumberAnimation { duration: Style.d(Style.paneSlide); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint } }
            Behavior on opacity { NumberAnimation { duration: Style.d(Style.fade) } }
        }
        ArticleView {
            id: articleView
            x: panes.paneX(3) + articleView.dragOffset; width: panes.paneW(3); height: parent.height
            opacity: panes.paneOpacity(3); clip: true
            paneFocused: win.focusedPane === 3
            stackMode: win.mode === 1
            articleId: win.currentArticleId
            onReachedEnd: articleList.nextUnread()
            onPopRequested: win.popStack()
            Behavior on x { enabled: panes.animate; NumberAnimation { duration: Style.d(win.mode === 1 ? Style.stackPush : Style.paneSlide); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint } }
            Behavior on width { enabled: panes.animate; NumberAnimation { duration: Style.d(Style.paneSlide); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint } }
            Behavior on opacity { NumberAnimation { duration: Style.d(Style.fade) } }
        }

        PaneSplitter { id: accountsSplit; visible: win.mode === 3 && win.accountsVisible; x: panes.paneX(1) - 1; height: parent.height; z: 3
                       value: App.settings.accountsWidth; minimum: Style.accountsMin; maximum: Style.accountsMax
                       onCommitted: function(v) { App.settings.accountsWidth = v } }
        PaneSplitter { id: sidebarSplit; visible: win.mode === 3 && !win.sidebarCollapsed; x: panes.paneX(2) - 1; height: parent.height; z: 3
                       value: App.settings.sidebarWidth; minimum: Style.sidebarMin - 40; maximum: Style.sidebarMax
                       // Dragging past the minimum collapses the sidebar instead of leaving it at
                       // an unreachably tiny width; the persisted width still clamps to the real
                       // minimum so expanding it again lands somewhere sane.
                       onCommitted: function(v) {
                           if (v < Style.sidebarMin) { win.sidebarCollapsed = true; App.settings.sidebarWidth = Style.sidebarMin }
                           else App.settings.sidebarWidth = v
                       } }
        PaneSplitter { id: listSplit; visible: win.mode !== 1; x: panes.paneX(3) - 1; height: parent.height; z: 3
                       value: App.settings.listWidth; minimum: Style.listMin; maximum: Math.min(Style.listMax, panes.width - panes.paneX(2) - Style.articleMin)
                       onCommitted: function(v) { App.settings.listWidth = v } }
    }

    // ---- footer -----------------------------------------------------------------
    Rectangle {
        id: footer
        anchors { left: parent.left; right: parent.right; bottom: parent.bottom }
        height: Style.footerHeight
        color: Theme.darkBackground
        Rectangle { anchors.top: parent.top; width: parent.width; height: 1; color: Theme.withAlpha(Theme.foreground, Style.borderAlpha) }
        Text {
            anchors.verticalCenter: parent.verticalCenter; x: 12
            text: App.syncing ? Icons.refresh + "  Refreshing…" : (App.statusMessage + (App.pendingCount > 0 ? "  ·  " + App.pendingCount + " pending" : ""))
            color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: 11
        }
    }

    Item {
        id: dialogs
        anchors.fill: parent
        readonly property bool open: addFeed.open || addUrl.open || confirm.open || renameDlg.open || freshRss.open || settingsPage.open
        AddFeedDialog { id: addFeed; onClosed: win.focusPane(win.focusedPane) }
        AddUrlDialog { id: addUrl; onClosed: win.focusPane(win.focusedPane) }
        ConfirmDialog { id: confirm; onClosed: win.focusPane(win.focusedPane) }
        RenameFeedDialog { id: renameDlg; onClosed: win.focusPane(win.focusedPane) }
        FreshRssDialog { id: freshRss; onClosed: win.focusPane(win.focusedPane) }
        SettingsPage { id: settingsPage }
    }
    function markAllRead() {
        const n = App.unreadCountInView(App.viewKind, App.viewId)
        if (n === 0) return
        if (n > 50) { confirm.pendingRemove = 0; confirm.message = "Mark all " + n + " unread articles in this view as read?"; confirm.show(); return }
        App.markAllRead(App.viewKind, App.viewId)
    }
    function renameFeed(feedId) { renameDlg.feedId = feedId; renameDlg.show() }
    Connections { target: confirm
        function onAccepted() {
            if (confirm.pendingRemove > 0) { App.removeAccount(confirm.pendingRemove); confirm.pendingRemove = 0 }
            else App.markAllRead(App.viewKind, App.viewId)
        } }
    Banner {
        id: banner
        property int accountId: 0
        onActionTriggered: { freshRss.accountId = banner.accountId; freshRss.show(); banner.hide() }
    }
    Connections { target: App; function onAuthRequired(accountId, name) { banner.accountId = accountId; banner.show("Sign-in expired for " + name, "Sign in again") } }
    Connections { target: settingsPage
        function onAddFreshRss() { freshRss.accountId = 0; freshRss.show() }
        function onRelogin(id) { freshRss.accountId = id; freshRss.show() }
        function onRemoveAccount(id) { confirm.message = "Remove this account and its articles from Rill?"; confirm.pendingRemove = id; confirm.show() } }
    Toast { id: toast }
    Connections { target: App; function onToast(message) { toast.show(message) } function onRaiseRequested() { win.raise(); win.requestActivate() } }

    // ---- keyboard map -----------------------------------------------------------
    readonly property bool keysEnabled: !typing && !modal
    Shortcut { sequences: ["Left"]; enabled: win.keysEnabled; onActivated: win.moveFocus(-1) }
    Shortcut { sequences: ["Right"]; enabled: win.keysEnabled; onActivated: win.moveFocus(1) }
    Shortcut { sequences: ["U"]; enabled: win.keysEnabled; onActivated: win.toggleAccounts() }
    Shortcut { sequences: ["Ctrl+\\"]; enabled: win.keysEnabled; onActivated: { win.sidebarCollapsed = !win.sidebarCollapsed; if (!win.sidebarCollapsed) win.focusPane(1) } }
    Shortcut { sequences: ["J"]; enabled: win.keysEnabled; onActivated: win.focusedPane === 0 ? accountsPane.next() : win.focusedPane === 1 ? sidebar.next() : articleList.next() }
    Shortcut { sequences: ["K"]; enabled: win.keysEnabled; onActivated: win.focusedPane === 0 ? accountsPane.previous() : win.focusedPane === 1 ? sidebar.previous() : articleList.previous() }
    Shortcut { sequences: ["N"]; enabled: win.keysEnabled; onActivated: sidebar.next() }
    Shortcut { sequences: ["P"]; enabled: win.keysEnabled; onActivated: sidebar.previous() }
    Shortcut { sequences: ["X"]; enabled: win.keysEnabled; onActivated: sidebar.toggleFolder() }
    Shortcut { sequences: ["M"]; enabled: win.keysEnabled; onActivated: articleList.toggleRead() }
    Shortcut { sequences: ["S"]; enabled: win.keysEnabled; onActivated: articleList.toggleStar() }
    Shortcut { sequences: ["R"]; enabled: win.keysEnabled; onActivated: App.refresh() }
    Shortcut { sequences: ["V"]; enabled: win.keysEnabled; onActivated: articleView.openInBrowser(false) }
    Shortcut { sequences: ["B"]; enabled: win.keysEnabled; onActivated: articleView.openInBrowser(true) }
    Shortcut { sequences: ["Shift+C"]; enabled: win.keysEnabled; onActivated: articleView.copyLink() }
    Shortcut { sequences: ["T"]; enabled: win.keysEnabled; onActivated: articleView.toggleReader() }
    Shortcut { sequences: ["Shift+B"]; enabled: win.keysEnabled; onActivated: articleView.toggleBionic() }
    Shortcut { sequences: ["L"]; enabled: win.keysEnabled; onActivated: articleView.addToReadLater() }
    Shortcut { sequences: ["Space"]; enabled: win.keysEnabled; onActivated: articleView.pageDown() }
    Shortcut { sequences: ["Shift+Space"]; enabled: win.keysEnabled; onActivated: articleView.pageUp() }
    Shortcut { sequences: ["C"]; enabled: win.keysEnabled; onActivated: articleList.clearRead() }
    Shortcut { sequences: ["A"]; enabled: win.keysEnabled; onActivated: win.markAllRead() }
    Shortcut { sequences: ["/", "Ctrl+F"]; enabled: !win.modal; onActivated: { win.focusPane(2); articleList.focusSearch() } }
    Shortcut { sequences: ["Ctrl+N", "Meta+N"]; enabled: !win.modal; onActivated: addFeed.show() }
    Shortcut { sequences: ["Ctrl+L"]; enabled: !win.modal; onActivated: addUrl.show() }
    Shortcut { sequences: ["Ctrl+,"]; enabled: !win.modal || settingsPage.open; onActivated: settingsPage.open ? settingsPage.close() : settingsPage.show() }
    Shortcut { sequences: ["Escape"]; onActivated: {
        if (settingsPage.open) settingsPage.close()
        else if (addFeed.open) addFeed.close(); else if (addUrl.open) addUrl.close(); else if (confirm.open) confirm.close(); else if (renameDlg.open) renameDlg.close(); else if (freshRss.open) freshRss.close()
        else if (articleList.searchOpen) { articleList.closeSearch(); win.focusPane(2) }
        else if (win.typing) win.focusPane(win.focusedPane)
        else win.popStack() } }

    Component.onCompleted: {
        App.selectView(App.settings.startView, 0)
        sidebar.selectRow(App.sidebar.rowForView(App.settings.startView, 0))
        focusPane(2)
    }
}
