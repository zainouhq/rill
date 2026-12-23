pragma ComponentBehavior: Bound
import QtQuick
import Rill

// Settings → Read Later sync: what sync does, the connection with its state, and the notes that no saved
// page shows any more.
Column {
    id: root
    property bool shown: false               // whether the person is looking at it
    required property Flickable view         // what it scrolls in
    readonly property var status: App.readLater.status
    readonly property bool connected: status.connected === true
    signal setUpRequested()
    signal signInRequested()
    signal disconnectRequested()
    signal dismissRequested(var note)
    signal focusMoved()
    width: parent ? parent.width : 0
    spacing: 6

    readonly property Item firstControl: !connected ? (status.available ? setUp : null) : status.state === "signIn" ? signIn : syncNow
    function firstNoteControl() { return notes.count ? notes.itemAt(0).buttons[1] : null }
    // The notes are below everything else here: they count as seen once the first has been scrolled to.
    function see() {
        if (!shown || !notes.count) return
        const first = notes.itemAt(0)
        if (first.mapToItem(view, 0, 0).y + Math.min(first.height, 40) <= view.height) App.readLater.markNotesSeen()
    }
    onShownChanged: if (shown) { App.readLater.refresh(); Qt.callLater(see) }
    Connections {
        target: root.view
        function onContentYChanged() { Qt.callLater(root.see) }
        function onHeightChanged() { Qt.callLater(root.see) }
        function onContentHeightChanged() { Qt.callLater(root.see) }
    }
    // New notes rebuild the rows, and with them the button that has the focus: it stays where it was,
    // or goes to the next note after a dismissal.
    property var rows: []
    Component.onCompleted: rows = App.readLater.notes
    Connections {
        target: App.readLater
        function onNotesChanged() {
            let row = -1, part = -1
            for (let i = 0; i < notes.count && row < 0; ++i) {
                part = notes.itemAt(i).buttons.findIndex(b => b.focus)
                if (part >= 0) row = i
            }
            root.rows = App.readLater.notes
            Qt.callLater(root.see)
            if (row < 0) return
            const buttons = notes.count ? notes.itemAt(Math.min(row, notes.count - 1)).buttons : []
            const target = buttons[part]?.visible ? buttons[part] : buttons[1] ?? root.firstControl
            if (target) target.focus = true
            root.focusMoved()
        }
    }
    // Someone who pressed Sync now hears how it went; the timed syncs stay quiet.
    property bool asked: false
    Connections {
        target: App.readLater
        function onStatusChanged() {
            const s = App.readLater.status
            if (!root.asked || s.state === "syncing") return
            root.asked = false
            if (root.shown) root.Accessible.announce(s.problem ? s.problem + " " + s.advice : "Read Later synced", Accessible.Polite)
        }
    }

    function when(ms) { return new Date(ms).toLocaleString(Qt.locale(), Locale.ShortFormat) }
    function nextTime(ms) {
        const at = new Date(ms)
        return at.toDateString() === new Date().toDateString() ? at.toLocaleTimeString(Qt.locale(), Locale.ShortFormat) : when(ms)
    }
    function unsent(n) { return n + (n === 1 ? " change waits" : " changes wait") + " here to be sent" }

    component Paragraph: Text {
        width: root.width
        bottomPadding: 6
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
        color: Style.readable(Theme.foreground, Theme.background)
        font.family: Style.desktop.uiFamily
        font.pixelSize: Style.px(12)
        Accessible.role: Accessible.StaticText
        Accessible.name: text
    }
    component Notice: Row {
        id: notice
        property string text: ""
        property string more: ""
        property bool problem: false
        width: root.width
        visible: text !== ""
        spacing: 8
        topPadding: 6
        bottomPadding: 6
        Accessible.role: problem ? Accessible.AlertMessage : Accessible.StaticText
        Accessible.name: (text + " " + more).trim()
        Icon { id: mark; source: Icons.warning; size: Math.min(Style.fit(16), 20); color: noticeText.color }
        Column {
            width: notice.width - mark.width - notice.spacing
            spacing: 2
            Text {
                id: noticeText
                width: parent.width
                text: notice.text
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                font.family: Style.desktop.uiFamily
                font.pixelSize: Style.px(12)
                font.bold: notice.problem
                color: Style.readable(notice.problem ? Theme.red : Theme.foreground, Theme.background)
            }
            Text {
                visible: text !== ""
                width: parent.width
                text: notice.more
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                font.family: Style.desktop.uiFamily
                font.pixelSize: Style.px(12)
                color: Style.readable(Theme.foreground, Theme.background)
            }
        }
    }

    Paragraph {
        text: "Keeps Read Later the same on your computers through a WebDAV folder that you choose, for example on Nextcloud or a server of your own. "
              + "Rill sends the links with their titles, tags, read and star state, highlights and notes. It doesn't send page texts, images, feeds or your other accounts: "
              + "each computer gets the text of a page from its website."
    }
    Paragraph {
        text: "Rill does not encrypt the files in that folder. Whoever can read it, such as the server's administrator, can read them."
    }

    SettingRow {
        id: off
        visible: !root.connected
        label: "Sync is off"
        labelName: "syncState"
        hint: root.status.available ? "Rill first shows what connecting would bring together."
                                    : root.status.reason || "Sync is not available here."
        Dialog.Action {
            id: setUp
            objectName: "syncSetUp"
            enabled: root.status.available === true
            glyph: "Set up"
            label: "Set up Read Later sync…"
            Accessible.description: off.hint
            onClicked: { forceActiveFocus(); root.setUpRequested() }
        }
    }

    SettingRow {
        id: connection
        visible: root.connected
        labelName: "syncState"
        label: root.status.state === "syncing" ? "Syncing…"
             : root.status.state === "signIn" ? "Signed out"
             : root.status.state === "waiting" ? "Not syncing" : "Sync is on"
        hint: {
            const s = root.status
            if (!s.connected) return ""
            const lines = [s.username + " at " + s.endpoint,
                           s.lastSuccess > 0 ? "Last synced " + root.when(s.lastSuccess) : "Not synced yet"]
            if (s.state !== "syncing" && s.nextAttempt > 0)
                lines.push((s.problem ? "Next attempt " : "Next sync ") + root.nextTime(s.nextAttempt))
            if (s.unsent > 0) lines.push(root.unsent(s.unsent))
            else if (s.lastSuccess > 0) lines.push("All changes are sent")
            return lines.join("\n")
        }
        Dialog.Action {
            id: syncNow
            objectName: "syncNow"
            glyph: "Sync now"
            label: glyph
            Accessible.description: connection.label + ". " + connection.hint
            onClicked: { forceActiveFocus(); root.asked = true; App.readLater.syncNow() }
        }
    }
    Notice {
        objectName: "syncProblem"
        problem: true
        text: root.connected ? root.status.problem || "" : ""
        more: root.status.advice || ""
    }
    Repeater {
        model: root.connected ? root.status.waiting : []
        Notice { required property string modelData; objectName: "syncWaiting"; text: modelData }
    }
    Notice {
        objectName: "syncNewDevice"
        text: root.connected && root.status.newDevice === true ? "Rill continues here as a new device." : ""
        more: "This happens after connecting to another folder, after a library was copied or restored from a backup, and when its files in the folder were gone. Nothing was lost: what the folder lacked was sent again."
    }
    Notice {
        objectName: "syncLocalOnly"
        text: root.connected && root.status.localOnly > 0
              ? (root.status.localOnly === 1 ? "1 saved link stays on this computer." : root.status.localOnly + " saved links stay on this computer.") : ""
        more: "Sync cannot carry an address that is longer than 8,192 characters or not a web address."
    }
    SettingRow {
        visible: root.connected
        label: "Sign in again"
        hint: "after you changed the password on the server"
        Dialog.Action {
            id: signIn
            objectName: "syncSignIn"
            glyph: "Sign in"
            label: "Sign in again…"
            active: root.status.state === "signIn"
            onClicked: { forceActiveFocus(); root.signInRequested() }
        }
    }
    SettingRow {
        visible: root.connected
        label: "Disconnect"
        hint: "Stops all requests and removes the password. Everything saved stays on this computer, and the files in the folder stay there."
        Dialog.Action {
            objectName: "syncDisconnect"
            glyph: "Disconnect"
            label: "Disconnect Read Later sync…"
            onClicked: { forceActiveFocus(); root.disconnectRequested() }
        }
    }

    // ---- recovered notes ----
    readonly property bool hasNotes: rows.length > 0 || App.readLater.notesError !== ""
    Text {
        objectName: "recoveredHeading"
        visible: root.hasNotes
        width: root.width
        topPadding: 18
        bottomPadding: 2
        text: "Recovered notes"
        color: Theme.brightForeground
        font.family: Style.desktop.uiFamily
        font.pixelSize: Style.px(15)
        font.bold: true
        wrapMode: Text.Wrap
        Accessible.role: Accessible.Heading
        Accessible.name: text
    }
    Paragraph {
        visible: root.rows.length > 0
        text: "Notes and highlights added on one device while their page was deleted on another, and copies of notes that are too long to be shown on their page. They stay here until you dismiss them."
    }
    Notice { objectName: "recoveredError"; problem: true; text: App.readLater.notesError }
    Repeater {
        id: notes
        model: root.rows
        Column {
            id: note
            required property int index
            required property var modelData
            readonly property var buttons: [whole, copy, dismiss]
            readonly property string text: [modelData.note].concat(modelData.conflicts).filter(t => t !== "").join("\n\n")
            objectName: "recoveredNote"
            width: root.width
            spacing: 4
            topPadding: 6
            Text {
                id: quote
                visible: text !== ""
                width: parent.width
                text: note.modelData.quote ? "“" + note.modelData.quote + "”" : ""
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                maximumLineCount: whole.on ? Number.MAX_VALUE : 4
                elide: Text.ElideRight
                font.family: Style.desktop.uiFamily
                font.pixelSize: Style.px(12)
                font.italic: true
                color: Style.readable(Theme.darkForeground, Theme.background)
                Accessible.role: Accessible.StaticText
                Accessible.name: text
            }
            Text {
                id: body
                objectName: "recoveredText"
                visible: text !== ""
                width: parent.width
                text: note.text
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                maximumLineCount: whole.on ? Number.MAX_VALUE : 8
                elide: Text.ElideRight
                font.family: Style.desktop.uiFamily
                font.pixelSize: Style.px(13)
                color: Style.readable(Theme.foreground, Theme.background)
                Accessible.role: Accessible.StaticText
                Accessible.name: text
            }
            SettingRow {
                id: noteActions
                label: ""
                hint: note.modelData.url + (note.modelData.dismissable ? "" : "\nThis copy goes when you delete its highlight.")
                Dialog.Action {
                    id: whole
                    property bool on: false
                    visible: on || body.truncated || quote.truncated
                    glyph: on ? "Less" : "More"
                    label: on ? "Show less of this note" : "Show the whole note"
                    onClicked: { forceActiveFocus(); on = !on }
                }
                Dialog.Action {
                    id: copy
                    objectName: "recoveredCopy"
                    glyph: "Copy"
                    label: "Copy this note"
                    Accessible.description: note.text || quote.text
                    onClicked: { forceActiveFocus(); App.readLater.copyNote(note.modelData.url, note.modelData.id) }
                }
                Dialog.Action {
                    id: dismiss
                    objectName: "recoveredDismiss"
                    visible: note.modelData.dismissable
                    glyph: "Dismiss"
                    label: "Dismiss this note…"
                    Accessible.description: note.text || quote.text
                    onClicked: { forceActiveFocus(); root.dismissRequested(note.modelData) }
                }
            }
        }
    }
}
