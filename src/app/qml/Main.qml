import QtQuick
import QtQuick.Controls.Basic
import Rill

ApplicationWindow {
    id: win
    width: 1280; height: 800
    minimumWidth: 480; minimumHeight: 400
    visible: true
    readonly property bool unifiedTitleBar: Qt.platform.os === "osx" && Style.desktop.macOS && !welcome
    flags: unifiedTitleBar ? Qt.Window | Qt.ExpandedClientAreaHint | Qt.NoTitleBarBackgroundHint : Qt.Window
    title: unifiedTitleBar ? "" : "Rill"
    color: Theme.background
    font.family: Style.desktop.uiFamily
    font.pixelSize: Style.px(13)

    Binding { target: Style; property: "reduceMotion"; value: App.settings.reduceMotion }

    header: Item {
        height: macToolbar.height
        enabled: !win.welcome && !win.modal && !win.menuOpen && !sidebar.reordering
        MacToolbar {
            id: macToolbar
            width: parent.width
            visible: Style.desktop.macOS && !win.welcome
            settingsOpen: settingsPage.open
            listLeft: win.mode === 3 ? panes.paneX(2) : 0
            readerLeft: panes.paneX(3)
            sidebarRight: win.mode === 2 ? panes.paneX(1) + panes.paneW(1) : width
            sidebarShown: panes.exposed.includes(1)
            listShown: panes.exposed.includes(2)
            readerShown: panes.exposed.includes(3)
            onSidebarRequested: win.toggleSidebar()
        }
    }

    // ---- state ----------------------------------------------------------------
    readonly property int mode: Style.modeFor(panes.span)      // 3 panes, 2 overlay, 1 stack
    property bool accountsVisible: false                     // shown on Left from the sidebar, not persisted
    property bool sidebarCollapsed: App.settings.sidebarCollapsed
    property bool overlayOpen: false
    property int stackDepth: 2                                 // 0 accounts, 1 sidebar, 2 list, 3 article
    property int focusedPane: 2
    property Item paneControl: null
    // Moving between panes with the keys shows a line on one where no selected row says that they work there.
    // A press puts it away.
    property bool paneLine: false
    function moveByKey(move) {
        const before = activeFocusItem
        move()
        if (activeFocusItem !== before) paneLine = true
    }
    property var currentArticleId: 0
    property int paneBeforeWebsite: -1                         // focused when the Website default took focus
    property alias confirmDialog: confirm
    property alias banner: banner
    property alias shortcutsDialog: shortcutsDlg
    readonly property var parts: ({ panes: panes, accounts: accountsPane, sidebar: sidebar, list: articleList, view: articleView, settings: settingsPage })
    readonly property bool typing: activeFocusItem !== null && activeFocusItem !== undefined
                                   && ("cursorPosition" in activeFocusItem)
    readonly property bool modal: dialogs.open
    property bool browsingSidebar: false                      // J/K moving through the sidebar: select, don't navigate
    property var confirmNote: ({})
    property string confirmAction: ""                         // what the open confirm dialog does: "markAllRead" | "removeAccount" | "deleteSaved"
    property var confirmAccountId: 0
    property var confirmArticleId: 0
    property string confirmShown: ""         // the highlights and notes the delete prompt counted

    // The article's web page in the article pane (Right from the list). In three-pane mode it hides
    // the accounts pane and sidebar for as long as it is open, without touching accountsVisible or
    // the persisted sidebarCollapsed, so closing it brings back exactly what was there.
    readonly property bool browserOpen: articleView.browserOpen
    readonly property bool welcome: App.showWelcome

    onWelcomeChanged: {
        paneControl = null
        if (welcome) {
            if (browserOpen) articleView.closeBrowser()
            currentArticleId = 0
            articleList.select(0)
            focusedPane = 2
            stackDepth = 2
            overlayOpen = accountsVisible = false
        }
        Qt.callLater(restoreFocus)
    }
    onModeChanged: { overlayOpen = false; ensureFocusVisible() }
    onSidebarCollapsedChanged: App.settings.sidebarCollapsed = sidebarCollapsed
    // Tab can cross panes without going through moveFocus. Keep the button's
    // own Enter/Space handling, but send navigation keys to its pane.
    onActiveFocusItemChanged: {
        // Tab can leave the player, for something behind it.
        if (watching) { Qt.callLater(focusPlayer); return }
        if (articleList.markAllQuestion.open) {
            if (!activeFocusItem || articleList.markAllQuestion.holds(activeFocusItem)) return
            // The focus went elsewhere and stays there. A menu gives it back to the question, which can't take it.
            articleList.markAllQuestion.close()
            App.cancelMarkAllRead()
            focusOwed = true
        }
        if (focusOwed && activeFocusItem && !activeFocusItem.parent) { focusOwed = false; Qt.callLater(restoreFocus) }
        if (modal || !activeFocusItem) return
        if (activeFocusItem === sidebar || activeFocusItem === articleList || activeFocusItem === articleView || activeFocusItem === accountsPane)
            paneControl = null
        // A click back into an open query must keep its pane on the stack
        // even while the selected story's website is still open.
        if (!browserOpen || activeFocusItem instanceof TextInput) followControl()
    }
    property bool focusOwed: false
    function followControl() {
        if (!(activeFocusItem instanceof ToolButton || activeFocusItem instanceof TextInput)) return
        for (let item = activeFocusItem; item; item = item.parent) {
            if (item === welcomeScreen) { paneControl = activeFocusItem; return }
            if (item === sidebar) { paneControl = activeFocusItem; focusedPane = 1; return }
            if (item === articleList || item === macToolbar.listHost) { paneControl = activeFocusItem; focusedPane = 2; return }
            if (item === articleView || item === macToolbar.articleHost) { paneControl = null; focusedPane = 3; return }
            // Sidebar and Refresh live outside the panes. Restore the button
            // after a dialog without switching the pane behind it.
            if (item === macToolbar) { paneControl = activeFocusItem; return }
        }
    }

    function visiblePanes() {
        if (welcome) return []
        if (mode === 1) return [stackDepth]
        if (mode === 2) return overlayOpen ? (accountsVisible ? [0, 1] : [1]) : [2, 3]
        const v = []
        if (accountsVisible && !browserOpen) v.push(0)
        if (!sidebarCollapsed && !browserOpen) v.push(1)
        v.push(2)
        v.push(3)
        return v
    }
    // Focuses pane `p` (default: the focused pane) and makes sure it is on screen, so J/K/X never act
    // on a pane the user cannot see: stack mode shows that pane, overlay mode opens the overlay for
    // the accounts/sidebar panes (and closes it for the list/article), three-pane mode moves focus
    // to the next visible pane to the right.
    function ensureFocusVisible(p) {
        if (welcome) return
        const keep = p === undefined
        if (keep) p = focusedPane
        if (p === 0 && !accountsVisible) p = 1
        if (mode === 1) stackDepth = p = Math.max(accountsVisible ? 0 : 1, Math.min(3, p))
        else if (mode === 2) overlayOpen = p <= 1
        else if (visiblePanes().indexOf(p) < 0) p = visiblePanes().find(q => q > p)
        if (!keep || p !== focusedPane) focusPane(p)
    }
    function focusPane(p) {
        if (welcome) {
            if (!modal) welcomeScreen.focusPrimary()
            return
        }
        if (!visiblePanes().includes(p)) { ensureFocusVisible(p); return }
        focusedPane = p
        if (p >= 2) accountsVisible = false                    // done picking an account
        if (modal) return                                     // a resize must not take the dialog's keys
        if (p === 0) accountsPane.forceActiveFocus()
        else if (p === 1) sidebar.forceActiveFocus()
        else if (p === 2) articleList.forceActiveFocus()
        else articleView.forceActiveFocus()
    }
    // Right from the list: the shown article's web page, if it has an http(s) link. Stack mode pushes
    // the article pane showing it; focus goes to the article pane in every layout.
    function openBrowser() {
        if (!articleView.openBrowser()) return false
        ensureFocusVisible(3)
        return true
    }
    function closeBrowser() { articleView.closeBrowser(); ensureFocusVisible(2) }
    function moveFocus(step) {
        // While the web page is open, Left only closes it (focus back to the list).
        if (step < 0 && browserOpen) { closeBrowser(); return }
        if (step > 0 && focusedPane === 2 && !currentArticleId && articleList.emptyKind) return
        if (step > 0 && focusedPane === 2 && openBrowser()) return
        // The accounts pane only comes in on Left from the sidebar, and Right puts it away again.
        if (step < 0 && focusedPane === 1 && !accountsVisible) { accountsVisible = true; ensureFocusVisible(0); return }
        if (step > 0 && focusedPane === 0) { accountsVisible = false; ensureFocusVisible(1); return }
        if (mode === 1) { stackDepth = Math.max(accountsVisible ? 0 : 1, Math.min(3, stackDepth + step)); focusPane(stackDepth); return }
        if (mode === 2 && !overlayOpen && step < 0 && focusedPane === 2) { overlayOpen = true; focusPane(1); return }
        if (mode === 2 && overlayOpen && step > 0 && focusedPane === 1) { overlayOpen = false; focusPane(2); return }
        const v = visiblePanes()
        let i = v.indexOf(focusedPane); if (i < 0) i = 0
        focusPane(v[Math.max(0, Math.min(v.length - 1, i + step))])
    }
    // Tab stops once at each pane and each group of buttons, in the order they are on screen. Left and Right
    // choose within a group. Header and panes share groups on the Mac, so Qt's own order doesn't fit.
    function tabGroups() {
        const shown = visiblePanes()
        return [shown.includes(0) ? [accountsPane] : [], shown.includes(1) ? [sidebar] : [],
                Style.tabStops(macToolbar.navigation).concat(Style.tabStops(sidebar)),
                ...(shown.includes(2) ? articleList.tabGroups() : []), ...(shown.includes(3) ? articleView.tabGroups() : []),
                Style.tabStops(updateBanner), Style.tabStops(banner), syncNotice.visible ? [syncNotice] : []]
            .filter(group => group.length)
    }
    function focusStep(step, from) {
        const groups = tabGroups()
        let i = groups.findIndex(group => group.some(item => from ? item === from : item.activeFocus))
        if (i < 0 && step < 0) i = 0
        const next = groups[(i + step + groups.length) % groups.length]
        const pane = [accountsPane, sidebar, articleList, articleView].indexOf(next[0])
        if (pane >= 0) { focusPane(pane); return }
        if (next[0] === articleView.scrollTarget()) { focusedPane = 3; paneControl = null }
        focusControl(articleList.leads.find(item => next.includes(item)) ?? next[0], step)
    }
    // Also while a website is open, the next keys belong to the pane of this control.
    function focusControl(item, step) {
        item.forceActiveFocus(step > 0 ? Qt.TabFocusReason : Qt.BacktabFocusReason)
        followControl()
    }
    // Left and Right on a button: the one beside it. A button on its own leaves them to the panes.
    function stepInGroup(step) {
        const group = tabGroups().find(items => items.some(item => item.activeFocus))
        if (!group || group.length < 2) return false
        const i = group.findIndex(item => item.activeFocus) + step
        if (i >= 0 && i < group.length) focusControl(group[i], step)
        return true
    }
    function showArticle(id) {
        currentArticleId = id
        if (mode === 1) { stackDepth = 3; focusPane(3) }
    }
    // rill open: App.openArticle has selected the article's view and marked it read. Show it as if it had been
    // chosen in the list, on top of Settings or the web page. A dialog keeps its input and focus.
    function openArticle(id) {
        articleList.select(id)
        if (dialogs.dialogOpen) { currentArticleId = id; return }
        if (settingsPage.open) settingsPage.close()
        if (browserOpen) closeBrowser()
        showArticle(id)
        ensureFocusVisible(mode === 1 ? 3 : 2)
    }
    function toggleAccounts() {
        accountsVisible = !accountsVisible
        if (accountsVisible) ensureFocusVisible(0); else ensureFocusVisible()
    }
    function toggleSidebar() {
        const shown = visiblePanes().includes(1)
        if (browserOpen) closeBrowser()
        if (mode === 3) sidebarCollapsed = shown
        ensureFocusVisible(!shown ? 1 : focusedPane <= 1 ? 2 : focusedPane)
    }
    function openSearch() { ensureFocusVisible(2); articleList.focusSearch() }
    readonly property bool settingsMenuEnabled: !dialogs.dialogOpen && !menuOpen && !sidebar.reordering && !popupHasKeys()
    function checkForUpdates() { if (settingsMenuEnabled) settingsPage.checkForUpdates() }
    function toggleSettings() { if (settingsPage.open) settingsPage.close(); else settingsPage.show() }
    // J/K: the next / previous account, sidebar row or article, by focused pane.
    function step(d) {
        if ((focusedPane === 1 && !sidebar.activeFocus) || (focusedPane === 2 && !articleList.activeFocus))
            focusPane(focusedPane)
        if (focusedPane === 0) { if (d > 0) accountsPane.next(); else accountsPane.previous() }
        else if (focusedPane === 1) browseSidebar(d)
        else if (d > 0) articleList.next(); else articleList.previous()
    }
    // Down/Up: as J/K, except that the focused article pane scrolls the article a line instead.
    // With no article open there is nothing to scroll.
    function arrowStep(d) { if (focusedPane === 3 && currentArticleId > 0) articleView.scrollLines(d); else step(d) }
    function browseSidebar(step) { browsingSidebar = true; if (step > 0) sidebar.next(); else sidebar.previous(); browsingSidebar = false }
    function restoreFocus() {
        if (dialogs.dialogOpen) return
        if (settingsPage.open) settingsPage.forceActiveFocus()
        else if (paneControl && paneControl.visible && paneControl.enabled) paneControl.forceActiveFocus(Qt.TabFocusReason)
        else focusPane(focusedPane)
    }
    function popStack() {
        if (browserOpen) { closeBrowser(); return true }        // Escape, the stack's back swipe
        if (mode === 1 && stackDepth > (accountsVisible ? 0 : 1)) { stackDepth--; focusPane(stackDepth); return true }
        if (mode === 2 && overlayOpen) { overlayOpen = false; focusPane(2); return true }
        return false
    }

    Welcome {
        id: welcomeScreen
        anchors.fill: parent
        visible: win.welcome
        enabled: visible && !win.modal
        onSubscribeRequested: addFeed.show()
        onImportRequested: settingsPage.chooseImport()
        onConnectRequested: chooser.show()
        onSettingsRequested: win.toggleSettings()
    }

    // ---- panes ------------------------------------------------------------------
    Item {
        id: panes
        // Tab and assistive Press actions can reach panes behind a dialog, overlay or stack.
        visible: !win.welcome
        enabled: visible && !win.modal
        readonly property var exposed: win.visiblePanes()
        anchors.fill: parent
        anchors.bottomMargin: footer.fullWidth ? footer.height : 0

        // The width the panes share, and what the layout follows from. Both change in one step, so that no pane
        // gets the new width in the old layout. The panes slide when one of them hides or shows, but a resize
        // moves them at once, also out of a slide: they would trail behind the edge of the window.
        property int span: win.width
        property bool resizing: false
        function follow() { resizing = true; span = win.width; resizing = false }
        Connections { target: win; function onWidthChanged() { panes.follow() } }
        Component.onCompleted: follow()

        // Persisted widths are capped so the article pane keeps Style.articleMin (spec §13) at any
        // window width: the list gives way first, then the sidebar, then the accounts pane. The
        // overlay (mode 2) keeps its own widths; only the list shares the row with the article there.
        // The browser view (three-pane) sets accountsW and sidebarW to 0: they slide out, the list
        // slides to x 0 and keeps its width (listMaxW counts the left panes as if they were there),
        // and the article pane takes the rest.
        readonly property bool leftHidden: win.browserOpen && win.mode === 3
        readonly property int accountsMaxW: Math.max(Style.accountsMin, span - Style.articleMin - Style.listMin - 1 - (win.sidebarCollapsed ? 0 : Style.sidebarMin + 1))
        readonly property int sidebarMaxW: Math.max(Style.sidebarMin, span - Style.articleMin - Style.listMin - 2 - shownAccountsW)
        readonly property int listMaxW: Math.max(Style.listMin, span - Style.articleMin - 1 - (win.mode === 3 ? shownAccountsW + shownSidebarW + (shownSidebarW > 0 ? 1 : 0) : 0))
        readonly property int shownAccountsW: !win.accountsVisible ? 0 : Math.min(accountsSplit.dragging ? accountsSplit.dragValue : App.settings.accountsWidth, win.mode === 3 ? accountsMaxW : Style.accountsMax)
        readonly property int shownSidebarW: win.sidebarCollapsed ? 0 : Math.min(sidebarSplit.dragging ? sidebarSplit.dragValue : App.settings.sidebarWidth, win.mode === 3 ? sidebarMaxW : Style.sidebarMax)
        readonly property int accountsW: leftHidden ? 0 : shownAccountsW
        readonly property int sidebarW: leftHidden ? 0 : shownSidebarW
        readonly property int listW: Math.min(listSplit.dragging ? listSplit.dragValue : App.settings.listWidth, listMaxW)
        readonly property bool animate: !resizing && !accountsSplit.dragging && !sidebarSplit.dragging && !listSplit.dragging && !articleList.dragging && !articleView.dragging

        // Both read span whatever the layout: a resize writes every pane's place again, which ends its slide.
        function paneX(i) {
            if (span <= 0) return 0
            if (win.mode === 3) return i === 0 ? 0 : i === 1 ? accountsW : i === 2 ? accountsW + sidebarW + (sidebarW > 0 ? 1 : 0) : accountsW + sidebarW + (sidebarW > 0 ? 1 : 0) + listW + 1
            if (win.mode === 2) {
                // Off-screen by the overlay's real width (it ignores the collapsed flag), not sidebarW,
                // which is 0 when collapsed and would leave the sidebar parked over the list.
                if (i === 0) return win.overlayOpen ? 0 : -(accountsW + App.settings.sidebarWidth)
                if (i === 1) return win.overlayOpen ? accountsW : -App.settings.sidebarWidth
                return i === 2 ? 0 : listW + 1
            }
            return i < win.stackDepth ? -span / 3 : i === win.stackDepth ? 0 : span
        }
        function paneW(i) {
            if (span <= 0) return 0
            if (win.mode === 1) return span
            if (i === 0) return accountsW
            if (i === 1) return win.mode === 2 ? App.settings.sidebarWidth : sidebarW
            if (i === 2) return listW
            return win.mode === 3 ? span - paneX(3) : span - listW - 1
        }
        function paneOpacity(i) { return win.mode === 1 && i < win.stackDepth ? 0.6 : 1 }

        readonly property int slide: win.mode === 1 ? Style.stackPush : Style.paneSlide
        PanePlace { id: accountsPlace; animate: panes.animate; duration: panes.slide; x: panes.paneX(0); width: panes.paneW(0) }
        PanePlace { id: sidebarPlace; animate: panes.animate; duration: win.mode === 2 ? Style.overlaySlide : panes.slide; x: panes.paneX(1); width: panes.paneW(1) }
        PanePlace { id: listPlace; animate: panes.animate; duration: panes.slide; x: panes.paneX(2) + articleList.dragOffset; width: panes.paneW(2) }
        PanePlace { id: articlePlace; animate: panes.animate; duration: panes.slide; x: panes.paneX(3) + articleView.dragOffset; width: panes.paneW(3) }

        AccountsPane {
            id: accountsPane
            enabled: panes.exposed.includes(0)
            // Stack mode: z 0 for every pane, so declaration order (accounts < sidebar < list < view)
            // keeps the pane on top of the stack above the ones it was pushed over.
            x: accountsPlace.x; width: accountsPlace.width; height: parent.height; z: win.mode === 2 ? 5 : win.mode === 1 ? 0 : 1
            opacity: panes.paneOpacity(0); clip: true
            paneFocused: win.focusedPane === 0
            showLine: win.paneLine
            onAccountSelected: win.currentArticleId = 0
            Behavior on opacity { NumberAnimation { duration: Style.d(Style.fade) } }
        }
        Sidebar {
            id: sidebar
            refreshHost: Style.desktop.macOS ? macToolbar.refreshHost : null
            enabled: panes.exposed.includes(1)
            x: sidebarPlace.x; width: sidebarPlace.width; height: parent.height; z: win.mode === 2 ? 5 : win.mode === 1 ? 0 : 1
            opacity: panes.paneOpacity(1); clip: true
            paneFocused: win.focusedPane === 1
            showLine: win.paneLine
            // A click (or N/P) opens the selected view: closes the overlay or pushes the list. J/K only
            // move the selection, so subscriptions can be browsed; Enter then opens the list. Another
            // view closes the article, which belongs to what was open before.
            onViewSelected: function(kind, id, another) {
                if (another) win.currentArticleId = 0
                if (!win.browsingSidebar && win.mode !== 3) win.ensureFocusVisible(2)
            }
            onReorderStarted: win.focusPane(1)
            onSubscribeRequested: addFeed.show()
            onRefreshRequested: App.refresh()
            onSettingsRequested: win.toggleSettings()
            onManageRequested: function(kind, itemId, removing, parentId) { editor.begin(kind, itemId, removing, parentId) }
            onTagManageRequested: function(tagId, removing) { tagEditor.begin(tagId, removing) }
            Behavior on opacity { NumberAnimation { duration: Style.d(Style.fade) } }
        }
        Scrim { shown: win.mode === 2 && win.overlayOpen; z: 4; onClicked: win.popStack() }
        ArticleList {
            id: articleList
            onDeleteRequested: id => win.requestDeleteSaved(id)
            onMarkAllRequested: win.markAllRead()
            headerHost: Style.desktop.macOS ? macToolbar.listHost : null
            openArticleId: win.currentArticleId
            enabled: panes.exposed.includes(2)
            onSearchRequested: win.openSearch()
            x: listPlace.x; width: listPlace.width
            height: parent.height
            opacity: panes.paneOpacity(2); clip: true
            paneFocused: win.focusedPane === 2
            showLine: win.paneLine
            paneExposed: enabled && !settingsPage.visible
            stackMode: win.mode === 1
            // Clicking a story returns the keys to the list, except when following links in Website mode.
            onFocusRequested: if (!win.browserOpen) win.ensureFocusVisible(2)
            onArticleActivated: function(id) { win.showArticle(id) }
            onStopped: win.showArticle(0)
            onPopRequested: win.popStack()
            Behavior on opacity { NumberAnimation { duration: Style.d(Style.fade) } }
        }
        ArticleView {
            id: articleView
            toolbarHost: Style.desktop.macOS ? macToolbar.articleHost : null
            screenHost: win.header.parent
            fullScreenAllowed: !win.modal && !win.menuOpen
            enabled: panes.exposed.includes(3)
            x: articlePlace.x; width: articlePlace.width
            height: parent.height - (footer.fullWidth ? 0 : footer.height)
            opacity: panes.paneOpacity(3); clip: true
            paneFocused: win.focusedPane === 3
            showLine: win.paneLine
            stackMode: win.mode === 1
            articleId: win.currentArticleId
            showPrompt: articleList.emptyKind === ""
            onArticleFocusRequested: win.ensureFocusVisible(3)
            onWebLeft: step => win.moveByKey(() => win.focusStep(step, scrollTarget()))
            // The website takes a press itself. The keys follow it there, also from the list.
            onWebFocusedChanged: if (webFocused && browserOpen && !win.modal) { win.focusedPane = 3; win.paneControl = null }
            // An automatic page takes focus like Right does. When it closes itself (the next story
            // is not Website, or the load failed), focus goes back to the list it came from, so
            // the next keys walk the list and Right can reopen it. Stack mode stays on the story.
            onAutomaticWebsiteOpened: { win.paneBeforeWebsite = win.focusedPane; win.ensureFocusVisible(3) }
            onAutomaticWebsiteClosed: function(returnFocus) {
                const back = win.paneBeforeWebsite
                win.paneBeforeWebsite = -1
                if (returnFocus && back === 2 && win.focusedPane === 3 && win.mode !== 1) win.ensureFocusVisible(2)
            }
            onReachedEnd: articleList.nextUnread()
            onTagsRequested: tagsDlg.begin(articleView.articleId)
            onHighlightsRequested: function(focusId) { highlightsDlg.begin(articleView, focusId) }
            onPopRequested: win.popStack()
            Behavior on opacity { NumberAnimation { duration: Style.d(Style.fade) } }
        }

        PaneSplitter { id: accountsSplit; visible: win.mode === 3 && win.accountsVisible && !panes.leftHidden; x: panes.paneX(1) - 1; height: parent.height; z: 3
                       value: App.settings.accountsWidth; minimum: Style.accountsMin; maximum: Math.min(Style.accountsMax, panes.accountsMaxW)
                       onCommitted: function(v) { App.settings.accountsWidth = v } }
        PaneSplitter { id: sidebarSplit; visible: win.mode === 3 && !win.sidebarCollapsed && !panes.leftHidden; x: panes.paneX(2) - 1; height: parent.height; z: 3
                       value: App.settings.sidebarWidth; minimum: Style.sidebarMin - 40; maximum: Math.min(Style.sidebarMax, panes.sidebarMaxW)
                       // Dragging past the minimum collapses the sidebar instead of leaving it at
                       // an unreachably tiny width; the persisted width still clamps to the real
                       // minimum so expanding it again lands somewhere sane.
                       onCommitted: function(v) {
                           if (v < Style.sidebarMin) {
                               win.sidebarCollapsed = true
                               App.settings.sidebarWidth = Style.sidebarMin
                               win.ensureFocusVisible()
                           }
                           else App.settings.sidebarWidth = v
                       } }
        PaneSplitter { id: listSplit; visible: win.mode !== 1; x: panes.paneX(3) - 1; height: parent.height; z: 3
                       value: App.settings.listWidth; minimum: Style.listMin; maximum: Math.min(Style.listMax, panes.listMaxW)
                       onCommitted: function(v) { App.settings.listWidth = v } }
    }

    // ---- footer -----------------------------------------------------------------
    Rectangle {
        id: footer
        // Keep a stable strip across compact panes. Standard density keeps
        // status under the reader so a refresh doesn't resize the list.
        readonly property bool fullWidth: win.mode === 1 || Style.compactList
        anchors { left: parent.left; leftMargin: fullWidth ? 0 : articleView.x; right: parent.right; bottom: parent.bottom }
        // The Accounts and sidebar overlay can extend past the list over the reader.
        z: -1
        visible: !win.welcome && (Style.compactList || syncMessage.text !== "" || pending.text !== "" || syncNotice.text !== "")
        height: visible ? Style.footerHeight : 0
        color: Theme.background
        Text {
            id: syncMessage
            objectName: "syncMessage"
            property bool refreshing: App.syncing
            property bool failed: App.statusError
            anchors { left: parent.left; leftMargin: 12; verticalCenter: parent.verticalCenter }
            width: Math.min(implicitWidth, Math.max(0, (syncNotice.visible ? syncNotice.x : pending.x) - x - 12))
            elide: Text.ElideRight
            text: refreshing ? "Refreshing…" : App.statusMessage
            textFormat: Text.PlainText
            leftPadding: refreshing ? refreshIcon.width + 6 : 0
            color: Style.readable(Theme.lightForeground, footer.color); font: Style.desktop.metadata.font
            Icon { id: refreshIcon; visible: syncMessage.refreshing; anchors.verticalCenter: parent.verticalCenter; source: Icons.refresh; size: 14; color: syncMessage.color }
        }
        Text {
            id: pending
            objectName: "pendingChanges"
            anchors { right: parent.right; rightMargin: 12; verticalCenter: parent.verticalCenter }
            text: App.pendingCount > 0 ? App.pendingCount + " pending" : ""
            color: Style.readable(Theme.foreground, footer.color); font: Style.desktop.metadata.font
        }
        // Read Later sync needs the person, or has something for them. It stays until that is over and
        // never takes the focus; the click and Tab lead to Settings.
        Rectangle {
            id: syncNotice
            objectName: "syncNotice"
            readonly property string text: App.readLater.notice
            visible: text !== ""
            enabled: visible && !win.modal
            anchors { right: pending.text ? pending.left : parent.right; rightMargin: pending.text ? 16 : 12; verticalCenter: parent.verticalCenter }
            width: Math.min(noticeRow.implicitWidth + 12, footer.width - 24)
            height: parent.height - 4
            color: Theme.withAlpha(Theme.foreground, noticeHover.hovered ? Style.fillHover : 0)
            border { width: activeFocus ? 1 : 0; color: Theme.accent }
            activeFocusOnTab: true
            Accessible.role: Accessible.Button
            Accessible.name: text
            Accessible.description: "Opens Read Later sync in Settings"
            Accessible.onPressAction: open()
            function open() { if (enabled) settingsPage.showSync(App.readLater.noticeIsNotes) }
            Keys.onShortcutOverride: event => { if ([Qt.Key_Return, Qt.Key_Enter, Qt.Key_Space].includes(event.key)) event.accepted = true }
            Keys.onReturnPressed: event => { if (!event.isAutoRepeat) open() }
            Keys.onEnterPressed: event => { if (!event.isAutoRepeat) open() }
            Keys.onSpacePressed: event => { if (!event.isAutoRepeat) open() }
            HoverHandler { id: noticeHover; cursorShape: Qt.PointingHandCursor }
            TapHandler { onTapped: syncNotice.open() }
            Row {
                id: noticeRow
                anchors { left: parent.left; leftMargin: 6; verticalCenter: parent.verticalCenter }
                spacing: 6
                Icon { id: noticeIcon; anchors.verticalCenter: parent.verticalCenter; source: Icons.warning; size: 14; color: noticeText.color }
                Text {
                    id: noticeText
                    anchors.verticalCenter: parent.verticalCenter
                    width: Math.min(implicitWidth, footer.width - 24 - 12 - noticeIcon.width - 6)
                    elide: Text.ElideRight
                    text: syncNotice.text
                    textFormat: Text.PlainText
                    color: Style.readable(Theme.foreground, footer.color)
                    font: Style.desktop.metadata.font
                }
            }
        }
        component Hint: Item {
            id: hint
            required property string key
            required property string action
            implicitWidth: pair.implicitWidth
            implicitHeight: pair.implicitHeight
            // Leave the slot in the Row so hiding a pair never changes its own x.
            Row {
                id: pair
                visible: hint.x + width <= hint.parent.width
                spacing: 6
                Text { text: KeyMap.label(hint.key); color: Style.readable(Theme.accent, footer.color); font: Style.desktop.metadata.font }
                Text { text: hint.action; color: Style.readable(Theme.foreground, footer.color); font: Style.desktop.metadata.font }
            }
        }
        Item {
            id: hints
            objectName: "shortcutHints"
            // Successful sync messages persist. Only use the space they leave free.
            x: syncMessage.x + (syncMessage.text ? syncMessage.width + 24 : 0)
            width: Math.max(0, (syncNotice.visible ? syncNotice.x : parent.width) - x - 12)
            height: parent.height
            clip: true
            readonly property bool searching: win.typing && win.focusedPane === 2 && articleList.searchOpen
            readonly property bool asking: articleList.markAllQuestion.open
            readonly property bool reading: win.keysEnabled && !asking
            visible: Style.compactList && !syncMessage.refreshing && !syncMessage.failed && !pending.text
                     && !banner.shown && !toast.shown && !App.articles.loadFailed && !win.modal && !win.menuOpen
                     && (win.keysEnabled || searching)
            Row {
                anchors.verticalCenter: parent.verticalCenter
                width: Math.max(0, help.visible ? help.x - spacing : parent.width)
                spacing: 20
                Hint { key: KeyMap.primary.navigate; action: "Navigate"; visible: hints.reading }
                Hint { key: KeyMap.primary.read; action: "Read"; visible: articleList.activeFocus && articleView.articleId > 0 }
                Hint {
                    key: KeyMap.primary.star
                    action: articleView.info.isStarred ? "Unstar" : "Star"
                    visible: hints.reading && articleView.info.canStar === true
                }
                Hint { key: KeyMap.primary.toggleRead; action: "Toggle read"; visible: hints.reading && articleView.info.canMarkRead === true }
                Hint { key: KeyMap.primary.save; action: "Save"; visible: hints.reading && articleView.info.hasWebLink === true && !articleView.info.saved }
                Hint { key: KeyMap.primary.search; action: "Search"; visible: hints.reading }
                Hint { key: KeyMap.primary.markAll; action: "Mark all read"; visible: hints.reading && App.articles.count > 0 }
                Hint { key: KeyMap.primary.exact; action: "Exact words"; visible: hints.searching }
                Hint { key: KeyMap.primary.escape; action: "Close search"; visible: hints.searching }
                Hint { key: "Enter"; action: "Mark as read"; visible: hints.asking }
                Hint { key: KeyMap.primary.escape; action: "Cancel"; visible: hints.asking }
            }
            Hint {
                id: help
                anchors { right: parent.right; verticalCenter: parent.verticalCenter }
                visible: hints.reading && width <= parent.width
                key: KeyMap.primary.help
                action: "Shortcuts"
            }
        }
    }

    Item {
        id: dialogs
        anchors.fill: parent
        z: 50                                                  // above the Banner (40): the z values inside only order the modals
        readonly property bool dialogOpen: addFeed.open || addUrl.open || confirm.open || editor.open || chooser.open || accountDialog.open || syncDialog.open || shortcutsDlg.open
                                           || ruleEditor.open || tagsDlg.open || tagEditor.open || highlightsDlg.open || opmlImport.open || whatsNewDlg.open || settingsPage.choosingFile
        readonly property bool open: dialogOpen || settingsPage.open
        AddFeedDialog {
            id: addFeed
            otherModalVisible: addUrl.visible || confirm.visible || editor.visible || chooser.visible || accountDialog.visible || syncDialog.visible
                               || shortcutsDlg.visible || settingsPage.visible || win.menuOpen || ruleEditor.visible
                               || tagsDlg.visible || tagEditor.visible || highlightsDlg.visible || opmlImport.visible || whatsNewDlg.visible || settingsPage.choosingFile
            onClosed: win.restoreFocus()
        }
        AddUrlDialog { id: addUrl; onClosed: win.restoreFocus() }
        ConfirmDialog {
            id: confirm
            onClosed: {
                if (win.confirmAction === "markAllRead") App.cancelMarkAllRead()
                win.confirmAction = ""
                win.restoreFocus()
            }
        }
        EditSubscriptionDialog {
            id: editor
            onClosed: {
                if (!committed) { win.restoreFocus(); return }
                if (!feed && !itemId && win.mode === 3) win.sidebarCollapsed = false
                win.ensureFocusVisible(1)
                Qt.callLater(sidebar.revealSelection)
            }
        }
        Dialog {
            id: chooser
            objectName: "serverChooser"
            title: "Connect a server"
            onOpened: freshOption.forceActiveFocus()
            onClosed: win.restoreFocus()
            function choose(kind) {
                close()
                accountDialog.provider = kind
                accountDialog.accountId = 0
                accountDialog.show()
            }
            Text {
                width: parent.width
                text: "Local subscriptions need no account. Choose a service to sync your existing feeds."
                wrapMode: Text.Wrap
                font: Style.desktop.title.font
                color: chooser.bodyColor
            }
            Dialog.Action { id: freshOption; width: parent.width; glyph: "FreshRSS"; label: glyph; onClicked: chooser.choose("freshrss") }
            Dialog.Action { id: miniOption; width: parent.width; glyph: "Miniflux"; label: glyph; onClicked: chooser.choose("miniflux") }
            buttons: [Dialog.Action { glyph: "Cancel"; label: "Cancel (Esc)"; onClicked: chooser.close() }]
        }
        AccountDialog {
            id: accountDialog
            provider: "freshrss"
            onViewAccount: id => win.viewAccount(id)
            onClosed: win.restoreFocus()
            onSaved: id => {
                if (!settingsPage.open && accountId) return
                if (!settingsPage.open) settingsPage.showAccounts()
                Qt.callLater(settingsPage.revealAccount, id)
            }
            onBack: {
                chooser.show()
                const option = fresh ? freshOption : miniOption
                option.forceActiveFocus()
                chooser.reveal(option)
            }
        }
        ReadLaterSyncDialog { id: syncDialog; objectName: "syncDialog"; onClosed: win.restoreFocus(); onSaved: settingsPage.showSync() }
        OpmlImportDialog { id: opmlImport; onClosed: win.restoreFocus() }
        ShortcutsDialog { id: shortcutsDlg; onClosed: win.restoreFocus() }
        WhatsNewDialog { id: whatsNewDlg; objectName: "whatsNew"; onClosed: win.restoreFocus() }
        HideRuleDialog { id: ruleEditor; objectName: "ruleEditor"; onClosed: win.restoreFocus() }
        TagsDialog { id: tagsDlg; onClosed: win.restoreFocus() }
        TagDialog { id: tagEditor; onClosed: win.restoreFocus() }
        HighlightsDialog { id: highlightsDlg; onClosed: win.restoreFocus(); onJumpRequested: function(id) { articleView.jumpToHighlight(id) } }
        SettingsPage { id: settingsPage; enabled: open && !dialogs.dialogOpen }
    }
    // A slip must not mark anything, so this always asks: in the header of the list, or in a dialog while that is
    // not on screen. Only the articles counted here are marked.
    function markAllRead() {
        const question = articleList.markAllQuestion
        if (question.open) return
        focusOwed = false
        const n = App.prepareMarkAllRead()
        if (n < 0) return                                       // Today moved to a new day; a toast says so
        const skipped = App.hasReadOnlyUnread()
        if (n === 0) {
            if (skipped)
                App.toast("None of the unread articles in this view can be marked as read.")
            return
        }
        if (panes.exposed.includes(2)) { question.ask(n, typing, articleList.markAllButton.activeFocus); return }
        confirmAction = "markAllRead"
        confirm.message = (n === 1 ? "Mark the unread article in this view as read?" : "Mark all " + n + " unread articles in this view as read?")
                          + (skipped ? " Articles in read-only accounts will stay unread." : "")
        confirm.show()
    }
    function answerMarkAll(yes) {
        if (!articleList.markAllQuestion.open) return
        articleList.markAllQuestion.close()
        if (!yes) App.cancelMarkAllRead()
        else if (App.confirmMarkAllRead() > 0 && App.hasReadOnlyUnread()) App.toast("Articles in read-only accounts stayed unread.")
        restoreFocus()
    }
    Connections { target: articleList.markAllQuestion; function onAnswered(yes) { win.answerMarkAll(yes) } }
    function withdrawMarkAll() {
        answerMarkAll(false)
        if (confirmAction === "markAllRead") confirm.close()
    }
    // The question is about the view and search it counted, in a header that is on screen.
    Connections {
        target: App
        function onViewChanged() { win.withdrawMarkAll() }
        function onViewModeChanged() { win.withdrawMarkAll() }
        function onAccountFilterChanged() { win.withdrawMarkAll() }
    }
    Connections {
        target: App.articles
        function onSearchQueryChanged() { win.answerMarkAll(false) }
        function onExactSearchChanged() { win.answerMarkAll(false) }
    }
    Connections { target: panes; function onExposedChanged() { if (!panes.exposed.includes(2)) win.answerMarkAll(false) } }
    // Deleting takes the tags, highlights and notes along and cannot be undone, so it always asks.
    function requestDeleteSaved(id) {
        const d = App.savedArticle(id)
        if (!d.id) return
        const title = d.title.length > 120 ? d.title.slice(0, 119) + "…" : d.title
        const lost = [[d.tags, "tag"], [d.highlights, "highlight"], [d.notes, "note"]].filter(l => l[0] > 0)
            .map(l => l[0] + " " + l[1] + (l[0] === 1 ? "" : "s"))
        confirmAction = "deleteSaved"
        confirmArticleId = d.id
        confirmShown = d.shown
        confirm.message = "Delete “" + title + "” from Read Later?"
            + (d.tags < 0 || d.highlights < 0 ? " Any tags, highlights and notes on it will be deleted too."
               : lost.length ? " Its " + lost.join(", ").replace(/, ([^,]*)$/, " and $1") + " will be deleted too." : "")
            + " This can't be undone."
        confirm.show()
    }
    function deleteSaved(id) {
        const open = String(id) === String(currentArticleId)
        const next = open ? articleList.neighborOf(id) : 0
        const error = App.removeSavedArticle(id, confirmShown)
        if (error) { App.toast(error); return }
        if (!open) return
        // Shown as a selection, without marking it read: deleting one article says nothing about the next.
        articleList.select(next)
        currentArticleId = next
        if (next) return
        if (browserOpen) closeBrowser()
        if (focusedPane === 3) ensureFocusVisible(2)
    }
    // One action per open dialog: it is cleared on the first accept (and on close), so a second
    // accept from a double click does nothing instead of falling through to another action.
    Connections { target: confirm
        function onAccepted() {
            const action = win.confirmAction
            win.confirmAction = ""
            if (action === "removeAccount") App.removeAccount(win.confirmAccountId)
            else if (action === "markAllRead") App.confirmMarkAllRead()
            else if (action === "deleteSaved") win.deleteSaved(win.confirmArticleId)
            else if (action === "disconnectSync") {
                const error = App.readLater.disconnectLocation()
                if (error) App.toast(error)
                settingsPage.showSync()
            } else if (action === "dismissNote") {
                const error = App.readLater.dismissNote(win.confirmNote.url, win.confirmNote.id, win.confirmNote.key)
                if (error) App.toast(error)
            }
        } }
    UpdateBanner {
        id: updateBanner
        objectName: "updateBanner"
        enabled: !win.modal
        onChangesRequested: changes => whatsNewDlg.begin(changes)
        covered: banner.shown
        onFocusReleased: win.restoreFocus()
    }
    Banner {
        id: banner
        enabled: !win.modal
        property var accountId: 0
        onActionTriggered: { win.relogin(banner.accountId); banner.hide() }
        onFocusReleased: win.restoreFocus()
    }
    // A manual view change closes the web page. J/K keep following the article across feeds and folders.
    Connections { target: App
        function onFeedRemovalRequested(feedId) { editor.begin(5, feedId, true, 0) }
        function onViewChanged() { if (win.browserOpen && !articleList.steppingView) win.closeBrowser() }
        function onViewModeChanged() { if (win.browserOpen) win.closeBrowser() } }
    Connections { target: App; function onAuthRequired(accountId, name) { banner.accountId = accountId; banner.show("Sign-in expired for " + name, "Sign in again") } }
    function viewAccount(id) {
        if (!App.accountDetails(id).id) { App.toast("That account no longer exists"); return }
        if (settingsPage.open) settingsPage.close()
        App.accountFilter = id
        App.selectView(3, 0)
        sidebar.show(0)
    }
    function relogin(id) {
        const kind = App.accountDetails(id).kind
        if (kind !== "miniflux" && kind !== "freshrss") return
        accountDialog.provider = kind
        accountDialog.accountId = id
        accountDialog.show()
    }
    Connections { target: settingsPage
        function onClosed() { win.restoreFocus() }
        // The Qt file picker releases its focus after emitting rejected.
        function onFileCancelled() { Qt.callLater(win.restoreFocus) }
        function onConnectRequested() { chooser.show() }
        function onRelogin(id) { win.relogin(id) }
        function onEditHideRule(rule) { ruleEditor.begin(rule) }
        function onImportRequested(path) { opmlImport.begin(path) }
        function onChangesRequested(changes) { whatsNewDlg.begin(changes) }
        function onSyncSetUpRequested() { syncDialog.begin(false) }
        function onSyncSignInRequested() { syncDialog.begin(true) }
        function onSyncDisconnectRequested() {
            const unsent = App.readLater.status.unsent
            win.confirmAction = "disconnectSync"
            confirm.message = "Turn Read Later sync off? Everything saved stays on this computer, and the files in the folder stay there."
                              + (unsent > 0 ? (unsent === 1 ? " 1 change has not been sent yet. It is sent" : " " + unsent + " changes have not been sent yet. They are sent")
                                              + " when you connect to the folder again." : "")
            confirm.show()
        }
        function onDismissNoteRequested(note) {
            win.confirmAction = "dismissNote"
            win.confirmNote = { url: note.url, id: note.id, key: note.key }
            confirm.message = "Dismiss this note? It is deleted on all your synced devices, and this can't be undone. To keep the text, copy it first."
            confirm.show()
        }
        function onRemoveAccount(id) { win.confirmAction = "removeAccount"; win.confirmAccountId = id; confirm.message = "Remove this account and its articles from Rill?" + editor.rulesNote(App.rulesLimitedTo("account", id)); confirm.show() } }
    Toast {
        id: toast
        enabled: !win.modal
        onUndoRequested: App.undoMarkRead()
    }
    Connections {
        target: App
        function onMarkReadUndoFailed() { toast.showUndo("Couldn’t undo mark all read. Try again.") }
        function onMarkReadUndoChanged(count) {
            win.undoable = count
            if (count > 0) toast.showUndo("Marked " + count + (count === 1 ? " article" : " articles") + " as read")
            else toast.dismissUndo()
        }
    }
    WindowReturn { id: front; window: win }
    Connections { target: App; function onToast(message) { toast.show(message) } function onRaiseRequested() { front.bringForward() }
        function onArticleOpenRequested(id) { win.openArticle(id) } }

    // Above the header and the panes, so that it sees each press before a button or the web page takes it.
    Item {
        parent: win.header.parent
        anchors.fill: parent
        z: 1000
        PointHandler { acceptedButtons: Qt.AllButtons; onActiveChanged: if (active) win.paneLine = false }
    }

    // ---- a video in full screen -------------------------------------------------
    readonly property bool watching: articleView.fullScreen
    property int visibilityBefore: Window.Windowed
    function focusPlayer() { if (watching && activeFocusItem && !articleView.webFocused) articleView.scrollTarget().forceActiveFocus() }
    onWatchingChanged: {
        if (watching) {
            if (visibility !== Window.FullScreen || !windowReturn.running) visibilityBefore = visibility
            showFullScreen()
        } else if (visibility === Window.FullScreen && visibilityBefore !== Window.FullScreen) {
            visibility = visibilityBefore
            if (animatesFullScreen) windowReturn.begin()
        }
    }
    // A Mac ignores the request while it still animates into full screen, and then says that it is there.
    property bool animatesFullScreen: Qt.platform.os === "osx"
    Timer {
        id: windowReturn
        property int left: 0
        function begin() { left = 20; restart() }
        interval: 100; repeat: true
        onTriggered: {
            if (!win.watching && win.visibility === Window.FullScreen) win.visibility = win.visibilityBefore
            if (win.watching || --left <= 0) stop()
        }
    }
    // The desktop can end it too. It answers late, so a state it just left can still be reported after a new request.
    Timer { interval: 500; running: win.watching && win.visibility !== Window.FullScreen; onTriggered: articleView.leaveFullScreen() }
    // A dialog has to be seen.
    onModalChanged: if (modal) articleView.leaveFullScreen()

    // ---- keyboard map -----------------------------------------------------------
    // An open context menu takes the keys: arrows walk its items, and letters must not act behind it.
    readonly property bool menuOpen: sidebar.menuOpen || articleList.menuOpen || articleView.menuOpen
    // So does a video in full screen, whose player has its own keys for pause, sound and moving in it.
    readonly property bool readerEnabled: !welcome && !modal && !menuOpen && !watching
    readonly property bool keysEnabled: readerEnabled && !typing
    readonly property bool arrowsEnabled: keysEnabled
    Shortcut { sequences: ["Left"]; enabled: win.arrowsEnabled; onActivated: win.moveByKey(() => win.stepInGroup(-1) || win.moveFocus(-1)) }
    Shortcut { sequences: ["Right"]; enabled: win.arrowsEnabled; onActivated: win.moveByKey(() => win.stepInGroup(1) || win.moveFocus(1)) }
    // The page keeps Tab for its links. Platforms differ in how they report Shift+Tab.
    readonly property bool tabEnabled: readerEnabled && !articleView.webFocused
    Shortcut { sequences: ["Tab"]; enabled: win.tabEnabled; onActivated: win.moveByKey(() => win.focusStep(1)) }
    Shortcut { sequences: ["Shift+Tab", "Shift+Backtab", "Backtab"]; enabled: win.tabEnabled
               onActivated: win.moveByKey(() => win.focusStep(-1)); onActivatedAmbiguously: activated() }
    // A key held down pauses at a stop until it is pressed again, or it would open and read articles unseen.
    Shortcut { sequences: ["Down"]; autoRepeat: !articleView.atStop; enabled: win.arrowsEnabled; onActivated: win.arrowStep(1) }
    Shortcut { sequences: ["Up"]; autoRepeat: !articleView.atStop; enabled: win.arrowsEnabled; onActivated: win.arrowStep(-1) }
    Shortcut { id: accountsKey; sequences: ["U"]; enabled: win.keysEnabled; onActivated: win.moveByKey(win.toggleAccounts) }
    Shortcut { id: sidebarKey; sequences: ["Ctrl+\\"]; enabled: win.keysEnabled; onActivated: win.moveByKey(win.toggleSidebar) }
    Shortcut { id: nextKey; sequences: ["J"]; autoRepeat: !articleView.atStop; enabled: win.keysEnabled; onActivated: win.step(1) }
    Shortcut { id: previousKey; sequences: ["K"]; autoRepeat: !articleView.atStop; enabled: win.keysEnabled; onActivated: win.step(-1) }
    // Overlay/stack modes: Enter opens what J/K selected (accounts → sidebar → the selected view's list).
    // From the list (any mode) it goes to the rendered article, as Right would without the web page.
    Shortcut { autoRepeat: false; sequences: ["Return", "Enter"]
               enabled: win.keysEnabled && ((win.mode !== 3 && win.focusedPane <= 1) || (win.focusedPane === 2 && articleView.articleId > 0))
               onActivated: win.moveByKey(() => win.ensureFocusVisible(win.focusedPane + 1)) }
    Shortcut { id: nextViewKey; sequences: ["N"]; enabled: win.keysEnabled; onActivated: sidebar.next() }
    Shortcut { id: previousViewKey; sequences: ["P"]; enabled: win.keysEnabled; onActivated: sidebar.previous() }
    Shortcut { id: folderKey; sequences: ["X"]; enabled: win.keysEnabled; onActivated: sidebar.toggleFolder() }
    // The open article, not the list's selection: a view switch clears the latter while the article stays shown.
    Shortcut { id: readKey; sequences: ["M"]; enabled: win.keysEnabled && articleView.info.canMarkRead === true; onActivated: articleView.toggleRead() }
    Shortcut { id: starKey; sequences: ["S"]; enabled: win.keysEnabled && articleView.info.canStar === true; onActivated: articleView.toggleStar() }
    Shortcut { id: refreshKey; sequences: ["R"]; enabled: win.keysEnabled; onActivated: App.refresh() }
    Shortcut { id: openKey; sequences: ["V"]; enabled: win.keysEnabled; onActivated: articleView.openInBrowser(false) }
    Shortcut { id: backgroundKey; sequences: ["B"]; enabled: win.keysEnabled; onActivated: articleView.openInBrowser(true) }
    Shortcut { id: copyLinkKey; sequences: ["Shift+C"]; enabled: win.keysEnabled; onActivated: articleView.copyLink() }
    Shortcut { id: readerKey; sequences: ["T"]; enabled: win.keysEnabled; onActivated: articleView.toggleReader() }
    Shortcut { id: bionicKey; sequences: ["Shift+B"]; enabled: win.keysEnabled; onActivated: articleView.toggleBionic() }
    Shortcut { id: saveKey; sequences: ["L"]; enabled: win.keysEnabled; onActivated: articleView.addToReadLater() }
    Shortcut { id: tagsKey; sequences: ["G"]; autoRepeat: false; enabled: win.keysEnabled; onActivated: articleView.editTags() }
    Shortcut { sequences: ["H"]; autoRepeat: false; enabled: win.keysEnabled; onActivated: articleView.highlightSelection(false) }
    Shortcut { sequences: ["Shift+H"]; autoRepeat: false; enabled: win.keysEnabled; onActivated: articleView.showHighlights() }
    Shortcut { sequences: ["Space"]; enabled: win.keysEnabled; onActivated: articleView.pageDown() }
    Shortcut { sequences: ["Shift+Space"]; enabled: win.keysEnabled; onActivated: articleView.pageUp() }
    Shortcut { id: clearKey; sequences: ["C"]; enabled: win.keysEnabled; onActivated: articleList.clearRead() }
    Shortcut { sequence: "Ctrl+Z"; autoRepeat: false; enabled: win.keysEnabled; onActivated: App.undoMarkRead() }
    Shortcut { id: markAllKey; sequences: ["A"]; autoRepeat: false; enabled: win.keysEnabled; onActivated: win.markAllRead() }
    Shortcut { sequences: ["/"]; enabled: win.keysEnabled; onActivated: win.openSearch() }
    Shortcut { id: findKey; sequences: ["Ctrl+F"]; enabled: win.readerEnabled; onActivated: win.openSearch() }
    Shortcut { id: addFolderKey; sequence: "Ctrl+Shift+N"; enabled: win.keysEnabled; onActivated: editor.begin(4, 0, false, 0) }
    Shortcut { sequence: KeyMap.reorder; enabled: win.arrowsEnabled && win.focusedPane === 1; onActivated: win.reorder() }
    Shortcut { sequence: "F2"; enabled: win.arrowsEnabled && win.focusedPane === 1; onActivated: sidebar.manageCurrent(false) }
    Shortcut { sequence: "Delete"; enabled: win.arrowsEnabled && win.focusedPane === 1; onActivated: sidebar.manageCurrent(true) }
    // The open article, as S and M. The web page keeps its own Delete.
    Shortcut { sequence: "Delete"; autoRepeat: false
               enabled: win.arrowsEnabled && win.focusedPane >= 2 && !win.browserOpen && articleView.info.saved === true
               onActivated: win.requestDeleteSaved(win.currentArticleId) }
    Shortcut { id: addFeedKey; sequences: ["Ctrl+N", "Meta+N"]; enabled: !win.modal; onActivated: addFeed.show() }
    // The view-mode switch, left to right: Starred, Unread, All.
    Shortcut { id: starredKey; sequences: ["Ctrl+1"]; enabled: win.readerEnabled; onActivated: articleList.viewSwitch.selectMode(2) }
    Shortcut { id: unreadKey; sequences: ["Ctrl+2"]; enabled: win.readerEnabled; onActivated: articleList.viewSwitch.selectMode(1) }
    Shortcut { id: allKey; sequences: ["Ctrl+3"]; enabled: win.readerEnabled; onActivated: articleList.viewSwitch.selectMode(0) }
    Shortcut { id: addUrlKey; sequences: ["Ctrl+L"]; enabled: !win.modal && !win.menuOpen; onActivated: addUrl.show() }
    // Also above Settings; the popup itself is a dialog, so this is what closes it again. "?" is
    // Shift+/ on most layouts and platforms differ in whether the event keeps the Shift, so both
    // are bound (and a platform that matches both reports the press as ambiguous).
    function toggleShortcuts() { if (shortcutsDlg.open) shortcutsDlg.close(); else shortcutsDlg.show() }
    Shortcut { id: helpKey; autoRepeat: false; sequences: ["?", "Shift+?"]; enabled: !win.typing && !win.watching && (!dialogs.dialogOpen || shortcutsDlg.open)
               onActivated: win.toggleShortcuts(); onActivatedAmbiguously: win.toggleShortcuts() }
    // Dialogs first: one opened from Settings sits above it and must close before Settings does.
    Shortcut { autoRepeat: false; sequences: ["Ctrl+,"]; enabled: !dialogs.dialogOpen; onActivated: win.toggleSettings() }
    // Let the focused dialog, picker or menu handle its own Escape, including
    // when it is on top of Settings or has an open combo box.
    Shortcut { autoRepeat: false; sequences: ["Escape"]; enabled: win.readerEnabled && !sidebar.pendingDrag; onActivated: {
        if ((win.activeFocusItem instanceof ToolButton && !articleList.searchFocused) || syncNotice.activeFocus)
            win.moveByKey(() => win.focusPane(win.focusedPane))
        else if (articleList.searchOpen) { articleList.closeSearch(); win.ensureFocusVisible(2) }
        else if (win.typing) win.focusPane(win.focusedPane)
        else win.popStack() } }

    Shortcut { autoRepeat: false; sequences: ["Escape"]; enabled: win.watching; onActivated: articleView.leaveFullScreen() }

    // ---- menu bar ---------------------------------------------------------------
    property alias appMenu: appMenu
    property int undoable: 0                                   // articles that Undo would mark unread again
    readonly property bool commandsEnabled: !modal && !menuOpen && !watching
    function canManage(removing) {
        if (!readerEnabled || sidebar.currentRow < 0) return false
        if (App.viewKind === 4 || App.viewKind === 5) return editor.allows(editor.detailsOf(App.viewKind, App.viewId), removing)
        return App.viewKind === 7
    }
    function reorder() { sidebar.startMove(App.sidebar.rowForView(App.viewKind, App.viewId)) }
    function refreshView() { if (App.viewKind === 4) App.refreshFolder(App.viewId); else App.openFeedMenuAction(App.viewId, "refresh") }
    // Settings first, as what covers the window. The red button always closes the window.
    function closeFront() { if (settingsPage.open) settingsPage.close(); else close() }
    // An editing command belongs to the text field with the focus, or to what is selected in the article or web page.
    function canEdit(command) {
        const field = typing ? activeFocusItem : null
        if (!field) return !modal && articleView.canEdit(command)
        switch (command) {
        case "undo": return field.canUndo
        case "redo": return field.canRedo
        case "paste": return field.canPaste
        case "selectAll": return field.length > 0
        default: // Qt does not copy out of a password field.
            return field.selectedText.length > 0 && (field.echoMode ?? TextInput.Normal) === TextInput.Normal && (command === "copy" || !field.readOnly)
        }
    }
    function edit(command) { if (typing) activeFocusItem[command](); else articleView.edit(command) }
    // An article has nothing to type in, which Qt does not tell. Undo is for Mark All as Read there, and beside a web page's fields.
    function canType(command) { return (typing || (browserOpen && articleView.webFocused)) && canEdit(command) }
    function undo() { if (typing) edit("undo"); else articleView.undo() }
    // An open menu of Qt, or a web page's own alert, takes the keys from every Shortcut without disabling it.
    function popupHasKeys() {
        let item = activeFocusItem
        while (item && item !== Overlay.overlay) item = item.parent
        return !!item
    }
    AppMenu {
        id: appMenu
        blocked: () => sidebar.reordering || win.menuOpen || win.popupHasKeys()
        readonly property var info: articleView.info
        readonly property bool hasLink: !!info.url
        menus: [
            { title: "File", items: [
                { text: "Add Subscription…", key: addFeedKey },
                { text: "New Folder…", key: addFolderKey },
                { text: "Save Link to Read Later…", key: addUrlKey },
                {},
                { text: "Import OPML…", when: () => win.commandsEnabled, run: () => settingsPage.chooseImport() },
                { text: "Export OPML…", when: () => win.commandsEnabled, run: () => settingsPage.showExports() },
                {},
                { text: () => settingsPage.open ? "Close Settings" : "Close Window", keys: "Ctrl+W", menuOnly: true, system: "performClose:",
                  when: () => !dialogs.dialogOpen && !win.menuOpen, run: () => win.closeFront() } ] },
            { title: "Edit", items: [
                { text: "Undo", keys: "Ctrl+Z", system: "undo:", when: () => win.canType("undo") || (win.keysEnabled && win.undoable > 0), run: () => win.undo() },
                { text: "Redo", keys: "Ctrl+Shift+Z", system: "redo:", when: () => win.canType("redo"), run: () => win.edit("redo") },
                {},
                { text: "Cut", keys: "Ctrl+X", system: "cut:", when: () => win.canType("cut"), run: () => win.edit("cut") },
                { text: "Copy", keys: "Ctrl+C", system: "copy:", when: () => win.canEdit("copy"), run: () => win.edit("copy") },
                { text: "Paste", keys: "Ctrl+V", system: "paste:", when: () => win.canType("paste"), run: () => win.edit("paste") },
                { text: "Select All", keys: "Ctrl+A", system: "selectAll:", when: () => win.canEdit("selectAll"), run: () => win.edit("selectAll") },
                {},
                { text: "Find", keys: "Ctrl+F", when: () => findKey.enabled || (settingsPage.open && settingsPage.enabled),
                  run: () => { if (settingsPage.open) settingsPage.startSearch(); else win.openSearch() } } ] },
            { title: "View", items: [
                { text: "Starred", key: starredKey, on: () => App.viewMode === 2 },
                { text: "Unread", key: unreadKey, on: () => App.viewMode === 1 },
                { text: "All", key: allKey, on: () => App.viewMode === 0 },
                {},
                { text: () => win.visiblePanes().includes(1) ? "Hide Sidebar" : "Show Sidebar", key: sidebarKey },
                { text: () => win.accountsVisible ? "Hide Accounts" : "Show Accounts", key: accountsKey },
                {},
                { text: "Standard List", when: () => win.commandsEnabled, on: () => !App.settings.compactList, run: () => App.settings.compactList = false },
                { text: "Ultra-compact List", when: () => win.commandsEnabled, on: () => App.settings.compactList, run: () => App.settings.compactList = true },
                {},
                { text: "Enter Full Screen", keys: "Ctrl+Meta+F", system: "toggleFullScreen:" } ] },
            { title: "Subscriptions", items: [
                { text: "Refresh All", key: refreshKey },
                { text: () => App.viewKind === 4 ? "Refresh Folder" : "Refresh Feed",
                  when: () => win.readerEnabled && (App.viewKind === 5 || (App.viewKind === 4 && App.canRefreshFolder(App.viewId))), run: () => win.refreshView() },
                {},
                { text: "Previous Subscription", key: previousViewKey },
                { text: "Next Subscription", key: nextViewKey },
                {},
                { text: "Expand or Collapse Folder", key: folderKey, when: () => App.viewKind === 4 && sidebar.currentRow >= 0 },
                {},
                { text: "Reorder…", when: () => win.readerEnabled && App.sidebar.canDrag(App.sidebar.rowForView(App.viewKind, App.viewId)),
                  run: () => { if (win.visiblePanes().includes(1)) win.focusPane(1); else win.toggleSidebar()
                               win.reorder() } },
                { text: () => App.viewKind === 7 ? "Edit Tag…" : App.viewKind === 4 ? "Edit Folder…" : "Edit Subscription…",
                  when: () => win.canManage(false), run: () => { win.ensureFocusVisible(1); sidebar.manageCurrent(false) } },
                { text: () => App.viewKind === 7 ? "Remove Tag…" : App.viewKind === 4 ? "Remove Folder…" : "Remove Subscription…",
                  when: () => win.canManage(true), run: () => { win.ensureFocusVisible(1); sidebar.manageCurrent(true) } } ] },
            { title: "Article", items: [
                { text: "Previous Article", key: previousKey, run: () => articleList.previous() },
                { text: "Next Article", key: nextKey, run: () => articleList.next() },
                {},
                { text: "Reader View", key: readerKey, when: () => !!appMenu.info.id, on: () => articleView.readerView && !win.browserOpen },
                { text: "Bionic Reading", key: bionicKey, on: () => App.settings.bionic },
                {},
                { text: "Open in Browser", key: openKey, when: () => appMenu.hasLink },
                { text: "Open in Background", key: backgroundKey, when: () => appMenu.hasLink },
                { text: "Copy Link", key: copyLinkKey, when: () => appMenu.hasLink },
                {},
                { text: () => appMenu.info.isStarred ? "Unstar" : "Star", key: starKey },
                { text: () => appMenu.info.isRead ? "Mark as Unread" : "Mark as Read", key: readKey },
                { text: "Save to Read Later", key: saveKey, when: () => appMenu.hasLink },
                { text: "Tags…", key: tagsKey, when: () => appMenu.info.saved === true },
                {},
                { text: "Mark All as Read…", key: markAllKey },
                { text: "Clear Read Articles", key: clearKey } ] },
            { title: "Window", items: [
                { text: "Minimize", keys: "Ctrl+M", system: "performMiniaturize:" },
                { text: "Zoom", system: "performZoom:" },
                {},
                { text: "Bring All to Front", system: "arrangeInFront:" } ] },
            { title: "Help", items: [
                { text: "Keyboard Shortcuts", key: helpKey },
                { text: "What's New", when: () => win.commandsEnabled, run: () => settingsPage.showChanges() },
                {},
                { text: "Rill Website", run: () => Qt.openUrlExternally("https://rill.zainou.com") },
                { text: "Report a Problem", run: () => Qt.openUrlExternally("https://github.com/zainouhq/rill/issues") } ] }
        ]
    }

    Component.onCompleted: {
        // App starts on the top row of the remembered mode, its sidebar already built in that mode;
        // only a window opened over another view (the tests) has to select it.
        if (App.viewKind !== 3) App.selectView(3, 0)
        sidebar.syncSelection()
        focusPane(2)
    }
}
