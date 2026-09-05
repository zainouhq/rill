import QtQuick
import Rill

Dialog {
    id: dlg
    property int accountId: 0                    // > 0 → re-login mode
    property bool busy: false
    title: accountId > 0 ? "Sign in again" : "Add FreshRSS account"
    onOpened: {
        busy = false
        if (accountId > 0) { const d = App.accountDetails(accountId); name.text = d.name; server.text = d.endpoint; email.text = d.username; password.text = ""; password.focusInput() }
        else { name.text = ""; server.text = "https://"; email.text = ""; password.text = ""; server.focusInput() }
    }
    function submit() {
        if (busy || !password.text) return
        busy = true
        if (accountId > 0) App.reloginAccount(accountId, password.text)
        else App.addFreshRssAccount(name.text, server.text, email.text, password.text)
    }
    Connections {
        target: App
        function onAccountSetupSucceeded(id) { if (dlg.open) { dlg.busy = false; password.text = ""; dlg.close() } }
        function onAccountSetupFailed(message) { if (dlg.open) { dlg.busy = false; error.text = message } }
    }
    Connections {
        target: dlg
        function onClosed() { password.text = "" }
    }
    TextField { id: name; width: parent.width; placeholder: "Account name"; enabled: dlg.accountId === 0; onAccepted: dlg.submit() }
    TextField { id: server; width: parent.width; placeholder: "Server URL, e.g. https://rss.example.com"; enabled: dlg.accountId === 0; onAccepted: dlg.submit() }
    TextField { id: email; width: parent.width; placeholder: "Username or email"; enabled: dlg.accountId === 0; onAccepted: dlg.submit() }
    TextField { id: password; width: parent.width; placeholder: "API password"; echoMode: TextInput.Password; onAccepted: dlg.submit() }
    Text { id: error; width: parent.width; text: ""; color: Theme.red; font.family: Theme.fontFamily; font.pixelSize: 11; wrapMode: Text.WordWrap; visible: text !== "" }
    Text { width: parent.width; text: "Uses the Google Reader compatible API. Enable it in FreshRSS under Authentication and set an API password."; color: Theme.darkForeground; font.family: Theme.fontFamily; font.pixelSize: 11; wrapMode: Text.WordWrap }
    Row {
        spacing: 8; anchors.right: parent.right
        ToolButton { glyph: Icons.close; label: "Cancel (Esc)"; onClicked: dlg.close() }
        ToolButton { glyph: dlg.busy ? Icons.refresh : Icons.check; label: dlg.busy ? "Signing in…" : "Sign in (Enter)"; active: true; enabled: !dlg.busy; onClicked: dlg.submit() }
    }
}
