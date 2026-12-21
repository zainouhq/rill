import QtQuick
import Rill

AccountDialog {
    id: dlg
    provider: "miniflux"
    onClearSecret: key.text = ""
    property bool testing: false
    title: duplicateId ? "This account is already connected" : accountId ? "Sign in to Miniflux again" : "Add Miniflux account"
    onOpened: {
        if (busy) { App.cancelMinifluxSetup(); busy = false }
        const account = accountId ? App.accountDetails(accountId) : null
        if (accountId && account.kind !== "miniflux") { dlg.close(); return }
        name.text = account ? account.name : ""
        server.text = account ? account.endpoint : "https://"
        key.text = ""
        if (account) key.focusInput()
        else server.focusInput()
    }
    onClosed: {
        App.cancelMinifluxSetup()
        busy = false
        key.text = ""
    }
    function submit(testOnly) {
        if (!open || duplicateId || busy) return
        if (!key.text) { showFeedback("Enter your Miniflux API key.", key); return }
        busy = true
        testing = testOnly
        dlg.feedback = ""
        App.setupMiniflux(accountId, name.text, server.text, key.text, testOnly)
    }
    Connections {
        target: App
        function onMinifluxSetupFinished(error, serverField) {
            if (!dlg.open || !dlg.busy) return
            dlg.busy = false
            if (!error && !dlg.testing) { dlg.close(); return }
            dlg.showFeedback(error || "Connected. Press Enter to save.",
                             serverField && !dlg.accountId ? server : key, !!error)
        }
    }
    TextField { visible: !dlg.duplicateId; id: name; width: parent.width; placeholder: "Account name"; enabled: !dlg.accountId && !dlg.busy; onAccepted: server.focusInput() }
    TextField {
        id: server
        visible: !dlg.duplicateId
        feedback: dlg.correction === server ? dlg.feedback : ""
        width: parent.width
        placeholder: "Server URL"
        enabled: !dlg.accountId && !dlg.busy
        onAccepted: key.text ? dlg.submit(false) : key.focusInput()
        onTextChanged: dlg.feedback = ""
    }
    TextField {
        visible: !dlg.duplicateId
        id: key
        feedback: dlg.correction === key ? dlg.feedback : ""
        width: parent.width
        placeholder: "API key"
        echoMode: TextInput.Password
        enabled: !dlg.busy
        onAccepted: dlg.submit(false)
        onTextChanged: dlg.feedback = ""
    }
    Text {
        visible: !dlg.duplicateId
        width: parent.width
        text: "Create an API key in Miniflux Settings. Rill saves it in your system keyring."
        color: dlg.hintColor
        font.family: Style.desktop.uiFamily
        font.pixelSize: Style.px(11)
        wrapMode: Text.Wrap
    }
    buttons: [
        Dialog.Action { visible: !dlg.duplicateId; glyph: "Test"; label: "Test connection"; enabled: !dlg.busy && !!key.text; onClicked: dlg.submit(true) },
        Dialog.Action { visible: !dlg.duplicateId; glyph: "Save"; label: "Save (Enter)"; active: true; enabled: !dlg.busy && !!key.text; onClicked: dlg.submit(false) }
    ]
}
