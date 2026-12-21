import QtQuick
import QtQuick.Controls.Basic as Controls
import Rill

// Previews an OPML file for the chosen account and imports it. Nothing is written until Import.
Dialog {
    id: dlg
    objectName: "opmlImport"
    property string path: ""
    property var preview: ({})
    property var summary: null
    property bool running: false
    property bool attempted: false     // the plan has been sent once: its preview no longer describes it
    property int sent: 0
    property int total: 0
    readonly property bool remote: preview.ok === true && preview.remote === true
    readonly property bool canStart: preview.ok === true && (!remote || preview.newFeeds > 0)
    title: "Import OPML"
    // A stray click must not stop an import halfway. Esc and Cancel still do.
    closeOnOutsideClick: !running

    function begin(file) { path = file; show() }
    onOpened: {
        summary = null; running = false; attempted = false; sent = 0; total = 0
        destination.model = App.subscriptionAccounts()
        destination.currentIndex = 0
        refresh()
        if (destination.visible) destination.forceActiveFocus()
    }
    // Closing discards the plan. A request already sent completes, and a toast reports the outcome.
    onClosed: { App.cancelOpmlImport(); running = false }

    function refresh() { preview = App.previewOpmlImport(path, destination.currentValue) }
    function start() {
        if (!open || running || summary || attempted || !canStart) return
        running = true
        attempted = true
        if (!App.startOpmlImport()) running = false
    }
    function retry() {
        if (!open || running || !summary || !summary.retryable) return
        summary = null
        running = true
        if (!App.retryOpmlImport()) running = false
    }
    function plural(n, one, many) { return n === 1 ? "1 " + one : n + " " + many }

    Connections {
        target: App
        function onOpmlImportProgress(done, total) { if (dlg.running) { dlg.sent = done; dlg.total = total } }
        function onOpmlImportFinished(result) {
            if (!dlg.open || !dlg.running) return
            dlg.running = false
            dlg.summary = result
            const target = result.retryable ? retryButton : closeButton
            target.forceActiveFocus()
            dlg.reveal(target)
        }
    }

    Controls.ComboBox {
        id: destination
        objectName: "opmlDestination"
        width: parent.width
        visible: count > 1
        enabled: !dlg.running && !dlg.attempted
        textRole: "name"
        valueRole: "id"
        displayText: "Import into " + currentText
        font.family: Style.desktop.uiFamily
        font.pixelSize: Style.px(13)
        palette.button: Theme.lighterBackground
        palette.buttonText: Theme.foreground
        palette.highlight: Theme.selection
        palette.window: Theme.darkBackground
        palette.light: Theme.darkBackground
        palette.midlight: Theme.lighterBackground
        palette.mid: Theme.selection
        palette.dark: Theme.foreground
        palette.text: Theme.foreground
        palette.highlightedText: Theme.foreground
        onActivated: dlg.refresh()
        Keys.onReturnPressed: event => { if (popup.visible) event.accepted = false; else if (!event.isAutoRepeat) dlg.start() }
        Keys.onEnterPressed: event => { if (popup.visible) event.accepted = false; else if (!event.isAutoRepeat) dlg.start() }
    }
    Text {
        objectName: "opmlPreview"
        width: parent.width
        visible: !dlg.attempted
        text: {
            const p = dlg.preview
            if (p.ok !== true) return p.error || ""
            let line = dlg.plural(p.feeds, "feed", "feeds") + " in the file: " + p.newFeeds + " new, "
                       + p.duplicates + " already in " + p.destination
            if (p.repeated > 0) line += ", " + p.repeated + " listed twice"
            if (p.unsupported > 0) line += ", " + p.unsupported + " that can’t be added"
            line += "."
            if (!p.remote) return line + " Folders and their nesting are kept."
            if (p.newFeeds === 0) return line + " Nothing will be sent."
            line += " Rill sends " + p.provider + " one request per new feed."
            if (p.rootFeeds > 0) line += " " + dlg.plural(p.rootFeeds, "feed goes", "feeds go") + " to the account’s default category."
            return line
        }
        textFormat: Text.PlainText; wrapMode: Text.WordWrap
        color: dlg.preview.ok === true ? Theme.foreground : Theme.red
        font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(12)
    }
    // Each nested folder path becomes one category on a server with flat categories.
    Column {
        width: parent.width
        visible: dlg.remote && !dlg.attempted && (dlg.preview.categories || []).length > 0
        spacing: 4
        Text {
            width: parent.width
            text: "Folders become categories:"
            textFormat: Text.PlainText; wrapMode: Text.WordWrap
            color: Theme.darkForeground; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(11)
        }
        Repeater {
            model: dlg.preview.categories || []
            Text {
                required property var modelData
                objectName: "opmlCategory"
                width: parent.width
                text: modelData.path.join(" / ") + "  →  “" + modelData.category + "”"
                      + (modelData.existing ? "" : " (new)") + " · " + dlg.plural(modelData.feeds, "feed", "feeds")
                textFormat: Text.PlainText; wrapMode: Text.WordWrap
                color: Theme.foreground; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(12)
            }
        }
    }
    Text {
        width: parent.width
        visible: dlg.running
        text: dlg.total > 0 ? "Adding feeds… " + dlg.sent + " of " + dlg.total : "Importing…"
        textFormat: Text.PlainText; wrapMode: Text.WordWrap
        color: Theme.foreground; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(12)
    }
    Text {
        objectName: "opmlSummary"
        width: parent.width
        visible: !!dlg.summary
        text: !dlg.summary ? "" : dlg.summary.message + (dlg.summary.notSent > 0 ? " Retry sends the feeds that were not sent." : "")
              + (dlg.summary.notices.length > 0 ? "\n" + dlg.summary.notices.join("\n") : "")
        textFormat: Text.PlainText; wrapMode: Text.WordWrap
        color: Theme.foreground; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(12)
    }
    Repeater {
        model: dlg.summary ? dlg.summary.failures : []
        Text {
            required property var modelData
            objectName: "opmlFailure"
            width: parent.width
            text: (modelData.title || modelData.url) + (modelData.category ? " (" + modelData.category + ")" : "") + ": " + modelData.error
            textFormat: Text.PlainText; wrapMode: Text.WordWrap
            color: Theme.red; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(11)
        }
    }
    Repeater {
        model: dlg.summary ? dlg.summary.skippedRows : []
        Text {
            required property var modelData
            objectName: "opmlSkipped"
            width: parent.width
            text: "Skipped " + (modelData.title || modelData.url) + ": " + modelData.error
            textFormat: Text.PlainText; wrapMode: Text.WordWrap
            color: Theme.darkForeground; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(11)
        }
    }
    Row {
        spacing: 8; anchors.right: parent.right
        Dialog.Action { id: closeButton; glyph: dlg.summary ? "Close" : "Cancel"; label: dlg.summary ? "Close (Esc)" : "Cancel (Esc)"; onClicked: dlg.close() }
        Dialog.Action {
            id: retryButton
            objectName: "opmlRetry"
            visible: !!dlg.summary && dlg.summary.retryable
            glyph: "Retry"; label: "Retry failed feeds"; active: true
            onClicked: dlg.retry()
        }
        Dialog.Action {
            objectName: "opmlStart"
            visible: !dlg.summary
            glyph: dlg.running ? "Importing…" : "Import"
            label: "Import (Enter)"; active: true
            enabled: !dlg.running && dlg.canStart
            onClicked: dlg.start()
        }
    }
    Keys.onReturnPressed: event => { if (!event.isAutoRepeat) dlg.summary ? dlg.close() : dlg.start() }
    Keys.onEnterPressed: event => { if (!event.isAutoRepeat) dlg.summary ? dlg.close() : dlg.start() }
}
