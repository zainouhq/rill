import QtQuick
import QtQuick.Dialogs
import Rill

FocusScope {
    id: page
    property bool open: false
    signal addFreshRss()
    signal addMiniflux()
    signal relogin(var accountId)
    signal removeAccount(var accountId)
    signal editHideRule(var rule)          // null adds a rule
    signal importRequested(string path)    // the OPML file to preview before importing
    signal closed()
    anchors.fill: parent
    visible: open || opacity > 0
    opacity: open ? 1 : 0
    z: 55
    Behavior on opacity { NumberAnimation { duration: Style.d(Style.fade) } }
    // forceActiveFocus() on the page later (e.g. after a dialog opened from here closes) returns to the last focused control.
    function show() { fontField.text = App.settings.readingFont; hiddenCount = App.hideRuleSummary().hidden; refreshExports(); open = true; content.forceActiveFocus() }
    property var exportChoices: []
    // Unread counts change the accounts model all the time. Rebuild the export rows, and lose
    // keyboard focus on them, only when an account is added, removed or renamed.
    function refreshExports() {
        const next = App.exportAccounts()
        if (JSON.stringify(next) !== JSON.stringify(exportChoices)) exportChoices = next
    }
    Connections {
        target: App.accounts
        function onRowsInserted() { page.refreshExports() }
        function onRowsRemoved() { page.refreshExports() }
        function onModelReset() { page.refreshExports() }
        function onDataChanged() { page.refreshExports() }
    }
    function close() { if (!open) return; open = false; closed() }
    // Text buttons in a row of choices: at least as wide as the number buttons.
    FontMetrics { id: buttonFont; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(13) }
    function choiceWidth(glyph) { return Math.max(Style.fit(36), Math.ceil(buttonFont.advanceWidth(glyph)) + 16) }
    function megabytes(bytes) { return bytes > 0 && bytes < 100 * 1024 ? "under 0.1 MB" : (bytes / (1024 * 1024)).toFixed(1) + " MB" }

    // Tab order: every visible, enabled tab stop on the page, wrapping, so focus never reaches the panes behind.
    function focusStep(step) {
        const stops = []
        ;(function walk(it) { for (let i = 0; i < it.children.length; ++i) { const c = it.children[i]; if (!c.visible || !c.enabled) continue; if (c.activeFocusOnTab) stops.push(c); walk(c) } })(page)
        if (stops.length === 0) return true
        const i = stops.findIndex(s => s.activeFocus)
        const next = stops[i < 0 ? (step > 0 ? 0 : stops.length - 1) : (i + step + stops.length) % stops.length]
        next.forceActiveFocus(Qt.TabFocusReason)
        if (next === closeButton) return true
        const y = next.mapToItem(content.contentItem, 0, 0).y   // scroll the stop into view
        let cy = content.contentY
        if (y < cy) cy = y - 8; else if (y + next.height > cy + content.height) cy = y + next.height - content.height + 8
        content.contentY = Math.max(0, Math.min(cy, content.contentHeight - content.height))
        return true
    }
    Keys.onTabPressed: e => e.accepted = focusStep(e.modifiers & Qt.ShiftModifier ? -1 : 1)
    Keys.onBacktabPressed: e => e.accepted = focusStep(-1)
    Keys.onEscapePressed: page.close()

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
    Rectangle {
        anchors.fill: parent
        anchors.margins: 0
        color: "transparent"
        Text { x: 32; y: 24; text: "Settings"; color: Theme.brightForeground; font.family: Theme.fontFamily; font.pixelSize: Style.px(18); font.bold: true }
        Flickable {
            id: content
            anchors { fill: parent; topMargin: 64; leftMargin: 32; rightMargin: 32; bottomMargin: 24 }
            contentHeight: column.height
            clip: true
            focus: true
            Column {
                id: column
                width: Math.min(640, content.width)
                spacing: 24

                Column { width: parent.width; spacing: 0
                    Text { text: "GENERAL"; color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: Style.px(11); font.bold: true; bottomPadding: 8 }
                    SettingRow { label: "Refresh every"; hint: "0 = manual only (R)"
                        Row { spacing: 4
                            Repeater { model: [0, 5, 15, 30, 60]
                                ToolButton { required property int modelData; width: Style.fit(36); glyph: modelData === 0 ? "off" : modelData + "m"; active: App.settings.refreshIntervalMinutes === modelData; onClicked: App.settings.refreshIntervalMinutes = modelData } } } }
                    SettingRow { label: "Keep read articles for"; hint: "days; starred articles are always kept"
                        Row { spacing: 4
                            Repeater { model: [7, 30, 90, 365]
                                ToolButton { required property int modelData; width: Style.fit(40); glyph: modelData + "d"; active: App.settings.retentionDays === modelData; onClicked: App.settings.retentionDays = modelData } } } }
                    SettingRow { label: "Reduce motion"; hint: "sets every animation to 0 ms"
                        Toggle { checked: App.settings.reduceMotion; onToggled: function(c) { App.settings.reduceMotion = c } } }
                }

                Column { width: parent.width; spacing: 0
                    Text { text: "READING"; color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: Style.px(11); font.bold: true; bottomPadding: 8 }
                    SettingRow {
                        id: styleRow
                        label: "Reading style"
                        hint: "Editorial uses the system serif. Classic uses the system sans-serif."
                        Flow {
                            spacing: 4
                            width: Math.min(styleRow.width, page.choiceWidth("Editorial") + spacing + page.choiceWidth("Classic"))
                            Repeater {
                                model: ["Editorial", "Classic"]
                                ToolButton {
                                    required property string modelData
                                    objectName: "readingStyle"
                                    width: page.choiceWidth(modelData)
                                    height: Math.max(28, Math.ceil(buttonFont.height) + 6)
                                    glyph: modelData
                                    label: modelData + " reading style"
                                    active: App.settings.readingStyle === modelData.toLowerCase()
                                    accentText: active && Qt.colorEqual(Theme.accent, Style.activeButtonText(Theme.background))
                                    Accessible.role: Accessible.RadioButton
                                    Accessible.checked: active
                                    Accessible.onToggleAction: Accessible.pressAction()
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
                                ToolButton { required property int modelData; width: Style.fit(36); glyph: modelData + ""; active: App.settings.readingFontSize === modelData; onClicked: App.settings.readingFontSize = modelData } } } }
                    SettingRow { label: "Line spacing"
                        Row { spacing: 4
                            Repeater { model: [140, 160, 180]
                                ToolButton { required property int modelData; objectName: "lineSpacing"; width: Style.fit(36); glyph: (modelData / 100).toFixed(1); label: "Line spacing " + glyph
                                             active: App.settings.readingLineHeight === modelData; onClicked: App.settings.readingLineHeight = modelData } } } }
                    SettingRow { id: measureRow; label: "Column width"; hint: "characters per line; 680 px is the classic column, Fluid fills the pane"
                        // Wraps under the label in a narrow window or with large text.
                        Flow { spacing: 4
                            readonly property var choices: [{ value: 0, glyph: "680 px" }, { value: 60, glyph: "60" }, { value: 72, glyph: "72" }, { value: 84, glyph: "84" }, { value: -1, glyph: "Fluid" }]
                            width: Math.min(choices.reduce((sum, c) => sum + page.choiceWidth(c.glyph), 0) + spacing * (choices.length - 1), measureRow.width)
                            Repeater { model: parent.choices
                                ToolButton { required property var modelData; objectName: "columnWidth"; width: page.choiceWidth(modelData.glyph); glyph: modelData.glyph
                                             label: modelData.value > 0 ? modelData.value + " characters per line" : modelData.value < 0 ? "As wide as the pane" : "The classic 680 px column"
                                             active: App.settings.readingMeasure === modelData.value; onClicked: App.settings.readingMeasure = modelData.value } } } }
                    // What the next article looks like: font, size and line spacing as the article
                    // renders them, wrapped at the column width where this page has room for it.
                    Item {
                        width: parent.width
                        height: preview.height + columnCaption.height + 30
                        Text {
                            id: preview
                            objectName: "typographyPreview"
                            y: 12
                            anchors.horizontalCenter: parent.horizontalCenter
                            readonly property int measure: App.settings.readingMeasure
                            width: Math.min(parent.width, measure === 0 ? 680 : measure < 0 ? parent.width : Math.ceil(measure * previewFont.advanceWidth("0")))
                            text: "Rill keeps your place in the article while the type changes. This sample uses the article font, size and line spacing, and wraps at the column width as far as this page allows."
                            textFormat: Text.PlainText
                            wrapMode: Text.Wrap
                            color: Theme.foreground
                            font.family: Style.desktop.readingFamily
                            font.pixelSize: App.settings.readingFontSize
                            lineHeightMode: Text.FixedHeight
                            lineHeight: App.settings.readingFontSize * App.settings.readingLineHeight / 100
                            FontMetrics { id: previewFont; font: preview.font }
                        }
                        // Wider columns do not fit this page, so their width is spelled out.
                        Text {
                            id: columnCaption
                            objectName: "typographyColumn"
                            anchors { top: preview.bottom; topMargin: 6; horizontalCenter: parent.horizontalCenter }
                            width: parent.width
                            horizontalAlignment: Text.AlignHCenter
                            text: preview.measure === 0 ? "Column: 680 px"
                                : preview.measure < 0 ? "Column: as wide as the article pane"
                                : "Column: " + preview.measure + " characters, about " + Math.round(preview.measure * previewFont.advanceWidth("0")) + " px"
                            textFormat: Text.PlainText
                            wrapMode: Text.Wrap
                            color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: Style.px(11)
                        }
                        Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.withAlpha(Theme.foreground, 0.08) }
                    }
                    SettingRow { label: "Reset typography"; hint: "reading style, font, size, line spacing and column width"
                        ToolButton {
                            objectName: "resetTypography"
                            width: page.choiceWidth(glyph)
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
                    SettingRow {
                        label: "Load remote images"
                        hint: "Applies to Feed and Reader. When off, remote audio, video, embedded players and other external resources stay blocked, even after Load images once. The original website is separate and always connects to the site."
                        Toggle { objectName: "remoteImages"; checked: App.settings.remoteImages; onToggled: function(c) { App.settings.remoteImages = c } }
                    }
                    SettingRow {
                        label: "Keep saved images offline"
                        hint: "Read Later pages keep copies of their images, so they show without a connection. Rill downloads them when you save or open a page, "
                              + "and when you turn this on." + (App.settings.remoteImages ? "" : " Needs Load remote images: nothing is downloaded or shown while it is off.")
                        Toggle { objectName: "offlineImages"; checked: App.settings.offlineImages; onToggled: function(c) { App.settings.offlineImages = c } }
                    }
                    SettingRow { id: offlineLimitRow; label: "Offline image storage"; hint: "the least recently viewed images go first when it is full"
                        Flow { spacing: 4
                            readonly property var choices: [{ value: 100, glyph: "100 MB" }, { value: 250, glyph: "250 MB" }, { value: 500, glyph: "500 MB" }, { value: 1000, glyph: "1 GB" }]
                            width: Math.min(choices.reduce((sum, c) => sum + page.choiceWidth(c.glyph), 0) + spacing * (choices.length - 1), offlineLimitRow.width)
                            Repeater { model: parent.choices
                                ToolButton { required property var modelData; objectName: "offlineLimit"; width: page.choiceWidth(modelData.glyph); glyph: modelData.glyph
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
                        ToolButton {
                            objectName: "clearOfflineImages"
                            width: page.choiceWidth(glyph)
                            glyph: "Clear"; label: "Delete the stored images"
                            enabled: !!App.offlineImages && App.offlineImages.imageCount > 0
                            onClicked: {
                                if (!enabled) return
                                if (activeFocus) page.focusStep(-1)      // before this button disables itself
                                App.offlineImages.clear()
                            }
                        }
                    }
                    SettingRow { label: "Bionic Reading"; hint: "Shift+B toggles this setting"
                        Toggle { checked: App.settings.bionic; onToggled: function(c) { App.settings.bionic = c } } }
                }

                Column { width: parent.width; spacing: 0
                    Text { text: "HIDDEN ARTICLES"; color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: Style.px(11); font.bold: true; bottomPadding: 8 }
                    SettingRow {
                        label: "Show hidden articles"
                        hint: (page.hiddenCount === 1 ? "1 article is hidden now" : page.hiddenCount + " articles are hidden now")
                              + ". Hidden articles stay unread and are left out of counts and Mark all read."
                        Toggle { objectName: "showHidden"; checked: App.settings.showHidden; onToggled: function(c) { App.settings.showHidden = c } }
                    }
                    Repeater {
                        id: rules
                        model: App.hideRules
                        onItemAdded: function(index, item) {
                            if (index !== page.focusRule) return
                            const part = item.part(page.focusPart)
                            page.focusRule = -1
                            // Active at once while Settings has focus. Behind the rule editor, it is
                            // where focus returns when the editor closes.
                            part.focus = true
                        }
                        SettingRow {
                            id: ruleRow
                            required property int index
                            required property var modelData
                            labelName: "hideRule"
                            label: modelData.pattern
                            hint: (modelData.regex ? "Regular expression" : "Words") + " in "
                                  + (modelData.title && modelData.summary ? "titles and summaries" : modelData.title ? "titles" : "summaries")
                                  + (modelData.enabled ? "" : " · off")
                            function part(name) { return name === "edit" ? edit : enabledToggle }
                            Toggle {
                                id: enabledToggle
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
                                onClicked: { page.focusRule = ruleRow.index; page.focusPart = "edit"; page.editHideRule(ruleRow.modelData) }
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
                        ToolButton { id: addRule; iconSource: Icons.plus; label: "Add rule…"; onClicked: { page.focusRule = -1; page.editHideRule(null) } } }
                }

                Column { width: parent.width; spacing: 0
                    Text { text: "ACCOUNTS"; color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: Style.px(11); font.bold: true; bottomPadding: 8 }
                    Repeater {
                        model: App.accounts
                        SettingRow {
                            id: accountRow
                            required property var model
                            property bool on: App.markReadOnScroll(model.accountId)
                            property var details: App.accountDetails(model.accountId)
                            visible: model.accountId > 0
                            height: visible ? implicitHeight : 0
                            label: model.name
                            hint: model.kind === "miniflux" ? "Miniflux" : model.kind === "freshrss" ? "FreshRSS" : model.kind === "readlater" ? "Saved links"
                                  : accountRow.details.canRemove ? "Remote feeds" : "Local feeds"
                            Connections {
                                target: App.accounts
                                function onDataChanged() { accountRow.details = App.accountDetails(accountRow.model.accountId) }
                                function onModelReset() { accountRow.details = App.accountDetails(accountRow.model.accountId) }
                            }
                            Connections {
                                target: App
                                function onScrollPreferenceRejected(accountId, on) {
                                    if (accountId === accountRow.model.accountId) accountRow.on = on
                                }
                            }
                            Text { text: "mark read on scroll"; color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: Style.px(11); anchors.verticalCenter: parent.verticalCenter }
                            Toggle {
                                enabled: checked || accountRow.details.canMarkRead === true
                                opacity: enabled ? 1 : 0.4
                                checked: accountRow.on
                                onToggled: function(c) {
                                    // Move focus before the last allowed toggle disables this control.
                                    if (activeFocus && !c && !accountRow.details.canMarkRead) page.focusStep(1)
                                    accountRow.on = c
                                    App.setMarkReadOnScroll(accountRow.model.accountId, c)
                                }
                            }
                            ToolButton { visible: accountRow.details.canRemove === true; iconSource: Icons.trash; label: "Remove account"; onClicked: page.removeAccount(accountRow.model.accountId) }
                            ToolButton { visible: accountRow.model.kind === "miniflux" || accountRow.details.needsLogin === true; iconSource: Icons.user; label: "Sign in again"; onClicked: page.relogin(accountRow.model.accountId) }
                        }
                    }
                    SettingRow { label: "FreshRSS"; hint: "Sync with a FreshRSS server (Google Reader API)"
                        ToolButton { iconSource: Icons.plus; label: "Add account…"; onClicked: page.addFreshRss() } }
                    SettingRow { label: "Miniflux"; hint: "Sync with a Miniflux server (API key)"
                        ToolButton { iconSource: Icons.plus; label: "Add Miniflux account…"; onClicked: page.addMiniflux() } }
                }

                Column { width: parent.width; spacing: 0
                    Text { text: "IMPORT / EXPORT"; color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: Style.px(11); font.bold: true; bottomPadding: 8 }
                    SettingRow { label: "Import OPML"; hint: "shows what will be added to Local or a FreshRSS or Miniflux account before anything is written"
                        ToolButton { iconSource: Icons.plus; label: "Choose file"; onClicked: importDialog.open() } }
                    // One row per account: an export holds only that account's subscriptions.
                    Repeater {
                        model: page.exportChoices
                        SettingRow {
                            required property var modelData
                            labelName: "exportOpml"
                            label: "Export OPML"
                            hint: modelData.name + " subscriptions"
                            ToolButton { iconSource: Icons.external; label: "Choose file"; onClicked: { exportDialog.accountId = modelData.id; exportDialog.open() } }
                        }
                    }
                }

                Column { width: parent.width; spacing: 0
                    Text { text: "SHORTCUTS"; color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: Style.px(11); font.bold: true; bottomPadding: 8 }
                    Repeater {
                        model: KeyMap.groups.reduce((all, g) => all.concat(g.keys), [])      // the same list as the ? popup
                        SettingRow { required property var modelData; labelName: "shortcutKey"; label: KeyMap.label(modelData[0]); hint: modelData[1] }
                    }
                }
            }
        }
        ToolButton { id: closeButton; anchors { right: parent.right; top: parent.top; margins: 20 } iconSource: Icons.close; label: "Close (Esc)"; onClicked: page.close() }   // last in the Tab order
    }
    FileDialog { id: importDialog; title: "Import OPML"; nameFilters: ["OPML files (*.opml *.xml)", "All files (*)"]
                 onAccepted: page.importRequested(decodeURIComponent(selectedFile.toString().replace("file://", ""))) }
    FileDialog { id: exportDialog; title: "Export OPML"; fileMode: FileDialog.SaveFile; defaultSuffix: "opml"; nameFilters: ["OPML files (*.opml)"]
                 property var accountId: null
                 onAccepted: App.toast(App.exportOpml(decodeURIComponent(selectedFile.toString().replace("file://", "")), accountId)) }
}
