pragma ComponentBehavior: Bound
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
    property var remote: null
    property var counts: ({})
    property int rules: 0                   // that apply only to what is removed
    property var choices: []
    property var originalParentId: 0
    // Miniflux deletes a category's feeds with it: only an empty one may be removed.
    readonly property bool blocked: removing && !feed && !!remote && !!remote.removalDeletesFeeds
                                    && (remote.feeds > 0 || !!remote.lastCategory)
    title: removing ? (feed ? "Remove subscription?" : remote ? "Remove category?" : "Remove folder?")
                    : feed ? "Edit subscription" : remote ? "Edit category" : itemId ? "Edit folder" : "New local folder"

    function detailsOf(kind, id) {
        const remoteFolder = kind === 4 && id ? App.remoteFolderDetails(id) : ({})
        const details = kind === 5 ? App.feedDetails(id) : remoteFolder.id ? remoteFolder : App.folderDetails(id)
        return { details: details, remote: (kind === 5 && !details.editable) || remoteFolder.id ? details : null }
    }
    function allows(found, remove) {
        const remote = found.remote
        return !remote || !!(remove ? remote.canUnsubscribe || remote.canRemove : remote.canRename || remote.canMove)
    }
    function begin(kind, id, remove, parentId) {
        const found = id ? detailsOf(kind, id) : { details: { parentId: parentId }, remote: null }
        const details = found.details
        remote = found.remote
        if (!allows(found, remove)) return
        if (kind !== 5 && id && !details.id) return
        category.text = details.category || ""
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
        } else if (remove) rules = App.rulesLimitedTo("folder", id)
        if (!remove && !remote) {
            choices = App.folderChoices(feed ? 0 : id)
            originalParentId = feed ? details.folderId : details.parentId
            folders.currentIndex = choices.findIndex(c => c.id === originalParentId)
        }
        show()
        if (blocked) cancel.forceActiveFocus()
        else if (remove) confirm.forceActiveFocus()
        else {
            name.focusInput()
            if (!remote) folders.positionViewAtIndex(folders.currentIndex, ListView.Contain)
        }
    }

    function showSnapshot(snapshot) {
        counts = snapshot
        rules = snapshot.rules
        name.text = snapshot.title
        url.text = snapshot.url
    }

    // The rest of a question about removing something that rules may be limited to.
    function rulesNote(count) {
        return !count ? "" : count === 1 ? " 1 rule that applies only there is removed too." : " " + count + " rules that apply only there are removed too."
    }

    function finish() { committed = true; close() }

    function submit() {
        if (!open || busy || blocked) return
        error.text = ""
        if (remote && !feed) {
            const title = name.text.trim()
            if (!removing && !title) { error.text = "Enter a category name."; return }
            if (!removing && title === remote.title) { finish(); return }
            busy = true
            App.changeRemoteFolder(itemId, remote.stream, removing ? "" : title, removing)
            return
        }
        if (remote) {
            const rename = name.text.trim() !== remote.title
            const move = category.text.trim() !== remote.category
            if (!removing && !rename && !move) { finish(); return }
            if (!removing && rename && !name.text.trim()) {
                error.text = "Enter a non-empty name."
                return
            }
            if (!removing && move && !category.text.trim() && !remote.defaultCategory) {
                error.text = "Enter a category name."
                return
            }
            busy = true
            // An empty category moves a FreshRSS feed to the account's default category.
            App.changeRemoteFeed(itemId, remote.stream, rename ? name.text : "", move ? category.text.trim() : null, removing ? counts : {})
            return
        }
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
            if (dlg.removing && dlg.remote && dlg.feed) {
                // Show what a confirmation would now remove.
                const latest = App.removalCounts(dlg.itemId)
                if (latest.articles === undefined) { App.toast(message); dlg.close(); return }
                if (latest.token !== dlg.counts.token) dlg.showSnapshot(latest)
            }
            error.text = message
            if (dlg.removing) confirm.forceActiveFocus()
            else if (dlg.remote) name.focusInput()
            else url.focusInput()
        }
    }

    component Caption: Text {
        width: parent.width
        textFormat: Text.PlainText
        color: dlg.bodyColor
        font.family: Style.desktop.uiFamily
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
        text: !visible ? "" : question + (dlg.blocked ? "" : dlg.rulesNote(dlg.rules))
        readonly property string question: dlg.feed
            ? (dlg.remote ? "Unsubscribe on " + dlg.remote.accountName + " and delete local copies of "
                          : "Permanently delete this subscription and ") + dlg.counts.articles
                + (dlg.counts.articles === 1 ? " article" : " articles") + " (" + dlg.counts.starred + " starred)?"
            : dlg.blocked && !dlg.remote.feeds ? dlg.remote.provider
                            + " needs at least one category. Create another before removing this one."
            : dlg.blocked ? dlg.remote.provider + " would delete "
                            + (dlg.remote.feeds === 1 ? "its feed" : "its " + dlg.remote.feeds + " feeds")
                            + " and their articles, including starred ones, with this category. Move or unsubscribe "
                            + (dlg.remote.feeds === 1 ? "it" : "them") + " first."
            : dlg.remote && dlg.remote.removalDeletesFeeds ? "Delete this empty category on " + dlg.remote.accountName + "?"
            : dlg.remote ? "Delete this category on " + dlg.remote.accountName + "? "
                           + (dlg.remote.feeds === 1 ? "Its feed moves" : "Its " + dlg.remote.feeds + " feeds move")
                           + " to the default category. No articles are deleted."
            : "Its feeds and subfolders will move up one level."
    }
    TextField {
        id: name
        objectName: "subscriptionTitle"
        visible: !dlg.removing
        enabled: !dlg.busy && (!dlg.remote || dlg.remote.canRename)
        width: parent.width
        height: Style.fit(32)
        placeholder: dlg.feed ? "Title (optional)" : dlg.remote ? "Category name" : "Folder name"
        onTextChanged: error.text = ""
        onAccepted: dlg.submit()
    }
    TextField {
        id: url
        objectName: "subscriptionUrl"
        visible: dlg.feed && !dlg.removing && !dlg.remote
        enabled: !dlg.busy
        width: parent.width
        height: Style.fit(32)
        placeholder: "Direct feed URL"
        onTextChanged: error.text = ""
        onAccepted: dlg.submit()
    }
    Caption {
        visible: !!dlg.remote && !dlg.removing
        text: !dlg.remote ? "" : dlg.feed
            ? "Change the feed address in " + dlg.remote.provider + ". Enter an existing or new category for "
              + dlg.remote.accountName + (dlg.remote.defaultCategory ? ", or leave it empty for the default category." : ".")
            : "Renames the category on " + dlg.remote.accountName + " for all its feeds."
    }
    TextField {
        id: category
        objectName: "subscriptionCategory"
        visible: !!dlg.remote && dlg.remote.canMove === true && !dlg.removing
        enabled: !dlg.busy
        width: parent.width
        height: Style.fit(32)
        placeholder: "Category"
        onAccepted: dlg.submit()
    }
    Caption { id: label; visible: !dlg.removing && !dlg.remote; text: "Destination folder" }
    ListView {
        id: folders
        visible: !dlg.removing && !dlg.remote
        enabled: !dlg.busy
        activeFocusOnTab: true
        width: parent.width
        readonly property int rowHeight: Style.fit(28)
        readonly property real room: dlg.maxBodyHeight - name.height - (url.visible ? url.height : 0)
                                     - label.height - 4 * dlg.bodySpacing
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
    Caption { visible: dlg.busy; text: dlg.remote ? "Saving…" : "Checking feed…" }
    Dialog.Feedback { id: error; font.pixelSize: Style.px(12) }
    buttons: [
        Dialog.Action { id: cancel; glyph: "Cancel"; label: "Cancel (Esc)"; onClicked: dlg.close() },
        Dialog.Action {
            id: confirm
            objectName: "removalConfirm"
            glyph: dlg.removing ? "Remove" : "Save"
            label: dlg.removing ? "Remove (Enter)" : "Save (Enter)"
            active: true
            enabled: !dlg.busy && !dlg.blocked
            onClicked: dlg.submit()
        }
    ]
}
