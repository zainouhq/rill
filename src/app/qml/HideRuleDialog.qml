pragma ComponentBehavior: Bound
import QtQuick
import Rill

// Adds or edits a rule that hides articles or acts on new ones. The preview runs the same
// matcher as the library, a moment after typing stops.
Dialog {
    id: dlg
    property var ruleId: 0
    property bool regex: false
    property var fields: ({})                // which parts of an article the pattern is looked for in
    property bool acts: false                // on new articles, instead of hiding
    property bool markRead: false
    property bool star: false
    property bool saveLater: false
    property bool notify: false
    property bool ruleEnabled: true
    property var scopes: []                  // App.ruleScopes()
    property string scopeKey: ""             // of the chosen one
    // A place missing from the list stays the rule's limit: saving must never widen it to everywhere.
    readonly property var scope: scopes.find(s => s.key === scopeKey) || ({ key: scopeKey, kind: scopeKey.split(":")[0], path: "" })
    // Everything new in one place needs no pattern.
    readonly property bool patternOptional: acts && (scope.kind === "folder" || scope.kind === "feed")
    property bool committed: false
    property var preview: ({})
    property bool scanning: false            // the preview still describes the rule before the last change
    readonly property bool previewable: pattern.text.trim() !== "" || patternOptional
    title: ruleId ? "Edit rule" : "New rule"

    function begin(rule) {
        const from = rule || { id: 0, pattern: "", regex: false, title: true, summary: true, author: false, text: false, link: false,
                               enabled: true, acts: false, markRead: false, star: false, saveLater: false, notify: false, scope: "" }
        ruleId = from.id
        regex = from.regex
        fields = { title: from.title, summary: from.summary, author: from.author, text: from.text, link: from.link }
        acts = from.acts
        markRead = from.markRead
        star = from.star
        saveLater = from.saveLater
        notify = from.notify
        ruleEnabled = from.enabled
        scopeKey = from.scope
        showScopes(App.ruleScopes())
        committed = false
        App.cancelHideRulePreview()
        preview = ({})
        pattern.text = from.pattern
        error.text = ""
        previewText.held = 0
        show()
        pattern.focusInput()
        previewTimer.restart()
    }
    function showScopes(list) {
        scopes = list
        where.currentIndex = list.findIndex(s => s.key === scopeKey)
    }
    // A sync can rename, move or remove places. An open list waits, so that its rows stay put.
    function refreshScopes() {
        if (!open || where.popup.visible) return
        const now = App.ruleScopes()
        if (JSON.stringify(now) === JSON.stringify(scopes)) return
        showScopes(now)
        startPreview()
    }
    function current() {
        return Object.assign({ id: ruleId, pattern: pattern.text, regex: regex, enabled: ruleEnabled,
                               acts: acts, markRead: markRead, star: star, saveLater: saveLater, notify: notify, scope: scope.key }, fields)
    }
    // A scan already running describes the old rule: drop its result.
    function changed() { error.text = ""; startPreview() }
    function startPreview() {
        if (!scanning) previewText.held = previewText.visible ? previewText.height : 0
        scanning = true
        App.cancelHideRulePreview()
        previewTimer.restart()
    }
    function submit() {
        if (!open) return
        previewTimer.stop()
        const message = App.saveHideRule(current())
        if (message) {
            error.text = message
            startPreview()                   // what was typed last may not have been scanned yet
            pattern.focusInput()
            scrollToTop()
            return
        }
        committed = true
        close()
    }
    onClosed: { previewTimer.stop(); App.cancelHideRulePreview() }

    Timer {
        id: previewTimer
        interval: 250
        onTriggered: {
            if (!dlg.previewable) { dlg.scanning = false; dlg.preview = ({}); return }
            // What matches does not depend on the action, so show it before one is chosen.
            const rule = dlg.current()
            if (rule.acts) rule.markRead = true
            App.requestHideRulePreview(rule)
        }
    }
    Connections {
        target: App
        function onAccountStatusChanged(id) { if (dlg.open && !id) Qt.callLater(dlg.refreshScopes) }
        function onHideRulePreviewReady(preview) { if (dlg.open) { dlg.preview = preview; dlg.scanning = false } }
    }

    component Caption: Text {
        width: parent.width
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
        color: dlg.bodyColor
        font.family: Style.desktop.uiFamily
        font.pixelSize: Style.px(12)
    }
    component Switch: SettingRow {
        id: row
        property string name: ""
        property bool checked: false
        signal toggled(bool on)
        surface: Theme.darkBackground
        Toggle { label: row.label; objectName: row.name; checked: row.checked; onToggled: function(c) { row.toggled(c); dlg.changed() } }
    }
    component Field: Switch {
        required property string field
        checked: dlg.fields[field] === true
        onToggled: function(on) { dlg.fields = Object.assign({}, dlg.fields, { [field]: on }) }
    }

    TextField {
        id: pattern
        objectName: "rulePattern"
        width: parent.width
        height: Style.fit(32)
        placeholder: (dlg.regex ? "Regular expression" : "Word or phrase") + (dlg.patternOptional ? ", or empty for every new article" : "")
        onTextChanged: dlg.changed()
        onAccepted: dlg.submit()
    }
    Dialog.Feedback { id: error; objectName: "ruleError"; font.pixelSize: Style.px(12) }
    Column {
        width: parent.width
        Switch {
            name: "ruleRegex"
            label: "Regular expression"
            hint: dlg.regex ? "Case is ignored unless the pattern starts with (?-i)" : "Off: matches whole words and phrases, ignoring case"
            checked: dlg.regex
            onToggled: function(on) { dlg.regex = on }
        }
        Field { name: "ruleTitle"; field: "title"; label: "Match titles" }
        Field { name: "ruleSummary"; field: "summary"; label: "Match summaries" }
        Field { name: "ruleAuthor"; field: "author"; label: "Match authors" }
        Field { name: "ruleText"; field: "text"; label: "Match text"; hint: "Only the first 10,000 characters are examined." }
        Field { name: "ruleLink"; field: "link"; label: "Match links"; hint: "The article's address, not links in its text." }
        SettingRow {
            id: whereRow
            surface: Theme.darkBackground
            label: "Where"
            // The list shows a name in its place in the tree. Closed, it needs the way there.
            hint: !dlg.scope.key ? "" : !dlg.scope.path ? "This place was removed." : dlg.scope.path + (dlg.scope.kind === "folder" ? ", with its subfolders" : "")
            Picker {
                id: where
                objectName: "ruleScope"
                label: "Where the rule applies"
                width: Math.min(Style.fit(220), whereRow.width)
                texts: dlg.scopes.map(s => s.name + s.suffix)
                indent: index => dlg.scopes[index].depth
                onActivated: index => {
                    if (index < 0) return            // Enter in the list while the chosen place is missing from it
                    dlg.scopeKey = dlg.scopes[index].key
                    dlg.changed()
                }
                popup.onClosed: Qt.callLater(dlg.refreshScopes)
            }
        }
        SettingRow {
            id: what
            surface: Theme.darkBackground
            label: "What to do"
            hint: dlg.acts ? "Only articles that arrive from now on are changed." : "Starred and Read Later articles are never hidden."
            SettingSegments {
                surface: Theme.darkBackground
                availableWidth: what.width
                name: "ruleKind"
                options: [false, true]
                value: dlg.acts
                format: acts => acts ? "Act on new articles" : "Hide"
                describe: acts => acts ? "Act on new articles" : "Hide articles"
                onChosen: acts => { dlg.acts = acts; dlg.changed() }
            }
        }
        Switch { visible: dlg.acts; name: "ruleMarkRead"; label: "Mark as read"; checked: dlg.markRead; onToggled: function(on) { dlg.markRead = on } }
        Switch { visible: dlg.acts; name: "ruleStar"; label: "Star"; checked: dlg.star; onToggled: function(on) { dlg.star = on } }
        Switch { visible: dlg.acts; name: "ruleSaveLater"; label: "Save to Read Later"; hint: "The page's text is fetched afterwards."; checked: dlg.saveLater; onToggled: function(on) { dlg.saveLater = on } }
        Switch {
            // A library from another computer can bring such a rule where Rill has no notifications.
            visible: dlg.acts && (App.notifications !== "" || dlg.notify)
            name: "ruleNotify"
            label: "Notify"
            hint: App.notifications === "refused" ? "macOS blocks Rill's notifications. Settings shows how to allow them."
                  : App.notifications === "unasked" ? "macOS asks for permission when you save."
                  : App.notifications !== "available" ? "Notifications are unavailable on this desktop."
                  : App.settings.notifications ? "Announces articles while the window is not active." : "Notifications are paused in Settings."
            checked: dlg.notify
            onToggled: function(on) { dlg.notify = on }
        }
        Switch { name: "ruleEnabled"; label: "Enabled"; checked: dlg.ruleEnabled; onToggled: function(on) { dlg.ruleEnabled = on } }
    }
    Caption {
        id: previewText
        objectName: "rulePreview"
        visible: text !== ""
        // The dialog keeps its size while a scan runs, so nothing moves with each letter.
        property real held: 0
        height: dlg.scanning ? Math.max(held, implicitHeight) : implicitHeight
        color: dlg.preview.error && !dlg.scanning ? Style.readable(Theme.red, Theme.darkBackground) : dlg.bodyColor
        maximumLineCount: 8
        elide: Text.ElideRight
        text: {
            if (!dlg.previewable) return ""
            if (dlg.scanning) return "Checking what matches…"
            const p = dlg.preview
            if (p.error) return p.error
            if (p.count === undefined) return ""
            if (p.count === 0) return "Matches no articles now."
            const head = (dlg.acts ? "Matches " : "Hides ") + (p.count === 1 ? "1 article" : p.count + " articles") + (dlg.acts ? " now" : "")
                         + (p.unread ? " (" + p.unread + " unread)" : "") + ", such as:"
            return [head].concat(p.titles.map(t => "• " + t)).join("\n")
        }
    }
    buttons: [
        Dialog.Action { glyph: "Cancel"; label: "Cancel (Esc)"; onClicked: dlg.close() },
        Dialog.Action { objectName: "saveRule"; glyph: "Save"; label: "Save (Enter)"; active: true; onClicked: dlg.submit() }
    ]
}
