pragma ComponentBehavior: Bound
import QtQuick
import Rill

// Adds or edits a rule that hides articles. The preview runs the same matcher
// as the library, a moment after typing stops.
Dialog {
    id: dlg
    property var ruleId: 0
    property bool regex: false
    property bool matchTitle: true
    property bool matchSummary: true
    property bool ruleEnabled: true
    property bool committed: false
    property var preview: ({})
    title: ruleId ? "Edit rule" : "New rule"

    function begin(rule) {
        ruleId = rule ? rule.id : 0
        regex = rule ? rule.regex : false
        matchTitle = rule ? rule.title : true
        matchSummary = rule ? rule.summary : true
        ruleEnabled = rule ? rule.enabled : true
        committed = false
        App.cancelHideRulePreview()
        preview = ({})
        pattern.text = rule ? rule.pattern : ""
        error.text = ""
        show()
        pattern.focusInput()
        previewTimer.restart()
    }
    function current() {
        return { id: ruleId, pattern: pattern.text, regex: regex, title: matchTitle, summary: matchSummary, enabled: ruleEnabled }
    }
    // A scan already running describes the old pattern: drop its result.
    function changed() { error.text = ""; App.cancelHideRulePreview(); previewTimer.restart() }
    function submit() {
        if (!open) return
        previewTimer.stop()
        const message = App.saveHideRule(current())
        if (message) {
            error.text = message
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
            if (pattern.text.trim()) App.requestHideRulePreview(dlg.current())
            else { App.cancelHideRulePreview(); dlg.preview = ({}) }
        }
    }
    Connections {
        target: App
        function onHideRulePreviewReady(preview) { if (dlg.open) dlg.preview = preview }
    }

    component Caption: Text {
        width: parent.width
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
        color: dlg.bodyColor
        font.family: Style.desktop.uiFamily
        font.pixelSize: Style.px(12)
    }

    TextField {
        id: pattern
        objectName: "rulePattern"
        width: parent.width
        height: Style.fit(32)
        placeholder: dlg.regex ? "Regular expression" : "Word or phrase"
        onTextChanged: dlg.changed()
        onAccepted: dlg.submit()
    }
    Dialog.Feedback { id: error; objectName: "ruleError"; font.pixelSize: Style.px(12) }
    SettingRow {
        surface: Theme.darkBackground
        label: "Regular expression"
        hint: dlg.regex ? "Case is ignored unless the pattern starts with (?-i)" : "Off: matches whole words and phrases, ignoring case"
        Toggle { label: "Regular expression"; objectName: "ruleRegex"; checked: dlg.regex; onToggled: function(c) { dlg.regex = c; dlg.changed() } }
    }
    SettingRow {
        surface: Theme.darkBackground
        label: "Match titles"
        Toggle { label: "Match titles"; objectName: "ruleTitle"; checked: dlg.matchTitle; onToggled: function(c) { dlg.matchTitle = c; dlg.changed() } }
    }
    SettingRow {
        surface: Theme.darkBackground
        label: "Match summaries"
        Toggle { label: "Match summaries"; objectName: "ruleSummary"; checked: dlg.matchSummary; onToggled: function(c) { dlg.matchSummary = c; dlg.changed() } }
    }
    SettingRow {
        surface: Theme.darkBackground
        label: "Enabled"
        Toggle { label: "Enabled"; objectName: "ruleEnabled"; checked: dlg.ruleEnabled; onToggled: function(c) { dlg.ruleEnabled = c; dlg.changed() } }
    }
    Caption {
        id: previewText
        objectName: "rulePreview"
        visible: text !== ""
        color: dlg.preview.error ? Style.readable(Theme.red, Theme.darkBackground) : dlg.bodyColor
        maximumLineCount: 8
        elide: Text.ElideRight
        text: {
            const p = dlg.preview
            if (p.error) return p.error
            if (p.count === undefined) return ""
            if (p.count === 0) return "Matches no articles now."
            const head = (p.count === 1 ? "Hides 1 article" : "Hides " + p.count + " articles")
                         + (p.unread ? " (" + p.unread + " unread)" : "") + ", such as:"
            return [head].concat(p.titles.map(t => "• " + t)).join("\n")
        }
    }
    Caption { color: dlg.hintColor; text: "Starred and Read Later articles are never hidden." }
    buttons: [
        Dialog.Action { glyph: "Cancel"; label: "Cancel (Esc)"; onClicked: dlg.close() },
        Dialog.Action { objectName: "saveRule"; glyph: "Save"; label: "Save (Enter)"; active: true; onClicked: dlg.submit() }
    ]
}
