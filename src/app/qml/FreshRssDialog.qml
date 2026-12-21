import QtQuick
import Rill

Dialog {
    id: dlg
    property int accountId: 0                    // > 0 → re-login mode
    property bool busy: false                    // a sign-in request is in flight; stays set across close/reopen until it answers
    property int session: 0                      // bumped on every open: a result only lands in the session that sent it
    property int requestSession: -1
    title: accountId > 0 ? "Sign in again" : "Add FreshRSS account"
    onOpened: {
        session++; error.text = ""; password.text = ""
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
        if (!dlg.open || busy) return
        if (!password.text) { showError("Enter your API password."); return }
        busy = true; error.text = ""; requestSession = session
        if (accountId > 0) App.reloginAccount(accountId, password.text)
        else App.addFreshRssAccount(name.text, server.text, email.text, password.text)
    }
    function finish(ok, message) {
        busy = false
        if (!dlg.open || requestSession !== session) return     // stale: cancelled, or answering an earlier open
        if (ok) { password.text = ""; dlg.close() } else showError(message)
    }
    Connections {
        target: App
        function onAccountSetupSucceeded(id) { dlg.finish(true, "") }
        function onAccountSetupFailed(message) { dlg.finish(false, message) }
    }
    Connections {
        target: dlg
        function onClosed() { password.text = "" }
    }
    TextField { id: name; width: parent.width; placeholder: "Account name"; enabled: dlg.accountId === 0; onAccepted: dlg.submit() }
    TextField { id: server; width: parent.width; placeholder: "Server URL, e.g. https://rss.example.com"; enabled: dlg.accountId === 0; onAccepted: dlg.submit() }
    TextField { id: email; width: parent.width; placeholder: "Username or email"; enabled: dlg.accountId === 0; onAccepted: dlg.submit() }
    TextField { id: password; width: parent.width; placeholder: "API password"; echoMode: TextInput.Password; onAccepted: dlg.submit(); onTextChanged: error.text = "" }
    Text { id: error; width: parent.width; text: ""; textFormat: Text.PlainText; color: Theme.red; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(11); wrapMode: Text.WordWrap; visible: text !== "" }
    Text { width: parent.width; text: "Uses the Google Reader compatible API. Enable it in FreshRSS under Authentication and set an API password."; color: Theme.darkForeground; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(11); wrapMode: Text.WordWrap }
    buttons: [
        Dialog.Action { glyph: "Cancel"; label: "Cancel (Esc)"; onClicked: dlg.close() },
        Dialog.Action { glyph: dlg.busy ? "Signing in…" : "Sign in"; label: dlg.busy ? "Signing in…" : "Sign in (Enter)"; active: true; enabled: !dlg.busy; onClicked: dlg.submit() }
    ]
}
