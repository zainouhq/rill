import QtQuick
import Rill

// The open saved article's highlights (RILL-55): those placed in the shown text, in reading order,
// then those its current text no longer holds, which keep their notes until removed. Up/Down pick
// one, Enter jumps to it, E edits its note (Enter saves), Delete removes it; one with a note asks
// for a second Delete. Every change saves at once.
Dialog {
    id: dlg
    objectName: "highlightsDialog"
    title: "Highlights"
    property var view: null                  // the ArticleView whose article this is
    property var articleId: 0
    property string articleTitle: ""
    property var stored: []                  // as stored (null if they could not be read)
    // The picked highlight, by id: placing reorders the rows, and the pick stays on its highlight.
    property var currentId: null
    property var editingId: null
    property var removingId: null
    // The note as it was when the edit or the removal began. Sync or another window may change it
    // meanwhile: then nothing is written until the user has seen the new one.
    property string noteShown: ""
    property string removalShown: ""
    // The store is the truth for which highlights there are and their notes (it is read again after
    // every change); the view only says where the shown text holds them, and catches up a moment later.
    readonly property var rows: {
        const live = view && String(view.articleId) === String(articleId) ? view.highlights : null
        if (!stored) return live || []
        if (!live) return stored
        const byId = {}
        for (const r of stored) byId[String(r.id)] = r
        const shown = live.filter(r => byId[String(r.id)] !== undefined)
        return shown.map(r => Object.assign({}, r, { note: byId[String(r.id)].note }))
                    .concat(stored.filter(r => !shown.some(l => String(l.id) === String(r.id))))
    }
    readonly property var placedRows: rows.filter(r => r.placed !== false)
    readonly property var missingRows: rows.filter(r => r.placed === false)
    readonly property var ordered: placedRows.concat(missingRows)
    readonly property int current: { const i = ordered.findIndex(r => same(r.id, currentId)); return i >= 0 ? i : (ordered.length ? 0 : -1) }
    readonly property var currentRow: current >= 0 ? ordered[current] : null
    signal jumpRequested(var id)
    function pick(index) {
        if (index < 0 || index >= ordered.length) return
        if (!same(currentId, ordered[index].id)) removingId = null
        currentId = ordered[index].id
    }

    function begin(articleView, focusId) {
        view = articleView
        articleId = articleView.articleId
        const details = App.articleDetails(articleId)
        articleTitle = details.title || ""
        refresh()
        error.text = stored === null ? "Could not read the highlights." : ""
        editingId = null
        removingId = null
        const focused = ordered.findIndex(r => same(r.id, focusId))
        currentId = ordered.length ? ordered[Math.max(0, focused)].id : null
        show()
        // H on a highlight: straight to its note.
        if (focusId && currentRow && String(currentRow.id) === String(focusId)) startEdit()
        else keys.forceActiveFocus()
        Qt.callLater(() => { const row = rowItems.itemAt(dlg.current); if (dlg.open && row && dlg.editingId === null) dlg.reveal(row) })
    }
    function same(a, b) { return a !== null && a !== undefined && b !== null && b !== undefined && String(a) === String(b) }
    function move(step) {
        if (!ordered.length) return
        pick(Math.max(0, Math.min(ordered.length - 1, current + step)))
        removingId = null                    // any arrow takes back a removal waiting for its second Delete
        error.text = ""
        const row = rowItems.itemAt(current)
        if (row) reveal(row)
    }
    function jump() {
        const row = currentRow
        if (!open || !row) return
        if (row.placed !== true) {
            error.text = row.placed === false ? "This highlight is not in the article's current text."
                                              : "Show the article's text first (close the web page, or wait for it to load)."
            return
        }
        close()
        jumpRequested(row.id)
    }
    function startEdit() {
        const row = currentRow
        if (!open || !row) return
        removingId = null
        error.text = ""
        editingId = row.id
        noteShown = row.note
        noteField.text = row.note
        noteField.focusInput()
        Qt.callLater(() => { if (dlg.editingId !== null) dlg.reveal(noteEditor) })
    }
    function saveNote() {
        if (!open || editingId === null) return
        const failure = App.setHighlightNote(editingId, noteField.text, noteShown)
        if (failure) {
            const now = noteNow(editingId, noteShown)
            error.text = now === noteShown ? failure
                : "The note changed meanwhile and is listed above. Save again to replace it with yours."
            noteShown = now
            return
        }
        editingId = null
        refresh()
        keys.forceActiveFocus()
    }
    function remove() {
        const row = currentRow
        if (!open || !row) return
        if (row.note !== "" && !same(removingId, row.id)) {
            removingId = row.id
            removalShown = row.note
            error.text = "Press Delete again to remove this highlight and its note."
            return
        }
        const next = ordered[current + 1] || ordered[current - 1] || null   // the pick moves on to a neighbour
        const shown = same(removingId, row.id) ? removalShown : row.note
        const failure = App.removeHighlight(row.id, shown)
        removingId = null
        if (failure) {
            error.text = noteNow(row.id, shown) === shown ? failure
                : "The note changed meanwhile and is listed above. Press Delete to remove this highlight."
            return
        }
        currentId = next ? next.id : null
        error.text = ""
        if (same(editingId, row.id)) editingId = null
        refresh()
        keys.forceActiveFocus()
    }
    // The stored note after a refused change, read again; the one already shown if it cannot be read.
    function noteNow(id, shown) {
        refresh()
        const row = (stored || []).find(r => same(r.id, id))
        return row ? row.note : shown
    }
    // A failed read keeps what was listed (stored null only before anything was read).
    function refresh() {
        const read = App.highlights(articleId)
        if (read) stored = read
        else { if (!open) stored = null; error.text = "Could not read the highlights." }
    }
    // Changed elsewhere (another highlight added, a note saved) while the list is open.
    Connections { target: App; function onHighlightsChanged(id) { if (dlg.open && String(id) === String(dlg.articleId)) dlg.refresh() } }

    Text {
        width: parent.width
        visible: dlg.articleTitle !== ""
        text: dlg.articleTitle
        textFormat: Text.PlainText
        elide: Text.ElideRight
        color: Theme.foreground; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(12)
    }
    Item {
        id: keys
        objectName: "highlightKeys"
        width: parent.width; height: 0
        activeFocusOnTab: true                // Tab comes back to the list keys from the buttons and the note
        Keys.onUpPressed: dlg.move(-1)
        Keys.onDownPressed: dlg.move(1)
        // A held key acts once: a repeat must not confirm a removal or open what it just closed.
        Keys.onReturnPressed: event => { if (!event.isAutoRepeat) dlg.jump() }
        Keys.onEnterPressed: event => { if (!event.isAutoRepeat) dlg.jump() }
        // E opens the note when the key comes up: opened on the press, the key's repeats would type
        // into the note.
        // Only a key pressed here opens it: the release of an E typed into the note just saved does not.
        property int editKey: 0
        Keys.onPressed: event => {
            if (event.modifiers & ~(Qt.KeypadModifier)) return
            const once = event.key === Qt.Key_E || event.key === Qt.Key_F2 || event.key === Qt.Key_Delete
            if (!once) return
            event.accepted = true
            if (event.isAutoRepeat) return
            if (event.key === Qt.Key_Delete) dlg.remove(); else editKey = event.key
        }
        Keys.onReleased: event => {
            if (event.isAutoRepeat || event.key !== editKey) return
            editKey = 0
            event.accepted = true
            dlg.startEdit()
        }
        onActiveFocusChanged: if (!activeFocus) editKey = 0
    }
    Text {
        width: parent.width
        visible: dlg.ordered.length === 0
        text: "No highlights yet. Select text in the article and press H."
        wrapMode: Text.WordWrap
        color: dlg.hintColor; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(12)
    }
    Repeater {
        id: rowItems
        model: dlg.ordered
        delegate: Column {
            id: row
            objectName: "highlightRow"
            required property int index
            required property var modelData
            readonly property bool missing: modelData.placed === false
            readonly property bool selected: index === dlg.current
            width: parent.width
            spacing: 4
            Text {
                objectName: "missingHeading"
                width: parent.width
                visible: row.missing && row.index === dlg.placedRows.length
                topPadding: row.index > 0 ? 6 : 0
                text: "Not found in the article's current text"
                wrapMode: Text.WordWrap
                color: Theme.brightForeground; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(12); font.bold: true
            }
            Rectangle {
                width: parent.width
                height: entry.implicitHeight + 12
                color: row.selected ? Theme.selection : hover.hovered ? Theme.lighterBackground : "transparent"
                border.width: row.missing ? 1 : 0
                border.color: Theme.withAlpha(Theme.foreground, Style.borderAlpha)
                HoverHandler { id: hover }
                TapHandler { onTapped: { dlg.pick(row.index); keys.forceActiveFocus() } onDoubleTapped: { dlg.pick(row.index); dlg.jump() } }
                Column {
                    id: entry
                    anchors { left: parent.left; right: actions.left; top: parent.top; margins: 6; leftMargin: 8 }
                    spacing: 2
                    Text {
                        objectName: "highlightQuote"
                        width: parent.width
                        text: "“" + row.modelData.quote + "”"
                        textFormat: Text.PlainText
                        wrapMode: Text.Wrap; maximumLineCount: 3; elide: Text.ElideRight
                        color: Theme.brightForeground; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(12)
                    }
                    Text {
                        objectName: "highlightNote"
                        width: parent.width
                        visible: row.modelData.note !== ""
                        text: row.modelData.note
                        textFormat: Text.PlainText
                        wrapMode: Text.Wrap; maximumLineCount: 6; elide: Text.ElideRight
                        color: Theme.foreground; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(12); font.italic: true
                    }
                }
                Row {
                    id: actions
                    anchors { right: parent.right; top: parent.top; topMargin: 2 }
                    ToolButton {
                        objectName: "jumpToHighlight"
                        visible: row.modelData.placed === true
                        iconSource: Icons.chevronRight
                        label: "Show in the article (Enter)"
                        onClicked: { dlg.pick(row.index); dlg.jump() }
                    }
                    ToolButton {
                        objectName: "editHighlightNote"
                        iconSource: Icons.pencil
                        label: "Edit note (E)"
                        onClicked: { dlg.pick(row.index); dlg.startEdit() }
                    }
                    ToolButton {
                        objectName: "removeHighlight"
                        iconSource: Icons.trash
                        label: "Remove highlight (Delete)"
                        onClicked: { dlg.pick(row.index); dlg.remove() }
                    }
                }
            }
        }
    }
    Column {
        id: noteEditor
        width: parent.width
        spacing: 4
        visible: dlg.editingId !== null
        Text {
            width: parent.width
            text: "Note (Enter saves, Esc closes without saving)"
            color: dlg.hintColor; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(11)
        }
        TextField {
            id: noteField
            objectName: "highlightNoteInput"
            width: parent.width
            placeholder: "Add a note…"
            onAccepted: dlg.saveNote()
            onTextChanged: error.text = ""
        }
    }
    Dialog.Feedback { id: error; objectName: "highlightError" }
    buttons: [
        Dialog.Action { glyph: "Done"; label: "Done (Esc)"; onClicked: dlg.close() },
        Dialog.Action { visible: dlg.editingId !== null; glyph: "Save note"; label: "Save note (Enter)"; active: true; onClicked: dlg.saveNote() }
    ]
}
