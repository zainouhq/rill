import QtQuick
import Rill

AccountDialog {
    id: dlg
    provider: "miniflux"
    onClearSecret: key.text = ""
    property bool testing: false
    title: duplicateId ? "This account is already connected" : accountId ? "Sign in to Miniflux again" : "Add Miniflux account"
    onOpened: {
        const account = accountId ? App.accountDetails(accountId) : null
        if (accountId && account.kind !== "miniflux") { dlg.close(); return }
        name.text = account ? account.name : ""
        server.text = account ? account.endpoint : "https://"
        key.text = ""
        message.text = ""
        if (account) key.focusInput()
        else server.focusInput()
    }
    onClosed: {
        App.cancelMinifluxSetup()
        busy = false
        key.text = ""
    }
    function submit(testOnly) {
        if (!open || duplicateId || busy || !key.text) return
        busy = true
        testing = testOnly
        message.text = ""
        App.setupMiniflux(accountId, name.text, server.text, key.text, testOnly)
    }
    Connections {
        target: App
        function onMinifluxSetupFinished(error) {
            if (!dlg.open || !dlg.busy) return
            dlg.busy = false
            if (!error && !dlg.testing) { dlg.close(); return }
            key.focusInput()
            message.text = error || "Connected. Press Enter to save."
            message.isError = !!error
            dlg.reveal(message)
        }
    }
    TextField { visible: !dlg.duplicateId; id: name; width: parent.width; placeholder: "Account name"; enabled: !dlg.accountId && !dlg.busy; onAccepted: server.focusInput() }
    TextField { visible: !dlg.duplicateId; id: server; width: parent.width; placeholder: "Server URL"; enabled: !dlg.accountId && !dlg.busy; onAccepted: key.focusInput(); onTextChanged: message.text = "" }
    TextField {
        visible: !dlg.duplicateId
        id: key
        width: parent.width
        placeholder: "API key"
        echoMode: TextInput.Password
        enabled: !dlg.busy
        onAccepted: dlg.submit(false)
        onTextChanged: message.text = ""
    }
    Dialog.Feedback { id: message }
    Text {
        visible: !dlg.duplicateId
        width: parent.width
        text: dlg.busy ? "Connecting…" : "Create an API key in Miniflux Settings. Rill saves it in your system keyring."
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
