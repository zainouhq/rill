import QtQuick
import Rill

AccountDialog {
    id: dlg
    provider: "freshrss"
    onClearSecret: password.text = ""
    title: duplicateId ? "This account is already connected" : accountId > 0 ? "Sign in again" : "Add FreshRSS account"
    onOpened: {
        error.text = ""; password.text = ""
        if (accountId > 0) {
            const d = App.accountDetails(accountId)
            if (!d.id) { App.toast("That account no longer exists"); dlg.close(); return }
            name.text = d.name; server.text = d.endpoint; email.text = d.username; password.focusInput()
        }
        else { name.text = ""; server.text = "https://"; email.text = ""; server.focusInput() }
    }
    function showError(message) {
        error.text = message
        password.focusInput()
        reveal(error)
    }
    function submit() {
        if (!dlg.open || duplicateId || busy) return
        if (!password.text) { showError("Enter your API password."); return }
        busy = true; error.text = ""
        if (accountId > 0) App.reloginAccount(accountId, password.text)
        else App.addFreshRssAccount(name.text, server.text, email.text, password.text)
    }
    function finish(ok, message) {
        if (!dlg.open || !busy) return
        busy = false
        if (ok) { password.text = ""; dlg.close() } else showError(message)
    }
    Connections {
        target: App
        function onAccountSetupSucceeded(id) { dlg.finish(true, "") }
        function onAccountSetupFailed(message) { dlg.finish(false, message) }
    }
    Connections {
        target: dlg
        function onClosed() { App.cancelFreshRssSetup(); dlg.busy = false; password.text = "" }
    }
    TextField { visible: !dlg.duplicateId; id: name; width: parent.width; placeholder: "Account name"; enabled: !dlg.busy && !dlg.accountId; onAccepted: dlg.submit() }
    TextField { visible: !dlg.duplicateId; id: server; width: parent.width; placeholder: "Server URL, e.g. https://rss.example.com"; enabled: !dlg.busy && !dlg.accountId; onAccepted: dlg.submit() }
    TextField { visible: !dlg.duplicateId; id: email; width: parent.width; placeholder: "Username or email"; enabled: !dlg.busy && !dlg.accountId; onAccepted: dlg.submit() }
    TextField { visible: !dlg.duplicateId; id: password; width: parent.width; placeholder: "API password"; echoMode: TextInput.Password; onAccepted: dlg.submit(); onTextChanged: error.text = "" }
    Dialog.Feedback { id: error }
    Text { visible: !dlg.duplicateId; width: parent.width; text: "Uses the Google Reader compatible API. Enable it in FreshRSS under Authentication and set an API password."; color: dlg.hintColor; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(11); wrapMode: Text.WordWrap }
    buttons: [
        Dialog.Action { visible: !dlg.duplicateId; glyph: dlg.busy ? "Signing in…" : "Sign in"; label: dlg.busy ? "Signing in…" : "Sign in (Enter)"; active: true; enabled: !dlg.busy; onClicked: dlg.submit() }
    ]
}
