pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Dialogs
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
        fontField.text = App.settings.readingFont
        hiddenCount = App.hideRuleSummary().hidden
        refreshExports()
        currentSection = 0
        browsing = narrow
        open = true
        Style.scrollToY(menu, 0)
        Style.scrollToY(content, 0)
        if (narrow) navigation.itemAt(0).forceActiveFocus(Qt.TabFocusReason)
        else content.forceActiveFocus()
    }
    function showAccounts() {
        show()
        jumpTo(accountsSection, connectButton)
    }
    function showSync(notes = false) {
        if (!open) show()
        jumpTo(syncSection, (notes ? syncSettings.firstNoteControl() : null) ?? syncSettings.firstControl)
    }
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
            text: "mark read on scroll"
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

    component Choice: ToolButton {
        width: Math.max(Style.fit(36), Math.ceil(implicitWidth) + 16)
        height: Math.max(28, Math.ceil(implicitHeight) + 8)
        textColor: active ? Style.activeButtonText(Theme.background) : Style.readable(Theme.foreground, Theme.background)
        Accessible.role: Accessible.RadioButton
        Accessible.checked: active
        Accessible.onToggleAction: Accessible.pressAction()
    }
    component ChoiceFlow: Flow {
        required property real availableWidth
        spacing: 4
        // Fit beside the row label when possible, and wrap at the row edge otherwise.
        width: {
            let total = 0
            for (const child of children)
                if (child.width > 0) total += (total ? spacing : 0) + child.width
            return Math.min(availableWidth, total)
        }
    }
    component Section: Column {
        required property string title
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
        bottomPadding: 8
    }
    readonly property var sections: [general, reading, images, hidden, accountsSection, syncSection, files, shortcuts]
    property int currentSection: 0
    readonly property bool narrow: width < Math.max(760, Style.fit(600))
    property bool browsing: false

    function browse() {
        browsing = true
        navigation.itemAt(currentSection).forceActiveFocus(Qt.TabFocusReason)
        revealFocus()
    }
    onNarrowChanged: {
        if (!open) return
        if (narrow) browsing = sectionsBar.children.some(button => button.focus)
        else if (backButton.focus) navigation.itemAt(currentSection).focus = true
        Qt.callLater(revealFocus)
    }
    function jumpTo(section, target) {
        currentSection = sections.indexOf(section)
        browsing = false
        column.forceLayout()
        Style.scrollToY(content, 0)
        content.forceActiveFocus()
        const next = target || Style.tabTarget(section, 1)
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
    onActiveFocusChanged: if (activeFocus) Qt.callLater(revealFocus)
    Keys.onPressed: e => e.accepted = Style.pageKey(content.visible ? content : menu, e)
    Keys.onTabPressed: e => e.accepted = focusStep(e.modifiers & Qt.ShiftModifier ? -1 : 1)
    Keys.onBacktabPressed: e => e.accepted = focusStep(-1)
    Keys.onEscapePressed: e => { if (!e.isAutoRepeat) page.close() }

    // A rule change rebuilds the rule rows. Keep keyboard focus on the same control.
    property int focusRule: -1
    property string focusPart: ""
    property int hiddenCount: 0
    Connections {
        target: App
        function onHideRulesChanged() { page.hiddenCount = App.hideRuleSummary().hidden }
        // Stars and refreshes change what rules hide too.
        function onArticleDetailsChanged() { if (page.open) page.hiddenCount = App.hideRuleSummary().hidden }
    }

    // Opaque to input: nothing in the header or margins may reach the panes behind.
    MouseArea { anchors.fill: parent; acceptedButtons: Qt.AllButtons; hoverEnabled: true; onWheel: w => w.accepted = true }
    Rectangle { anchors.fill: parent; color: Theme.background }
    Item {
        id: frame
        anchors.horizontalCenter: parent.horizontalCenter
        y: page.narrow ? 16 : 24
        height: parent.height - 2 * y
        readonly property real sidebarWidth: Math.max(200, Style.fit(164))
        width: Math.min(parent.width - 2 * y, sidebarWidth + 32 + 992)
        Dialog.Action {
            id: backButton
            objectName: "settingsBack"
            visible: page.narrow && content.visible
            glyph: "Back"
            label: "Back to categories"
            onClicked: page.browse()
        }
        Text {
            id: title
            x: backButton.visible ? backButton.width + 16 : 0
            text: "Settings"
            color: Theme.brightForeground
            font.family: Style.desktop.uiFamily
            font.pixelSize: Style.px(18)
            font.bold: true
        }
        Flickable {
            id: content
            objectName: "settingsContent"
            visible: !page.narrow || !page.browsing
            anchors { left: parent.left; leftMargin: page.narrow ? 0 : frame.sidebarWidth + 32
                      right: parent.right; top: menu.top; bottom: parent.bottom }
            onHeightChanged: Qt.callLater(page.revealFocus)
            onContentHeightChanged: Qt.callLater(page.revealFocus)
            contentHeight: column.height
            boundsBehavior: Flickable.StopAtBounds
            clip: true
            focus: true
            Column {
                id: column
                width: reading.visible && content.width >= 632 + Style.fit(320) ? 600 : content.width
                spacing: 24

                Section {
                    id: general
                    title: "General"
                    Heading { text: general.title }
                    SettingRow { label: "Refresh every"; hint: "0 = manual only (R)"
                        Row { spacing: 4
                            Repeater { model: [0, 5, 15, 30, 60]
                                Choice { required property int modelData; glyph: modelData === 0 ? "off" : modelData + "m"; label: "Refresh " + (modelData === 0 ? "manually" : "every " + modelData + " minutes"); active: App.settings.refreshIntervalMinutes === modelData; onClicked: App.settings.refreshIntervalMinutes = modelData } } } }
                    SettingRow { label: "Keep read articles for"; hint: "days; starred articles are always kept"
                        Row { spacing: 4
                            Repeater { model: [7, 30, 90, 365]
                                Choice { required property int modelData; glyph: modelData + "d"; label: "Keep read articles for " + modelData + " days"; active: App.settings.retentionDays === modelData; onClicked: App.settings.retentionDays = modelData } } } }
                    SettingRow {
                        id: densityRow
                        label: "List density"
                        hint: "Ultra-compact keeps headlines to one line and hides summaries."
                        ChoiceFlow {
                            availableWidth: densityRow.width
                            Repeater {
                                model: ["Standard", "Ultra-compact"]
                                Choice {
                                    required property int index
                                    required property string modelData
                                    objectName: "listDensity"
                                    glyph: modelData
                                    label: modelData + " list density"
                                    active: App.settings.compactList === (index === 1)
                                    onClicked: App.settings.compactList = index === 1
                                }
                            }
                        }
                    }
                    SettingRow { label: "Reduce motion"; hint: "sets every animation to 0 ms"
                        Toggle { label: "Reduce motion"; checked: App.settings.reduceMotion; onToggled: function(c) { App.settings.reduceMotion = c } } }
                    SettingRow {
                        visible: page.updates !== null
                        label: "Automatic updates"
                        hint: "downloads new versions in the background; the next start opens them"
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
                        Dialog.Action {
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
                }

                Section {
                    id: reading
                    title: "Reading"
                    Heading { text: reading.title }
                    Grid {
                        id: typography
                        width: content.width
                        columns: width >= column.width + columnSpacing + Style.fit(320) ? 2 : 1
                        columnSpacing: 32
                        rowSpacing: 12
                        Column {
                            width: column.width
                            SettingRow {
                                id: styleRow
                                label: "Reading style"
                                hint: "Editorial uses the system serif. Classic uses the system sans-serif."
                                ChoiceFlow {
                                    availableWidth: styleRow.width
                                    Repeater {
                                        model: ["Editorial", "Classic"]
                                        Choice {
                                            required property string modelData
                                            objectName: "readingStyle"
                                            glyph: modelData
                                            label: modelData + " reading style"
                                            active: App.settings.readingStyle === modelData.toLowerCase()
                                            onClicked: App.settings.readingStyle = modelData.toLowerCase()
                                        }
                                    }
                                }
                            }
                            SettingRow { label: "Article font"; hint: "A custom family overrides the reading style. Clear it and press Enter to use the style."
                                TextField { id: fontField; width: 220; text: App.settings.readingFont; placeholder: "Font family"; onAccepted: App.settings.readingFont = text } }
                            SettingRow { label: "Article size"
                                Row { spacing: 4
                                    Repeater { model: [15, 17, 19, 21]
                                        Choice { required property int modelData; glyph: modelData + ""; label: "Article size " + modelData + " px"; active: App.settings.readingFontSize === modelData; onClicked: App.settings.readingFontSize = modelData } } } }
                            SettingRow { label: "Line spacing"
                                Row { spacing: 4
                                    Repeater { model: [140, 160, 180]
                                        Choice { required property int modelData; objectName: "lineSpacing"; glyph: (modelData / 100).toFixed(1); label: "Line spacing " + glyph
                                                     active: App.settings.readingLineHeight === modelData; onClicked: App.settings.readingLineHeight = modelData } } } }
                            SettingRow { id: measureRow; label: "Column width"; hint: "characters per line; 680 px is the classic column, Fluid fills the pane"
                                // Wraps under the label in a narrow window or with large text.
                                ChoiceFlow {
                                    availableWidth: measureRow.width
                                    readonly property var choices: [{ value: 0, glyph: "680 px" }, { value: 60, glyph: "60" }, { value: 72, glyph: "72" }, { value: 84, glyph: "84" }, { value: -1, glyph: "Fluid" }]
                                    Repeater { model: parent.choices
                                        Choice { required property var modelData; objectName: "columnWidth"; glyph: modelData.glyph
                                                     label: modelData.value > 0 ? modelData.value + " characters per line" : modelData.value < 0 ? "As wide as the pane" : "The classic 680 px column"
                                                     active: App.settings.readingMeasure === modelData.value; onClicked: App.settings.readingMeasure = modelData.value } } } }
                            SettingRow { label: "Reset typography"; hint: "reading style, font, size, line spacing and column width"
                                Dialog.Action {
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
                        Rectangle {
                            id: sample
                            width: typography.columns === 2 ? Math.min(720, typography.width - column.width - typography.columnSpacing) : column.width
                            height: sampleContents.height + 32
                            color: Theme.darkBackground
                            border.color: Style.divider
                            Column {
                                id: sampleContents
                                x: 16
                                y: 16
                                width: parent.width - 32
                                spacing: 10
                                Text { text: "Reading preview"; color: Theme.brightForeground; font: Style.desktop.title.font }
                                Text {
                                    id: preview
                                    objectName: "typographyPreview"
                                    anchors.horizontalCenter: parent.horizontalCenter
                                    readonly property int measure: App.settings.readingMeasure
                                    width: Math.min(parent.width, measure === 0 ? 680 : measure < 0 ? parent.width : Math.ceil(measure * zero.advanceWidth))
                                    text: "Rill keeps your place in the article while the type changes. This sample uses the article font, size and line spacing, and wraps at the column width as far as this page allows."
                                    textFormat: Text.PlainText
                                    wrapMode: Text.Wrap
                                    color: Style.readable(Theme.foreground, sample.color)
                                    font.family: Style.desktop.readingFamily
                                    font.pixelSize: App.settings.readingFontSize
                                    lineHeightMode: Text.FixedHeight
                                    lineHeight: App.settings.readingFontSize * App.settings.readingLineHeight / 100
                                    TextMetrics { id: zero; font: preview.font; text: "0" }
                                }
                                // Wider columns do not fit this page, so their width is spelled out.
                                Text {
                                    id: columnCaption
                                    objectName: "typographyColumn"
                                    width: parent.width
                                    horizontalAlignment: Text.AlignHCenter
                                    text: preview.measure === 0 ? "Column: 680 px"
                                        : preview.measure < 0 ? "Column: as wide as the article pane"
                                        : "Column: " + preview.measure + " characters, about " + Math.round(preview.measure * zero.advanceWidth) + " px"
                                    textFormat: Text.PlainText
                                    wrapMode: Text.Wrap
                                    color: Style.readable(Theme.darkForeground, sample.color)
                                    font: Style.desktop.metadata.font
                                }
                            }
                        }
                    }
                    SettingRow { label: "Bionic Reading"; hint: KeyMap.label("Shift+B") + " toggles this setting"
                        Toggle { label: "Bionic Reading"; checked: App.settings.bionic; onToggled: function(c) { App.settings.bionic = c } } }
                }

                Section {
                    id: images
                    title: "Images & storage"
                    Heading { text: images.title }
                    SettingRow {
                        label: "Load remote images"
                        hint: "Applies to Feed and Reader. When off, remote audio, video, embedded players and other external resources stay blocked, even after Load images once. Only an article that links to a YouTube video can load its player once. The original website is separate and always connects to the site."
                        Toggle { label: "Load remote images"; objectName: "remoteImages"; checked: App.settings.remoteImages; onToggled: function(c) { App.settings.remoteImages = c } }
                    }
                    SettingRow {
                        visible: Style.desktop.macOS
                        label: "Story thumbnails"
                        hint: "Fetch previews from publishers while browsing the standard list. Requires Load remote images."
                        Toggle {
                            label: "Story thumbnails"
                            enabled: App.settings.remoteImages
                            checked: App.settings.storyThumbnails
                            onToggled: function(c) { App.settings.storyThumbnails = c }
                        }
                    }
                    SettingRow {
                        label: "Keep saved images offline"
                        hint: "Read Later pages keep copies of their images, so they show without a connection. Rill downloads them when you save or open a page, "
                              + "and when you turn this on." + (App.settings.remoteImages ? "" : " Needs Load remote images: nothing is downloaded or shown while it is off.")
                        Toggle { label: "Keep saved images offline"; objectName: "offlineImages"; checked: App.settings.offlineImages; onToggled: function(c) { App.settings.offlineImages = c } }
                    }
                    SettingRow { id: offlineLimitRow; label: "Offline image storage"; hint: "the least recently viewed images go first when it is full"
                        ChoiceFlow {
                            availableWidth: offlineLimitRow.width
                            readonly property var choices: [{ value: 100, glyph: "100 MB" }, { value: 250, glyph: "250 MB" }, { value: 500, glyph: "500 MB" }, { value: 1000, glyph: "1 GB" }]
                            Repeater { model: parent.choices
                                Choice { required property var modelData; objectName: "offlineLimit"; glyph: modelData.glyph
                                             label: "Store up to " + modelData.glyph + " of images"
                                             active: App.settings.offlineImageLimitMB === modelData.value; onClicked: App.settings.offlineImageLimitMB = modelData.value } } } }
                    SettingRow {
                        readonly property var cache: App.offlineImages
                        visible: !!cache
                        labelName: "offlineImageUsage"
                        label: !cache || cache.imageCount === 0 ? "No images stored"
                             : (cache.imageCount === 1 ? "1 image" : cache.imageCount + " images") + ", " + page.megabytes(cache.sizeBytes)
                               + " of " + (App.settings.offlineImageLimitMB >= 1000 ? "1 GB" : App.settings.offlineImageLimitMB + " MB")
                        hint: "Clearing keeps the pages and their text"
                        Dialog.Action {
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

                Section {
                    id: hidden
                    title: "Filters"
                    Heading { text: hidden.title }
                    SettingRow {
                        label: "Show hidden articles"
                        hint: (page.hiddenCount === 1 ? "1 article is hidden now" : page.hiddenCount + " articles are hidden now")
                              + ". Hidden articles stay unread and are left out of counts and Mark all read."
                        Toggle { label: "Show hidden articles"; objectName: "showHidden"; checked: App.settings.showHidden; onToggled: function(c) { App.settings.showHidden = c } }
                    }
                    Repeater {
                        model: App.hideRules
                        SettingRow {
                            id: ruleRow
                            required property int index
                            required property var modelData
                            labelName: "hideRule"
                            label: modelData.pattern
                            hint: (modelData.regex ? "Regular expression" : "Words") + " in "
                                  + (modelData.title && modelData.summary ? "titles and summaries" : modelData.title ? "titles" : "summaries")
                                  + (modelData.enabled ? "" : " · off")
                            Component.onCompleted: {
                                if (index !== page.focusRule) return
                                page.focusRule = -1
                                // Keep focus inside Settings without taking it from the editor.
                                const target = page.focusPart === "edit" ? edit : enabledToggle
                                target.focus = true
                            }
                            Toggle {
                                id: enabledToggle
                                label: "Enable rule " + ruleRow.modelData.pattern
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
                    SettingRow { label: "Hide articles"; hint: "by a word, phrase or regular expression in the title or summary"
                        Dialog.Action { id: addRule; glyph: "Add rule"; label: "Add rule…"; onClicked: { forceActiveFocus(); page.focusRule = -1; page.editHideRule(null) } } }
                }

                Section {
                    id: accountsSection
                    title: "Accounts"
                    objectName: "accountsSection"
                    Heading { text: "Local sources" }
                    Repeater { model: App.accounts.localSources; AccountRow {} }
                    Heading { text: "Connected servers"; visible: servers.count > 0; topPadding: 12 }
                    Repeater { id: servers; model: App.accounts.connectedServers; AccountRow { remote: true } }
                    SettingRow {
                        label: "Connect a server"
                        hint: "FreshRSS or Miniflux. Local subscriptions need no account."
                        Dialog.Action {
                            id: connectButton
                            glyph: App.accounts.connectedServers.length ? "Add another account" : "Connect"
                            label: "Add account…"
                            onClicked: { forceActiveFocus(); page.connectRequested() }
                        }
                    }
                }

                Section {
                    id: syncSection
                    title: "Read Later sync"
                    Heading { text: syncSection.title }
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
                    Heading { text: files.title }
                    SettingRow { label: "Import OPML"; hint: "shows what will be added to Local or a FreshRSS or Miniflux account before anything is written"
                        Dialog.Action { glyph: "Choose file"; label: glyph; Accessible.name: "Choose OPML file to import"; onClicked: { forceActiveFocus(); page.chooseImport() } } }
                    // One row per account: an export holds only that account's subscriptions.
                    Repeater {
                        model: page.exportChoices
                        SettingRow {
                            id: exportRow
                            required property var modelData
                            labelName: "exportOpml"
                            label: "Export OPML"
                            hint: modelData.name + " subscriptions"
                            Dialog.Action {
                                glyph: "Choose file"
                                label: glyph
                                Accessible.name: "Export " + exportRow.modelData.name + " subscriptions as OPML"
                                onClicked: { forceActiveFocus(); exportDialog.accountId = exportRow.modelData.id; exportDialog.open() }
                            }
                        }
                    }
                    SettingRow { label: "Export Read Later"; hint: "saved links with their tags, highlights and notes, and recovered notes, as JSON; page texts are not included"
                        Dialog.Action { objectName: "exportReadLater"; glyph: "Choose file"; label: glyph; Accessible.name: "Export Read Later as JSON"; onClicked: { forceActiveFocus(); exportReadLater.open() } } }
                }

                Section {
                    id: shortcuts
                    title: "Shortcuts"
                    Heading { text: "Keyboard shortcuts" }
                    ShortcutsDialog.Groups { width: parent.width; surface: Theme.background }
                }
            }
        }
        Flickable {
            id: menu
            visible: !page.narrow || page.browsing
            y: Math.max(title.height, closeButton.height) + 16
            width: page.narrow ? parent.width : frame.sidebarWidth
            height: parent.height - y
            contentHeight: sectionsBar.height
            boundsBehavior: Flickable.StopAtBounds
            clip: true
            onHeightChanged: Qt.callLater(page.revealFocus)
            onContentHeightChanged: Qt.callLater(page.revealFocus)
            Column {
                id: sectionsBar
                width: menu.width
                spacing: 4
                Repeater {
                    id: navigation
                    model: page.sections
                    ToolButton {
                        required property int index
                        required property var modelData
                        glyph: modelData.title
                        objectName: "settings" + glyph
                        font: Style.desktop.label.font
                        width: sectionsBar.width
                        wrapText: true
                        height: Math.max(36, Math.ceil(implicitHeight) + 16)
                        active: index === page.currentSection
                        textColor: active ? Style.activeButtonText(Theme.background) : Style.readable(Theme.foreground, Theme.background)
                        Accessible.selected: active
                        onClicked: page.jumpTo(modelData)
                    }
                }
            }
        }
        Dialog.Action {
            id: closeButton
            anchors.right: parent.right
            glyph: "Close"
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
