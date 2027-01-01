pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Dialogs
import QtQuick.Controls.Basic as Controls
import Rill

FocusScope {
    id: page
    property bool open: false
    signal connectRequested()
    signal relogin(var accountId)
    signal removeAccount(var accountId)
    signal editHideRule(var rule)          // null adds a rule
    signal importRequested(string path)    // the OPML file to preview before importing
    signal fileCancelled()
    signal changesRequested(var changes)   // in versions of Rill
    signal syncSetUpRequested()
    signal syncSignInRequested()
    signal syncDisconnectRequested()
    signal dismissNoteRequested(var note)
    readonly property bool choosingFile: importDialog.visible || exportDialog.visible || exportReadLater.visible
    signal closed()
    anchors.fill: parent
    visible: open || opacity > 0
    opacity: open ? 1 : 0
    z: 55
    Behavior on opacity { NumberAnimation { duration: Style.d(Style.fade) } }
    // forceActiveFocus() on the page later (e.g. after a dialog opened from here closes) returns to the last focused control.
    function show() {
        // Keep custom values from rill.conf selectable without rebuilding a
        // focused group when the reader picks a different value.
        sizes.options = withCurrent([15, 17, 19, 21], App.settings.readingFontSize)
        spacings.options = withCurrent([140, 160, 180], App.settings.readingLineHeight)
        search.text = ""
        fontField.text = App.settings.readingFont
        refreshRules()
        refreshExports()
        currentSection = 0
        browsing = narrow
        open = true
        Style.scrollToY(menu, 0)
        Style.scrollToY(content, 0)
        if (narrow) navigation.itemAt(0).forceActiveFocus(Qt.TabFocusReason)
        else content.forceActiveFocus()
    }
    function withCurrent(presets, value) {
        return presets.includes(value) ? presets : presets.concat(value).sort((a, b) => a - b)
    }
    function showAccounts() {
        show()
        jumpTo(accountsSection, connectButton)
    }
    function showSync(notes = false) {
        if (!open) show()
        jumpTo(syncSection, (notes ? syncSettings.firstNoteControl() : null) ?? syncSettings.firstControl)
    }
    function showExports() {
        show()
        jumpTo(files, null, exportSubscriptions)
    }
    function showChanges() { changesRequested([...(updates ? updates.notes : []), ...App.whatsNew.all]) }
    function checkForUpdates() {
        if (!updates) return
        if (!open) show()
        // Join a background check to request its result, but leave an existing offer intact.
        if (!["available", "downloading", "ready"].includes(updates.status)) updates.check()
        jumpTo(general, updateAction.enabled ? updateAction : updateRow)
    }
    function revealAccount(id) {
        if (!open || !enabled) return
        for (let i = 0; i < servers.count; ++i) {
            const row = servers.itemAt(i)
            if (row && row.modelData.accountId === id) {
                jumpTo(accountsSection, row.preference)
                return
            }
        }
    }
    component AccountRow: SettingRow {
        id: accountRow
        required property var modelData
        property bool remote: false
        property alias preference: preference
        property bool on: App.markReadOnScroll(modelData.accountId)
        property var details: App.accountDetails(modelData.accountId)
        readonly property bool supported: modelData.kind === "miniflux" || modelData.kind === "freshrss"
        objectName: remote ? "connectedAccount" + modelData.accountId : ""
        label: modelData.name
        hint: {
            if (!remote) return modelData.kind === "readlater" ? "Saved links" : "Local feeds"
            if (!supported) return "Remote feeds"
            const mini = modelData.kind === "miniflux"
            const user = details.username ? " · " + (mini ? "User ID " : "") + details.username : ""
            const lines = [(mini ? "Miniflux" : "FreshRSS") + user + " · #" + modelData.accountId]
            if (details.endpoint) lines.push(details.endpoint)
            const count = details.subscriptions
            const total = count >= 0 ? count + (count === 1 ? " subscription" : " subscriptions") : ""
            if (details.syncing) lines.push(details.lastSyncAt ? "Syncing…" : "Signed in · First sync in progress…")
            else if (details.needsLogin) lines.push("Sync failed · Sign in again")
            else if (details.lastError) {
                const help = details.lastError.startsWith("keyring:") ? "Unlock the keyring and retry"
                           : details.lastError.startsWith("network:") ? "Check your connection and retry" : "Retry sync"
                lines.push((details.lastSyncAt ? "" : "Account saved · ") + "Sync failed · " + help)
            } else if (!details.lastSyncAt) lines.push("Signed in · First sync pending")
            else lines.push("Signed in · Sync complete")
            if (total && (details.lastSyncAt || count)) lines.push(total)
            if (details.lastSyncAt) lines.push("Last successful sync " + new Date(details.lastSyncAt * 1000).toLocaleString(Qt.locale(), Locale.ShortFormat))
            return lines.join("\n")
        }
        Connections {
            target: App
            function onAccountStatusChanged(id) {
                if (!id || id === accountRow.modelData.accountId)
                    accountRow.details = App.accountDetails(accountRow.modelData.accountId)
            }
            function onScrollPreferenceRejected(accountId, on) {
                if (accountId === accountRow.modelData.accountId) accountRow.on = on
            }
        }
        Text {
            width: Math.min(implicitWidth, Math.max(50, accountRow.width - preference.width - 3 * (removeButton.width + 8) - 8))
            wrapMode: Text.Wrap
            text: "Mark read on scroll"
            color: Style.readable(Theme.darkForeground, Theme.background)
            font.family: Style.desktop.uiFamily
            font.pixelSize: Style.px(11)
            anchors.verticalCenter: parent.verticalCenter
        }
        Toggle {
            id: preference
            Accessible.description: accountRow.hint
            label: "Mark read on scroll for " + accountRow.modelData.name
            enabled: checked || accountRow.details.canMarkRead === true
            opacity: enabled ? 1 : 0.4
            checked: accountRow.on
            onToggled: function(c) {
                // Move focus before the last allowed toggle disables this control.
                if (activeFocus && !c && !accountRow.details.canMarkRead) page.focusStep(1)
                accountRow.on = c
                App.setMarkReadOnScroll(accountRow.modelData.accountId, c)
            }
        }
        ToolButton {
            visible: accountRow.supported && !accountRow.details.syncing && !accountRow.details.needsLogin
                     && (!!accountRow.details.lastError || !accountRow.details.lastSyncAt)
            iconSource: Icons.refresh
            label: "Retry sync"
            onClicked: { preference.forceActiveFocus(); App.refreshAccount(accountRow.modelData.accountId) }
        }
        ToolButton { visible: accountRow.supported; iconSource: Icons.user; label: "Sign in again"; onClicked: { forceActiveFocus(); page.relogin(accountRow.modelData.accountId) } }
        ToolButton { id: removeButton; visible: accountRow.details.canRemove === true; iconSource: Icons.trash; label: "Remove account"; onClicked: { forceActiveFocus(); page.removeAccount(accountRow.modelData.accountId) } }
    }
    property var updates: App.updates            // null for a copy that something else updates
    function chooseImport() { importDialog.open() }
    property var exportChoices: []
    function refreshExports() {
        const next = App.exportAccounts()
        if (JSON.stringify(next) !== JSON.stringify(exportChoices)) exportChoices = next
    }
    Connections {
        target: App.accounts
        function onAccountsChanged() { page.refreshExports() }
    }
    function close() { if (!open) return; open = false; closed() }
    function megabytes(bytes) { return bytes > 0 && bytes < 100 * 1024 ? "under 0.1 MB" : (bytes / (1024 * 1024)).toFixed(1) + " MB" }

    component SettingAction: Dialog.Action {
        cornerRadius: Style.desktop.selectionRadius * 0.75
        font: Style.desktop.label.font
        Rectangle {
            anchors.fill: parent
            z: -1
            color: Theme.withAlpha(Theme.foreground, 0.09)
            border.color: Style.divider
            radius: parent.cornerRadius
        }
    }
    component Panel: Rectangle {
        default property alias rows: body.data
        width: parent.width
        height: body.height + 4
        radius: Style.desktop.selectionRadius
        color: Theme.withAlpha(Theme.foreground, 0.045)
        border.color: Theme.withAlpha(Theme.foreground, 0.08)
        Column {
            id: body
            x: 14; y: 2
            width: parent.width - 28
        }
    }
    component NavItem: ToolButton {
        width: sectionsBar.width
        height: Math.max(38, Math.ceil(implicitHeight) + 16)
        cornerRadius: Style.desktop.selectionRadius
        leftAligned: true
        textBesideIcon: true
        wrapText: true
        font: Style.desktop.label.font
        activeFill: Style.desktop.selectionFill
        readonly property color surface: page.narrow ? Theme.background : Style.desktop.sidebarSurface
        textColor: Style.readable(active ? Theme.brightForeground : Theme.foreground, active ? Qt.tint(surface, activeFill) : surface)
    }
    component Section: Column {
        required property string title
        required property url icon
        property string aliases: ""
        // Pairs of the actual row and extra search terms. Never index private
        // feed names, account details, notes or filter contents.
        property var entries: []
        visible: page.sections[page.currentSection] === this
        spacing: 6
        width: parent.width
    }
    component Heading: Text {
        width: parent.width
        color: Theme.brightForeground
        font.family: Style.desktop.uiFamily
        font.pixelSize: Style.px(15)
        font.bold: true
        wrapMode: Text.Wrap
        bottomPadding: 4
    }
    readonly property var sections: [general, reading, images, hidden, accountsSection, syncSection, files, shortcuts]
    property int currentSection: 0
    readonly property bool narrow: width < Math.max(760, Style.fit(600))
    property bool browsing: false

    readonly property bool searching: search.text.trim().length > 0
    readonly property var matches: {
        if (!searching) return []
        const words = search.text.toLowerCase().trim().split(/\s+/)
        const found = []
        function matchesAll(text) { return words.every(w => text.toLowerCase().includes(w)) }
        for (const section of sections) {
            if (matchesAll(section.title + " " + section.aliases))
                found.push({ section, row: null })
            for (const [row, terms] of section.entries)
                if (matchesAll(section.title + " " + row.label + " " + terms))
                    found.push({ section, row })
        }
        return found
    }
    function startSearch() {
        if (narrow) browsing = true
        search.focusInput()
    }
    function stepResult(index) {
        if (index < 0) search.focusInput()
        else if (index < results.count) results.itemAt(index).forceActiveFocus(Qt.TabFocusReason)
        revealFocus()
    }
    Shortcut { sequence: "Ctrl+F"; enabled: page.open && page.enabled; onActivated: page.startSearch() }

    function browse() {
        browsing = true
        navigation.itemAt(currentSection).forceActiveFocus(Qt.TabFocusReason)
        revealFocus()
    }
    onNarrowChanged: {
        if (!open) return
        if (narrow) {
            browsing = search.inputFocused || sectionsBar.children.some(button => button.focus)
            if (!browsing) search.text = ""
        } else if (backButton.focus) navigation.itemAt(currentSection).focus = true
        Qt.callLater(revealFocus)
    }
    function jumpTo(section, target, row) {
        search.text = ""
        currentSection = sections.indexOf(section)
        browsing = false
        column.forceLayout()
        Style.scrollToY(content, 0)
        content.forceActiveFocus()
        const stops = row ? Style.tabStops(row) : []
        const next = target || stops[0] || row || Style.tabTarget(section, 1)
                     || (narrow ? backButton : navigation.itemAt(currentSection))
        next.forceActiveFocus(Qt.TabFocusReason)
        revealFocus()
    }
    function moveSection(step) {
        jumpTo(sections[(currentSection + step + sections.length) % sections.length])
    }
    Shortcut { sequence: "Ctrl+PgUp"; enabled: page.open && page.enabled; autoRepeat: false; onActivated: page.moveSection(-1) }
    Shortcut { sequence: "Ctrl+PgDown"; enabled: page.open && page.enabled; autoRepeat: false; onActivated: page.moveSection(1) }
    function focusStep(step) {
        const next = Style.tabTarget(page, step)
        if (!next) return true
        next.forceActiveFocus(step > 0 ? Qt.TabFocusReason : Qt.BacktabFocusReason)
        revealFocus()
        return true
    }
    function revealFocus() {
        if (!open || !activeFocus) return
        Style.reveal(menu, Window.activeFocusItem)
        let target = Window.activeFocusItem
        for (let p = target; p && p !== content; p = p.parent) {
            // The update row's text is the result of its button, so both stay in view.
            if ((p === updateRow || p instanceof AccountRow) && p.height <= content.height) { target = p; break }
        }
        Style.reveal(content, target)
    }
    // Arrow keys may move between different lines of a wrapped control.
    Connections {
        target: page.Window.window
        enabled: page.open && page.activeFocus
        function onActiveFocusItemChanged() { Qt.callLater(page.revealFocus) }
    }
    onActiveFocusChanged: if (activeFocus) Qt.callLater(revealFocus)
    Keys.onPressed: e => {
        if (e.key === Qt.Key_Slash && !e.modifiers && !fontField.inputFocused && !search.inputFocused) {
            startSearch()
            e.accepted = true
        } else e.accepted = Style.pageKey(content.visible && !searching ? content : menu, e)
    }
    Keys.onTabPressed: e => e.accepted = focusStep(e.modifiers & Qt.ShiftModifier ? -1 : 1)
    Keys.onBacktabPressed: e => e.accepted = focusStep(-1)
    Keys.onEscapePressed: e => {
        if (e.isAutoRepeat) return
        if (search.text) { search.text = ""; search.focusInput() }
        else page.close()
    }

    // A rule change rebuilds the rule rows. Keep keyboard focus on the same control.
    property int focusRule: -1
    property string focusPart: ""
    property int hiddenCount: 0
    property var rulePlaces: ({})            // what to call each place that a rule is limited to
    function refreshRules() {
        hiddenCount = App.hideRuleSummary().hidden
        refreshPlaces()
    }
    function refreshPlaces() {
        const places = {}
        if (App.hideRules.some(r => r.scope)) for (const scope of App.ruleScopes())
            places[scope.key] = scope.path + scope.suffix
        rulePlaces = places
    }
    // What the rule does, what it looks for and where.
    function ruleSummary(rule) {
        const list = names => names.length < 2 ? names.join("") : names.slice(0, -1).join(", ") + " and " + names[names.length - 1]
        const does = list([rule.markRead ? "mark as read" : "", rule.star ? "star" : "", rule.saveLater ? "save to Read Later" : "", rule.notify ? "notify" : ""].filter(n => n))
        const fields = list([["title", "titles"], ["summary", "summaries"], ["author", "authors"], ["text", "text"], ["link", "links"]]
                            .filter(([field]) => rule[field]).map(([, name]) => name))
        return [rule.acts ? does.charAt(0).toUpperCase() + does.slice(1) : "Hide",
                rule.pattern ? (rule.regex ? "Regular expression" : "Words") + " in " + fields : "",
                rule.scope ? rulePlaces[rule.scope] || "" : "Everywhere",
                rule.enabled ? "" : "off"].filter(part => part).join(" · ")
    }
    Connections {
        target: App
        function onHideRulesChanged() { page.refreshRules() }
        // A sync can rename or move what a rule is limited to.
        function onAccountStatusChanged(id) { if (page.open && !id) Qt.callLater(page.refreshPlaces) }
        // Stars and refreshes change what rules hide too.
        function onArticleDetailsChanged() { if (page.open) page.hiddenCount = App.hideRuleSummary().hidden }
    }

    // Keep Settings in the window so file pickers and account dialogs retain
    // their owner and the reader keeps its scroll position.
    MouseArea { anchors.fill: parent; acceptedButtons: Qt.AllButtons; hoverEnabled: true; onWheel: w => w.accepted = true }
    Rectangle { anchors.fill: parent; color: Theme.background }
    Rectangle {
        id: frame
        objectName: "settingsFrame"
        anchors.centerIn: parent
        readonly property real sidebarWidth: page.narrow ? 0 : Style.fit(216)
        readonly property real inset: page.narrow ? 16 : 26
        readonly property real header: Math.max(66, title.height + 30)
        readonly property bool splitPreview: reading.visible && !page.narrow && content.width >= Style.fit(760)
        width: page.narrow ? parent.width : Math.min(parent.width - 48, sidebarWidth + Style.fit(830))
        height: page.narrow ? parent.height : Math.min(parent.height - 40, Style.fit(680))
        radius: page.narrow ? 0 : Style.desktop.selectionRadius * 1.5
        color: Theme.background
        Rectangle {
            visible: !page.narrow
            anchors { left: parent.left; top: parent.top; bottom: parent.bottom }
            width: frame.sidebarWidth
            radius: frame.radius
            color: Style.desktop.sidebarSurface
            Rectangle { anchors.right: parent.right; width: parent.radius; height: parent.height; color: parent.color }
            Rectangle { anchors.right: parent.right; width: 1; height: parent.height; color: Style.divider }
        }
        Rectangle { anchors.fill: parent; radius: parent.radius; color: "transparent"; border.color: Style.divider; visible: !page.narrow }
        ToolButton {
            id: backButton
            objectName: "settingsBack"
            visible: page.narrow && content.visible
            x: 8; y: (frame.header - height) / 2
            width: 32; height: 32
            iconSource: Icons.back
            cornerRadius: Style.desktop.selectionRadius
            label: "Back to categories"
            onClicked: page.browse()
        }
        Text {
            visible: !page.narrow
            x: 22; y: (frame.header - height) / 2
            text: "Settings"
            color: Style.readable(Theme.brightForeground, Style.desktop.sidebarSurface)
            font.family: Style.desktop.uiFamily
            font.pixelSize: Style.px(18)
            font.weight: Font.DemiBold
        }
        Text {
            id: title
            x: backButton.visible ? backButton.x + backButton.width + 6 : frame.sidebarWidth + frame.inset
            y: (frame.header - height) / 2
            width: closeButton.x - x - 6
            text: content.visible ? page.sections[page.currentSection].title : "Settings"
            color: Theme.brightForeground
            font.family: Style.desktop.uiFamily
            font.pixelSize: Style.px(page.narrow ? 18 : 22)
            font.weight: Font.DemiBold
            wrapMode: Text.Wrap
        }
        Flickable {
            id: content
            objectName: "settingsContent"
            visible: !page.narrow || !page.browsing
            anchors { left: parent.left; leftMargin: frame.sidebarWidth + frame.inset
                      right: parent.right; rightMargin: frame.inset
                      top: parent.top; topMargin: frame.header; bottom: parent.bottom; bottomMargin: 16 }
            onHeightChanged: Qt.callLater(page.revealFocus)
            onContentHeightChanged: Qt.callLater(page.revealFocus)
            contentHeight: column.height
            boundsBehavior: Flickable.StopAtBounds
            clip: true
            focus: true
            Controls.ScrollBar.vertical: Controls.ScrollBar {
                parent: frame
                x: frame.width - width - 2
                y: content.y
                height: content.height
            }
            Column {
                id: column
                width: frame.splitPreview ? Math.floor(content.width * 0.56) : content.width
                spacing: 24

                Section {
                    id: general
                    title: "General"
                    icon: Icons.settings
                    entries: [[refreshRow, "interval minutes manual"], [retentionRow, "retention days forever"],
                              [densityRow, "standard compact summaries"], [motionRow, "animations"]]
                             .concat(page.updates ? [[autoRow, ""], [updateRow, "version check for updates"]] : [], [[whatsNewRow, "changelog changes version updates"]])
                    Heading { text: "Feeds" }
                    Panel {
                        SettingRow {
                            id: refreshRow
                            label: "Refresh feeds"
                            hint: App.settings.refreshIntervalMinutes === 0 ? "Press R to refresh." : ""
                            SettingPicker {
                                objectName: "refreshInterval"
                                label: refreshRow.label
                                options: [0, 5, 15, 30, 60]
                                format: n => n === 0 ? "Manually" : n === 60 ? "Every hour" : n === 1 ? "Every minute" : "Every " + n + " minutes"
                                value: App.settings.refreshIntervalMinutes
                                onChosen: value => App.settings.refreshIntervalMinutes = value
                            }
                        }
                        SettingRow {
                            id: retentionRow
                            label: "Keep read articles"
                            hint: "Starred articles are always kept."
                            SettingPicker {
                                objectName: "retention"
                                label: retentionRow.label
                                options: [7, 30, 90, 365, 0]
                                format: n => n === 0 ? "Forever" : n === 1 ? "1 day" : n + " days"
                                value: App.settings.retentionDays
                                onChosen: value => App.settings.retentionDays = value
                            }
                        }
                    }
                    Heading { text: "Interface"; topPadding: 12 }
                    Panel {
                        SettingRow {
                            id: densityRow
                            label: "List density"
                            SettingSegments {
                                name: "listDensity"
                                availableWidth: densityRow.width
                                options: ["Standard", "Ultra-compact"]
                                value: App.settings.compactList ? "Ultra-compact" : "Standard"
                                describe: v => v + " list density"
                                onChosen: value => App.settings.compactList = value === "Ultra-compact"
                            }
                        }
                        ArticleRow {
                            objectName: "densityPreview"
                            width: parent.width
                            index: 0
                            enabled: false
                            model: ({ feedTitle: "Field Notes", title: "Following the tide",
                                      summary: "On the island, the first boat leaves a little later each morning." })
                        }
                        SettingRow {
                            id: motionRow
                            label: "Reduce motion"
                            hint: "Turn off animations."
                            Toggle { label: motionRow.label; checked: App.settings.reduceMotion; onToggled: c => App.settings.reduceMotion = c }
                        }
                    }
                    Heading { text: "Updates"; topPadding: 12 }
                    Panel {
                        SettingRow {
                            id: autoRow
                            visible: page.updates !== null
                            label: "Automatic updates"
                            hint: "Download updates in the background and install on next launch."
                            Toggle { objectName: "automaticUpdates"; label: "Automatic updates"; checked: App.settings.automaticUpdates; onToggled: function(c) { App.settings.automaticUpdates = c } }
                        }
                        SettingRow {
                            id: updateRow
                            objectName: "updateRow"
                            visible: page.updates !== null
                            readonly property string status: page.updates ? page.updates.status : ""
                            readonly property string offered: page.updates ? "Rill " + page.updates.version : ""
                            readonly property bool busy: status === "checking" || status === "downloading"
                            label: page.updates ? "Rill " + page.updates.installed : ""
                            hint: status === "checking" ? "Checking for a new version…"
                                : status === "current" ? "This is the newest version."
                                : status === "offline" ? "Could not check for a new version. Try again later."
                                : status === "available" ? offered + (page.updates.canInstall ? " is available." : " is available, but Rill can't replace itself here.")
                                : status === "downloading" ? "Downloading " + offered + "…"
                                : status === "ready" ? (page.updates.restarting ? "Rill restarts when the feeds are up to date." : offered + " is ready.")
                                : status === "failed" ? offered + " could not be installed." : ""
                            SettingAction {
                                id: updateAction
                                objectName: "updateAction"
                                readonly property bool install: updateRow.status === "available" && page.updates.canInstall
                                enabled: !updateRow.busy && page.updates !== null && !page.updates.restarting
                                onEnabledChanged: if (enabled && updateRow.activeFocus) forceActiveFocus(Qt.TabFocusReason)
                                glyph: updateRow.status === "ready" ? "Restart to update" : install ? "Install"
                                     : updateRow.status === "available" ? "Open downloads" : "Check for updates"
                                label: glyph
                                onClicked: {
                                    forceActiveFocus()
                                    if (updateRow.status === "ready") page.updates.restart()
                                    else if (install) page.updates.install()
                                    else if (updateRow.status === "available") page.updates.openDownloads()
                                    else page.updates.check()
                                }
                            }
                        }
                        SettingRow {
                            id: whatsNewRow
                            objectName: "whatsNewRow"
                            label: "What's new"
                            hint: "What each version of Rill changed."
                            SettingAction {
                                objectName: "whatsNewAction"
                                glyph: "Show changes"
                                label: glyph
                                onClicked: {
                                    forceActiveFocus()
                                    page.showChanges()
                                }
                            }
                        }
                    }
                }

                Section {
                    id: reading
                    title: "Reading"
                    icon: Icons.reader
                    entries: [[styleRow, "editorial classic"], [fontRow, "family"], [sizeRow, "font text"],
                              [spacingRow, "line height"], [measureRow, "measure characters fluid"],
                              [bionicRow, ""], [resetRow, "defaults"]]
                    Grid {
                        id: typography
                        width: content.width
                        columns: frame.splitPreview ? 2 : 1
                        columnSpacing: 24
                        rowSpacing: 12
                        Column {
                            width: column.width
                            SettingRow {
                                id: styleRow
                                label: "Reading style"
                                hint: "Editorial uses serif type. Classic uses sans serif."
                                SettingSegments {
                                    name: "readingStyle"
                                    availableWidth: styleRow.width
                                    options: ["Editorial", "Classic"]
                                    value: App.settings.readingStyle === "classic" ? "Classic" : "Editorial"
                                    describe: v => v + " reading style"
                                    onChosen: value => App.settings.readingStyle = value.toLowerCase()
                                }
                            }
                            SettingRow {
                                id: fontRow
                                label: "Article font"
                                hint: "Press Enter to apply. Clear and press Enter to restore the style."
                                TextField {
                                    id: fontField
                                    width: Math.min(fontRow.width, Style.fit(200))
                                    radius: Style.desktop.selectionRadius
                                    text: App.settings.readingFont
                                    placeholder: "Font family"
                                    onAccepted: App.settings.readingFont = text
                                }
                            }
                            SettingRow {
                                id: sizeRow
                                label: "Article size"
                                SettingSegments {
                                    id: sizes
                                    name: "articleSize"
                                    availableWidth: sizeRow.width
                                    value: App.settings.readingFontSize
                                    options: []
                                    describe: v => "Article size " + v + " px"
                                    onChosen: value => App.settings.readingFontSize = value
                                }
                            }
                            SettingRow {
                                id: spacingRow
                                label: "Line spacing"
                                SettingSegments {
                                    id: spacings
                                    name: "lineSpacing"
                                    availableWidth: spacingRow.width
                                    options: []
                                    value: App.settings.readingLineHeight
                                    format: v => (v / 100).toFixed(v % 10 ? 2 : 1)
                                    describe: v => "Line spacing " + format(v)
                                    onChosen: value => App.settings.readingLineHeight = value
                                }
                            }
                            SettingRow {
                                id: measureRow
                                label: "Column width"
                                hint: "Choose characters per line, a fixed width or the full pane."
                                SettingSegments {
                                    name: "columnWidth"
                                    availableWidth: measureRow.width
                                    options: [0, 60, 72, 84, -1]
                                    value: App.settings.readingMeasure
                                    format: v => v === 0 ? "680 px" : v === -1 ? "Fluid" : String(v)
                                    describe: v => v > 0 ? v + " characters per line" : v < 0 ? "As wide as the pane" : "The classic 680 px column"
                                    onChosen: value => App.settings.readingMeasure = value
                                }
                            }
                            SettingRow {
                                id: bionicRow
                                label: "Bionic Reading"
                                hint: KeyMap.label("Shift+B") + " toggles this setting."
                                Toggle { label: bionicRow.label; checked: App.settings.bionic; onToggled: c => App.settings.bionic = c }
                            }
                            SettingRow {
                                id: resetRow
                                label: "Reset typography"
                                SettingAction {
                                    objectName: "resetTypography"
                                    glyph: "Reset"; label: "Reset article typography"
                                    enabled: !App.settings.readingTypographyIsDefault
                                    onClicked: {
                                        if (!enabled) return
                                        if (activeFocus) page.focusStep(-1)      // before this button disables itself
                                        App.settings.resetReadingTypography()
                                        fontField.text = App.settings.readingFont
                                    }
                                }
                            }
                        }
                        ReadingPreview {
                            width: frame.splitPreview ? typography.width - column.width - typography.columnSpacing : column.width
                        }
                    }
                }

                Section {
                    id: images
                    title: "Images & storage"
                    icon: Icons.folder
                    entries: [[remoteRow, "privacy external content youtube video player"], [offlineRow, "read later"], [offlineLimitRow, "cache limit"]]
                             .concat(Style.desktop.macOS ? [[thumbnailRow, "previews"]] : [])
                             .concat(cacheRow.cache ? [[cacheRow, "clear stored images"]] : [])
                    Heading { text: "External content" }
                    Panel {
                        SettingRow {
                            id: remoteRow
                            label: "Load remote images"
                            hint: "Applies to Feed and Reader. When off, remote audio, video, embedded players and other external resources stay blocked, even after Load images once. Only an article that links to a YouTube video can load its player once. The original website is separate and always connects to the site."
                            Toggle { label: "Load remote images"; objectName: "remoteImages"; checked: App.settings.remoteImages; onToggled: function(c) { App.settings.remoteImages = c } }
                        }
                        SettingRow {
                            visible: Style.desktop.macOS
                            id: thumbnailRow
                            label: "Story thumbnails"
                            hint: "Fetch previews from publishers while browsing the standard list. Requires Load remote images."
                            Toggle {
                                label: "Story thumbnails"
                                enabled: App.settings.remoteImages
                                checked: App.settings.storyThumbnails
                                onToggled: function(c) { App.settings.storyThumbnails = c }
                            }
                        }
                    }
                    Heading { text: "Offline reading"; topPadding: 12 }
                    Panel {
                        SettingRow {
                            id: offlineRow
                            label: "Keep saved images offline"
                            hint: "Read Later pages keep copies of their images, so they show without a connection. Rill downloads them when you save or open a page, "
                                  + "and when you turn this on." + (App.settings.remoteImages ? "" : " Needs Load remote images: nothing is downloaded or shown while it is off.")
                            Toggle { label: "Keep saved images offline"; objectName: "offlineImages"; checked: App.settings.offlineImages; onToggled: function(c) { App.settings.offlineImages = c } }
                        }
                        SettingRow {
                            id: offlineLimitRow
                            label: "Offline image storage"
                            hint: "When storage fills up, Rill removes the least recently viewed images first."
                            SettingSegments {
                                name: "offlineLimit"
                                availableWidth: offlineLimitRow.width
                                value: App.settings.offlineImageLimitMB
                                options: [100, 250, 500, 1000]
                                format: v => v === 1000 ? "1 GB" : v + " MB"
                                describe: v => "Store up to " + format(v) + " of images"
                                onChosen: value => App.settings.offlineImageLimitMB = value
                            }
                        }
                        SettingRow {
                            id: cacheRow
                            readonly property var cache: App.offlineImages
                            visible: !!cache
                            labelName: "offlineImageUsage"
                            label: !cache || cache.imageCount === 0 ? "No images stored"
                                 : (cache.imageCount === 1 ? "1 image" : cache.imageCount + " images") + ", " + page.megabytes(cache.sizeBytes)
                                   + " of " + (App.settings.offlineImageLimitMB >= 1000 ? "1 GB" : App.settings.offlineImageLimitMB + " MB")
                            hint: "Clearing images keeps your saved pages and text."
                            SettingAction {
                                objectName: "clearOfflineImages"
                                glyph: "Clear"; label: "Delete the stored images"
                                enabled: !!App.offlineImages && App.offlineImages.imageCount > 0
                                onClicked: {
                                    if (!enabled) return
                                    if (activeFocus) page.focusStep(-1)      // before this button disables itself
                                    App.offlineImages.clear()
                                }
                            }
                        }
                    }
                }

                Section {
                    id: hidden
                    title: "Rules"
                    icon: Icons.eyeSlash
                    aliases: "filters"
                    entries: [[showRow, ""]].concat(App.notifications ? [[notifyRow, "notify announce desktop pause allow permission macos"]] : [])
                             .concat([[addRuleRow, "hide phrase regex mark read star author folder"]])
                    Panel {
                        SettingRow {
                            id: showRow
                            label: "Show hidden articles"
                            hint: (page.hiddenCount === 1 ? "1 article is hidden now" : page.hiddenCount + " articles are hidden now")
                                  + ". Hiding does not mark them as read. "
                                  + (App.settings.showHidden ? "While shown, they count like other articles." : "They are left out of counts and Mark all read.")
                            Toggle { label: "Show hidden articles"; objectName: "showHidden"; checked: App.settings.showHidden; onToggled: function(c) { App.settings.showHidden = c } }
                        }
                        SettingRow {
                            id: notifyRow
                            visible: App.notifications !== ""
                            label: "Show notifications"
                            hint: App.notifications === "unavailable" ? "Notifications are unavailable: no notification service is running on this desktop. Rules still do everything else."
                                  : App.notifications === "refused" ? "macOS blocks Rill's notifications. Turn on Allow notifications for Rill in System Settings → Notifications. Rules still do everything else."
                                  : !App.settings.notifications ? "Paused. Rules still do everything else."
                                  : App.notifications === "unasked" ? "macOS has to allow them first. Choose Allow, or save a rule with Notify."
                                  : "Rules with Notify announce new articles while Rill is open and its window is not active."
                            SettingAction {
                                objectName: "allowNotifications"
                                visible: App.notifications === "unasked" || App.notifications === "refused"
                                glyph: App.notifications === "refused" ? "System Settings" : "Allow"
                                label: App.notifications === "refused" ? "Open System Settings" : "Allow notifications"
                                onClicked: App.allowNotifications()
                            }
                            Toggle { label: "Show notifications"; objectName: "showNotifications"; checked: App.settings.notifications; onToggled: function(c) { App.settings.notifications = c } }
                        }
                        Repeater {
                            model: App.hideRules
                            SettingRow {
                                id: ruleRow
                                required property int index
                                required property var modelData
                                labelName: "hideRule"
                                label: modelData.pattern || "Every new article"
                                hint: page.ruleSummary(modelData)
                                Component.onCompleted: {
                                    if (index !== page.focusRule) return
                                    page.focusRule = -1
                                    // Keep focus inside Settings without taking it from the editor.
                                    const target = page.focusPart === "edit" ? edit : enabledToggle
                                    target.focus = true
                                }
                                Toggle {
                                    id: enabledToggle
                                    label: "Enable rule " + ruleRow.label
                                    objectName: "hideRuleEnabled"
                                    checked: ruleRow.modelData.enabled
                                    onToggled: function(c) {
                                        page.focusRule = ruleRow.index; page.focusPart = "toggle"
                                        const error = App.setHideRuleEnabled(ruleRow.modelData.id, c)
                                        if (error) { page.focusRule = -1; App.toast(error) }
                                    }
                                }
                                ToolButton {
                                    id: edit
                                    iconSource: Icons.pencil; label: "Edit rule…"
                                    onClicked: { forceActiveFocus(); page.focusRule = ruleRow.index; page.focusPart = "edit"; page.editHideRule(ruleRow.modelData) }
                                }
                                ToolButton {
                                    iconSource: Icons.trash; label: "Remove rule"
                                    onClicked: {
                                        addRule.forceActiveFocus(Qt.TabFocusReason)
                                        if (!App.removeHideRule(ruleRow.modelData.id)) App.toast("Could not remove the rule. Try again.")
                                    }
                                }
                            }
                        }
                        SettingRow { id: addRuleRow; label: "Add a rule"; hint: "Hide articles that match a word, phrase or regular expression, or act on new ones: mark them as read, star them or save them to Read Later."
                            SettingAction { id: addRule; glyph: "Add rule"; label: "Add rule…"; onClicked: { forceActiveFocus(); page.focusRule = -1; page.editHideRule(null) } } }
                    }
                }

                Section {
                    id: accountsSection
                    title: "Accounts"
                    icon: Icons.users
                    aliases: "local sign in mark read scroll"
                    entries: [[connectRow, "add account FreshRSS Miniflux"]]
                    objectName: "accountsSection"
                    Heading { text: "Local sources" }
                    Panel {
                        Repeater { model: App.accounts.localSources; AccountRow {} }
                    }
                    Heading { text: "Feed servers"; topPadding: 12 }
                    Panel {
                        Repeater { id: servers; model: App.accounts.connectedServers; AccountRow { remote: true } }
                        SettingRow {
                            id: connectRow
                            label: "Connect a server"
                            hint: "FreshRSS or Miniflux. Local subscriptions need no account."
                            SettingAction {
                                id: connectButton
                                glyph: App.accounts.connectedServers.length ? "Add another account" : "Connect"
                                label: "Add account…"
                                onClicked: { forceActiveFocus(); page.connectRequested() }
                            }
                        }
                    }
                }

                Section {
                    id: syncSection
                    title: "Read Later sync"
                    icon: Icons.bookmark
                    aliases: "WebDAV recovered notes"
                    ReadLaterSyncSettings {
                        id: syncSettings
                        objectName: "syncSettings"
                        shown: page.open && syncSection.visible && !(page.narrow && page.browsing)
                        view: content
                        onSetUpRequested: page.syncSetUpRequested()
                        onSignInRequested: page.syncSignInRequested()
                        onDisconnectRequested: page.syncDisconnectRequested()
                        onDismissRequested: note => page.dismissNoteRequested(note)
                        onFocusMoved: Qt.callLater(page.revealFocus)
                    }
                }

                Section {
                    id: files
                    title: "Import & export"
                    icon: Icons.external
                    entries: [[importRow, "subscriptions"], [exportSubscriptions, "subscriptions"], [savedRow, "JSON"]]
                    Heading { text: "Subscriptions" }
                    Panel {
                        SettingRow { id: importRow; label: "Import OPML"; hint: "Review subscriptions before adding them to Local, FreshRSS or Miniflux."
                            SettingAction { glyph: "Choose file"; label: glyph; Accessible.name: "Choose OPML file to import"; onClicked: { forceActiveFocus(); page.chooseImport() } } }
                        // One row per account: an export holds only that account's subscriptions.
                        Column {
                            id: exportSubscriptions
                            readonly property string label: "Export OPML"
                            width: parent.width
                            Repeater {
                                model: page.exportChoices
                                SettingRow {
                                    id: exportRow
                                    required property var modelData
                                    labelName: "exportOpml"
                                    label: "Export OPML"
                                    hint: modelData.name + " subscriptions"
                                    SettingAction {
                                        glyph: "Choose file"
                                        label: glyph
                                        Accessible.name: "Export " + exportRow.modelData.name + " subscriptions as OPML"
                                        onClicked: { forceActiveFocus(); exportDialog.accountId = exportRow.modelData.id; exportDialog.open() }
                                    }
                                }
                            }
                        }
                    }
                    Heading { text: "Read Later"; topPadding: 12 }
                    Panel {
                        SettingRow { id: savedRow; label: "Export Read Later"; hint: "Save links, tags, highlights, notes and recovered notes as JSON. Page text is excluded."
                            SettingAction { objectName: "exportReadLater"; glyph: "Choose file"; label: glyph; Accessible.name: "Export Read Later as JSON"; onClicked: { forceActiveFocus(); exportReadLater.open() } } }
                    }
                }

                Section {
                    id: shortcuts
                    title: "Shortcuts"
                    icon: Icons.list
                    aliases: "keyboard keys help"
                    ShortcutsDialog.Groups { width: parent.width; surface: Theme.background }
                }
            }
        }
        TextField {
            id: search
            objectName: "settingsSearch"
            visible: menu.visible
            x: menu.x; y: frame.header
            width: menu.width
            radius: Style.desktop.selectionRadius
            placeholder: "Search settings"
            leading: 30
            trailing: 32
            Icon { x: 8; anchors.verticalCenter: parent.verticalCenter; source: Icons.search; color: Theme.lightForeground }
            Text {
                visible: search.text === "" && !search.inputFocused
                anchors { right: parent.right; rightMargin: 10; verticalCenter: parent.verticalCenter }
                text: "/"; font: Style.desktop.label.font; color: Theme.lightForeground
            }
            ToolButton {
                visible: search.text !== ""
                anchors { right: parent.right; verticalCenter: parent.verticalCenter }
                iconSource: Icons.close
                label: "Clear search"
                cornerRadius: search.radius
                onClicked: { search.text = ""; search.focusInput() }
            }
            onTextChanged: if (menu) Style.scrollToY(menu, 0)
            onAccepted: if (results.count) results.itemAt(0).clicked()
            Keys.onDownPressed: if (results.count) results.itemAt(0).forceActiveFocus(Qt.TabFocusReason)
        }
        Flickable {
            id: menu
            visible: !page.narrow || page.browsing
            x: page.narrow ? frame.inset : 12
            y: search.y + search.height + 14
            width: (page.narrow ? frame.width : frame.sidebarWidth) - 2 * x
            height: parent.height - y - 14
            contentHeight: sectionsBar.height
            boundsBehavior: Flickable.StopAtBounds
            clip: true
            onHeightChanged: Qt.callLater(page.revealFocus)
            onContentHeightChanged: Qt.callLater(page.revealFocus)
            Column {
                id: sectionsBar
                width: menu.width
                spacing: 3
                Repeater {
                    id: navigation
                    model: page.sections
                    NavItem {
                        required property int index
                        required property var modelData
                        visible: !page.searching
                        glyph: modelData.title
                        iconSource: modelData.icon
                        objectName: "settings" + glyph
                        active: index === page.currentSection
                        Accessible.selected: active
                        onClicked: page.jumpTo(modelData)
                    }
                }
                Repeater {
                    id: results
                    model: page.matches
                    NavItem {
                        required property var modelData
                        required property int index
                        glyph: modelData.row ? modelData.row.label : modelData.section.title
                        iconSource: modelData.section.icon
                        label: modelData.row ? modelData.section.title + " · " + glyph : glyph
                        active: search.inputFocused && index === 0
                        onClicked: page.jumpTo(modelData.section, null, modelData.row)
                        Keys.onUpPressed: page.stepResult(index - 1)
                        Keys.onDownPressed: page.stepResult(index + 1)
                    }
                }
                Text {
                    visible: page.searching && !results.count
                    text: "No settings found"
                    width: parent.width
                    wrapMode: Text.Wrap
                    horizontalAlignment: Text.AlignHCenter
                    color: Theme.foreground
                    font: Style.desktop.label.font
                }
            }
        }
        ToolButton {
            id: closeButton
            anchors { right: parent.right; rightMargin: 14 }
            y: (frame.header - height) / 2
            width: 34; height: 34
            iconSource: Icons.close
            cornerRadius: Style.desktop.selectionRadius
            label: "Close (Esc)"
            onClicked: page.close()
        }
    }
    FileDialog { id: importDialog; objectName: "importPicker"; title: "Import OPML"; nameFilters: ["OPML files (*.opml *.xml)", "All files (*)"]
                 onRejected: page.fileCancelled()
                 onAccepted: page.importRequested(App.localFilePath(selectedFile)) }
    FileDialog { id: exportDialog; title: "Export OPML"; fileMode: FileDialog.SaveFile; defaultSuffix: "opml"; nameFilters: ["OPML files (*.opml)"]
                 property var accountId: null
                 onRejected: page.fileCancelled()
                 onAccepted: App.toast(App.exportOpml(App.localFilePath(selectedFile), accountId)) }
    FileDialog { id: exportReadLater; title: "Export Read Later"; fileMode: FileDialog.SaveFile; defaultSuffix: "json"; nameFilters: ["JSON files (*.json)"]
                 onRejected: page.fileCancelled()
                 onAccepted: App.toast(App.readLater.exportTo(App.localFilePath(selectedFile))) }
}
