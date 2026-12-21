import QtQuick
import QtQuick.Controls.Basic as Controls
import Rill

Dialog {
    id: dlg
    property bool busy: false
    property var choices: []
    property string forwardedUrl: ""
    property bool otherModalVisible: false
    readonly property bool occupied: open || visible || otherModalVisible
    readonly property var pendingRequests: []
    onOccupiedChanged: if (!occupied) Qt.callLater(showNextRequest)

    // A desktop launch is a separate request. Wait through any modal fade-out
    // and finish restoring pane focus before showing the next subscription.
    function showNextRequest() {
        if (occupied || !pendingRequests.length) return
        show()
        const request = pendingRequests.shift()
        url.text = request.displayUrl
        // Keep credentials for submission and retry only until the first edit.
        forwardedUrl = request.address
        // With several destinations, let the user pick one before anything is added.
        if (destination.count <= 1) submit()
    }

    title: "Add subscription"
    onOpened: { reset(); destination.model = App.subscriptionAccounts(); destination.currentIndex = 0; url.text = ""; name.text = ""; url.focusInput() }
    onClosed: reset()

    function reset() {
        if (busy) App.cancelFeedDiscovery()
        busy = false
        forwardedUrl = ""
        choices = []
        error.text = ""
    }
    function submit() {
        if (!open || busy || !url.text.trim()) return
        const choice = choices[feeds.currentIndex]
        busy = true
        error.text = ""
        App.addFeed(choice ? choice.url : (forwardedUrl || url.text.trim()), name.text.trim(), !!choice, choice ? choice.title : "", destination.currentValue)
    }
    Connections {
        target: App
        function onSubscriptionRequested(address, displayUrl) {
            dlg.pendingRequests.push({address, displayUrl})
            dlg.showNextRequest()
        }
        function onFeedChoicesReady(items) {
            if (!dlg.busy) return
            dlg.busy = false
            dlg.choices = items
            feeds.currentIndex = 0
            feeds.forceActiveFocus()
        }
        function onFeedSubscriptionFailed(message) {
            if (!dlg.busy) return
            dlg.busy = false
            error.text = message
            if (feeds.visible) { feeds.forceActiveFocus(); feeds.positionViewAtIndex(feeds.currentIndex, ListView.Contain) }
            else url.focusInput()
        }
        function onFeedSubscribed(accountId, notice) {
            if (!dlg.busy) return
            dlg.busy = false
            dlg.close()
            App.toast(notice || "Subscribed")
        }
    }

    Controls.ComboBox {
        id: destination
        objectName: "subscriptionAccount"
        width: parent.width
        visible: count > 1
        enabled: !dlg.busy
        textRole: "name"
        valueRole: "id"
        displayText: "Add to " + currentText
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
        onActivated: error.text = ""
        // Enter submits like the other fields. In the open list it picks the
        // highlighted account, which the chooser applies on key release.
        Keys.onReturnPressed: event => { if (popup.visible) event.accepted = false; else if (!event.isAutoRepeat) dlg.submit() }
        Keys.onEnterPressed: event => { if (popup.visible) event.accepted = false; else if (!event.isAutoRepeat) dlg.submit() }
    }
    TextField {
        id: url
        width: parent.width
        placeholder: "Website or feed URL"
        onAccepted: dlg.submit()
        onTextChanged: dlg.reset()
    }
    TextField { id: name; width: parent.width; placeholder: "Title (optional)"; enabled: !dlg.busy; onAccepted: dlg.submit() }
    Text {
        id: hint
        width: parent.width
        visible: !error.visible && (dlg.busy || feeds.visible)
        text: dlg.busy ? "Checking feed…" : "Feed " + (feeds.currentIndex + 1) + " of " + feeds.count + " · Enter to subscribe"
        font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(12)
        color: Theme.foreground
        wrapMode: Text.WordWrap
    }
    ListView {
        id: feeds
        objectName: "feedChoices"
        width: parent.width
        // Fit whole rows between the inputs and actions. The list scrolls
        // independently so an arrow-key selection stays visible at large sizes.
        readonly property int rowHeight: Style.fit(42)
        readonly property real room: dlg.maxBodyHeight - (destination.visible ? destination.height + dlg.bodySpacing : 0) - url.height - name.height - actions.height
                                     - (error.visible ? error.height : hint.height) - 4 * dlg.bodySpacing
        height: rowHeight * Math.min(count, 4, Math.max(1, Math.floor(room / rowHeight)))
        onCurrentIndexChanged: error.text = ""
        visible: count > 0
        enabled: !dlg.busy
        activeFocusOnTab: true
        clip: true
        model: dlg.choices
        boundsBehavior: Flickable.StopAtBounds
        keyNavigationWraps: true
        highlightMoveDuration: Style.d(Style.selectionMove)
        Keys.onReturnPressed: event => { if (!event.isAutoRepeat) dlg.submit() }
        Keys.onEnterPressed: event => { if (!event.isAutoRepeat) dlg.submit() }
        delegate: Rectangle {
            id: row
            required property int index
            required property var modelData
            width: feeds.width
            height: feeds.rowHeight
            color: ListView.isCurrentItem ? Theme.selection : hover.hovered ? Theme.lighterBackground : Theme.darkerBackground
            border.color: ListView.isCurrentItem && feeds.activeFocus ? Theme.accent : "transparent"
            Column {
                anchors { left: parent.left; right: parent.right; verticalCenter: parent.verticalCenter; margins: 8 }
                Text {
                    width: parent.width
                    text: row.modelData.title || row.modelData.displayUrl
                    textFormat: Text.PlainText
                    color: Theme.brightForeground
                    font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(13)
                    elide: row.modelData.title ? Text.ElideRight : Text.ElideMiddle
                }
                Text {
                    width: parent.width
                    visible: row.modelData.title !== ""
                    text: row.modelData.displayUrl
                    textFormat: Text.PlainText
                    color: Theme.foreground
                    font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(11)
                    elide: Text.ElideMiddle
                }
            }
            HoverHandler { id: hover }
            TapHandler { onTapped: { feeds.currentIndex = row.index; feeds.forceActiveFocus() } }
        }
    }
    Text {
        id: error
        width: parent.width; visible: text !== ""
        color: Theme.red; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(11)
        textFormat: Text.PlainText; wrapMode: Text.WordWrap
    }
    Row {
        id: actions
        spacing: 8; anchors.right: parent.right
        Dialog.Action { glyph: "Cancel"; label: "Cancel (Esc)"; onClicked: dlg.close() }
        Dialog.Action {
            glyph: dlg.busy ? "Checking…" : "Subscribe"
            label: "Add (Enter)"; active: true
            enabled: !dlg.busy && url.text.trim() !== ""
            onClicked: dlg.submit()
        }
    }
}
