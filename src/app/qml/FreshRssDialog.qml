import QtQuick
import Rill

AccountDialog {
    id: dlg
    provider: "freshrss"
    onClearSecret: password.text = ""
    title: duplicateId ? "This account is already connected" : accountId > 0 ? "Sign in again" : "Add FreshRSS account"
    onOpened: {
        if (busy) { App.cancelFreshRssSetup(); busy = false }
        password.text = ""
        if (accountId > 0) {
            const d = App.accountDetails(accountId)
            if (!d.id) { App.toast("That account no longer exists"); dlg.close(); return }
            name.text = d.name; server.text = d.endpoint; email.text = d.username; password.focusInput()
        }
        else { name.text = ""; server.text = "https://"; email.text = ""; server.focusInput() }
    }
    function submit() {
        if (!dlg.open || duplicateId || busy) return
        if (!password.text) { showFeedback("Enter your API password.", password); return }
        if (!accountId && !email.text.trim()) { showFeedback("Enter your FreshRSS username or email.", email); return }
        feedback = ""; busy = true
        if (accountId > 0) App.reloginAccount(accountId, password.text)
        else App.addFreshRssAccount(name.text, server.text, email.text, password.text)
    }
    function finish(ok, message, serverField) {
        if (!dlg.open || !busy) return
        busy = false
        if (ok) { password.text = ""; dlg.close() } else showFeedback(message, serverField && !accountId ? server : password)
    }
    Connections {
        target: App
        function onAccountSetupSucceeded(id) { dlg.finish(true, "", false) }
        function onAccountSetupFailed(message, serverField) { dlg.finish(false, message, serverField) }
    }
    Connections {
        target: dlg
        function onClosed() { App.cancelFreshRssSetup(); dlg.busy = false; password.text = "" }
    }
    TextField { visible: !dlg.duplicateId; id: name; width: parent.width; placeholder: "Account name"; enabled: !dlg.busy && !dlg.accountId; onAccepted: dlg.submit() }
    TextField {
        id: server
        visible: !dlg.duplicateId
        feedback: dlg.correction === server ? dlg.feedback : ""
        width: parent.width
        placeholder: "Server URL, e.g. https://rss.example.com"
        enabled: !dlg.busy && !dlg.accountId
        onTextChanged: dlg.feedback = ""
        onAccepted: dlg.submit()
    }
    TextField {
        id: email
        visible: !dlg.duplicateId
        feedback: dlg.correction === email ? dlg.feedback : ""
        width: parent.width
        placeholder: "Username or email"
        enabled: !dlg.busy && !dlg.accountId
        onTextChanged: dlg.feedback = ""
        onAccepted: dlg.submit()
    }
    TextField {
        id: password
        visible: !dlg.duplicateId
        feedback: dlg.correction === password ? dlg.feedback : ""
        width: parent.width
        placeholder: "API password"
        echoMode: TextInput.Password
        enabled: !dlg.busy
        onAccepted: dlg.submit()
        onTextChanged: dlg.feedback = ""
    }
    Text { visible: !dlg.duplicateId; width: parent.width; text: "Uses the Google Reader compatible API. Enable it in FreshRSS under Authentication and set an API password."; color: dlg.hintColor; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(11); wrapMode: Text.WordWrap }
    buttons: [
        Dialog.Action { visible: !dlg.duplicateId; glyph: "Sign in"; label: dlg.busy ? "Signing in…" : "Sign in (Enter)"; active: true; enabled: !dlg.busy; onClicked: dlg.submit() }
    ]
}
