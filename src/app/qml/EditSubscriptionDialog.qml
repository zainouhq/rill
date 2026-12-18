import QtQuick
import QtQuick.Controls.Basic as Controls
import Rill

Dialog {
    id: dlg
    property var itemId: 0
    property bool committed: false
    property bool feed: false
    property bool removing: false
    property bool busy: false
    property var counts: ({})
    property var choices: []
    property var originalParentId: 0
    title: removing ? (feed ? "Remove subscription?" : "Remove folder?")
                    : feed ? "Edit subscription" : itemId ? "Edit folder" : "New local folder"

    function begin(kind, id, remove, parentId) {
        const details = kind === 5 ? App.feedDetails(id) : id ? App.folderDetails(id) : { parentId: parentId }
        if (kind === 5 ? !details.editable : id && !details.id) return
        committed = false
        feed = kind === 5
        itemId = id
        removing = remove
        error.text = ""
        name.text = details.title || ""
        url.text = details.url || ""
        if (remove && feed) {
            const snapshot = App.removalCounts(id)
            if (snapshot.articles === undefined) { App.toast("Could not count articles."); return }
            showSnapshot(snapshot)
        }
        if (!remove) {
            choices = App.folderChoices(feed ? 0 : id)
            originalParentId = feed ? details.folderId : details.parentId
            folders.currentIndex = choices.findIndex(c => c.id === originalParentId)
        }
        show()
        if (remove) confirm.forceActiveFocus()
        else {
            name.focusInput()
            folders.positionViewAtIndex(folders.currentIndex, ListView.Contain)
        }
    }

    function showSnapshot(snapshot) {
        counts = snapshot
        name.text = snapshot.title
        url.text = snapshot.url
    }

    function finish() { committed = true; close() }

    function submit() {
        if (!open || busy) return
        error.text = ""
        if (removing) {
            if (feed ? App.removeFeed(itemId, counts) : App.removeFolder(itemId)) {
                finish()
                return
            }
            if (feed) {
                const latest = App.removalCounts(itemId)
                if (latest.articles === undefined) { close(); return }
                if (latest.token !== counts.token) {
                    showSnapshot(latest)
                    error.text = "Subscription changed. Review before confirming."
                    return
                }
            }
            error.text = "Could not remove this item."
            return
        }
        if (folders.currentIndex < 0) { error.text = "Choose a destination."; return }
        const parentId = choices[folders.currentIndex].id
        if (feed) {
            busy = true
            // An unchanged choice must not undo a move made while the editor was open.
            App.editFeed(itemId, name.text, url.text, parentId === originalParentId ? null : parentId)
            return
        }
        if (!name.text.trim()) { error.text = "Enter a folder name."; return }
        const saved = App.saveFolder(itemId, name.text, parentId)
        if (!saved) { error.text = "Choose a different name or destination. Check for duplicate names and folder depth."; return }
        if (!itemId) App.revealCreatedFolder(saved)
        finish()
    }
    onClosed: {
        if (busy) App.cancelFeedEdit()
        busy = false
    }
    Connections {
        target: App
        function onFeedEditFinished(message) {
            if (!dlg.busy) return
            dlg.busy = false
            if (!message) { dlg.finish(); return }
            error.text = message
            url.focusInput()
        }
    }

    component Caption: Text {
        width: parent.width
        textFormat: Text.PlainText
        color: Theme.foreground
        font.family: Theme.fontFamily
        font.pixelSize: Style.px(12)
        wrapMode: Text.Wrap
    }
    Caption {
        objectName: "removalIdentity"
        visible: dlg.removing
        text: dlg.feed && name.text ? name.text + "\n" + url.text : name.text || url.text
        maximumLineCount: 2
        elide: Text.ElideRight
        font.bold: true
    }
    Caption {
        objectName: "removalMessage"
        visible: dlg.removing
        text: !visible ? "" : dlg.feed
            ? "Permanently delete this subscription and " + dlg.counts.articles
                + (dlg.counts.articles === 1 ? " article" : " articles") + " (" + dlg.counts.starred + " starred)?"
            : "Its feeds and subfolders will move up one level."
    }
    TextField {
        id: name
        objectName: "subscriptionTitle"
        visible: !dlg.removing
        enabled: !dlg.busy
        width: parent.width
        height: Style.fit(32)
        placeholder: dlg.feed ? "Title (optional)" : "Folder name"
        onTextChanged: error.text = ""
        onAccepted: dlg.submit()
    }
    TextField {
        id: url
        objectName: "subscriptionUrl"
        visible: dlg.feed && !dlg.removing
        enabled: !dlg.busy
        width: parent.width
        height: Style.fit(32)
        placeholder: "Direct feed URL"
        onTextChanged: error.text = ""
        onAccepted: dlg.submit()
    }
    Caption { id: label; visible: !dlg.removing; text: "Destination folder" }
    ListView {
        id: folders
        visible: !dlg.removing
        enabled: !dlg.busy
        activeFocusOnTab: true
        width: parent.width
        readonly property int rowHeight: Style.fit(28)
        readonly property real room: dlg.maxBodyHeight - name.height - (url.visible ? url.height : 0)
                                     - label.height - actions.height - 5 * dlg.bodySpacing
        height: rowHeight * Math.min(count, 4, Math.max(1, Math.floor(room / rowHeight)))
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        model: dlg.choices
        onCurrentIndexChanged: error.text = ""
        highlightMoveDuration: Style.d(Style.selectionMove)
        Keys.onReturnPressed: e => { if (!e.isAutoRepeat) dlg.submit() }
        Keys.onEnterPressed: e => { if (!e.isAutoRepeat) dlg.submit() }
        delegate: Rectangle {
            id: row
            required property int index
            required property var modelData
            width: folders.width
            height: folders.rowHeight
            color: ListView.isCurrentItem ? Theme.selection : hover.hovered ? Theme.lighterBackground : Theme.darkerBackground
            border.color: ListView.isCurrentItem && folders.activeFocus ? Theme.accent : "transparent"
            Caption {
                anchors.verticalCenter: parent.verticalCenter
                text: row.modelData.path
                leftPadding: 8; rightPadding: 8
                wrapMode: Text.NoWrap
                elide: Text.ElideLeft
                Controls.ToolTip.visible: truncated && hover.hovered
                Controls.ToolTip.text: text.replace(/&/g, "&amp;").replace(/</g, "&lt;")
            }
            HoverHandler { id: hover }
            TapHandler { onTapped: { folders.currentIndex = row.index; folders.forceActiveFocus() } }
        }
    }
    Caption { visible: dlg.busy; text: "Checking feed…" }
    Caption { id: error; visible: text !== ""; color: Theme.red }
    Row {
        id: actions
        spacing: 8
        anchors.right: parent.right
        ToolButton { glyph: Icons.close; label: "Cancel (Esc)"; onClicked: dlg.close() }
        ToolButton {
            id: confirm
            glyph: dlg.removing ? Icons.trash : Icons.check
            label: dlg.removing ? "Remove (Enter)" : "Save (Enter)"
            active: true
            enabled: !dlg.busy
            onClicked: dlg.submit()
        }
    }
}
