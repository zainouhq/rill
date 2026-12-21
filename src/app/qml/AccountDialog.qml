pragma ComponentBehavior: Bound
import QtQuick
import Rill

Dialog {
    id: dlg
    required property string provider
    readonly property bool fresh: provider === "freshrss"
    readonly property string service: fresh ? "FreshRSS" : "Miniflux"
    property var accountId: 0
    property var duplicateId: 0
    property bool busy: false
    property bool tested: false
    property Item correction
    property string feedback: ""
    signal viewAccount(var id)
    signal back()
    signal saved(var id)

    title: duplicateId ? "This account is already connected" : accountId ? "Sign in to " + service + " again" : "Connect " + service

    onOpened: {
        duplicateId = 0
        invalidate()
        const account = accountId ? App.accountDetails(accountId) : null
        if (accountId && !account.id) { App.toast("That account no longer exists"); close(); return }
        name.text = account ? account.name : ""
        server.text = account ? account.endpoint : "https://"
        username.text = account && fresh ? account.username : ""
        secret.text = ""
        if (account) secret.focusInput()
        else server.focusInput()
    }
    onClosed: {
        if (fresh) App.cancelFreshRssSetup()
        else App.cancelMinifluxSetup()
        busy = false
        secret.text = ""
        invalidate()
    }
    function invalidate() {
        tested = false
        feedback = ""
    }
    function submit() {
        if (!open || duplicateId || busy) return
        if (!secret.text) { result(fresh ? "Enter your API password." : "Enter your Miniflux API key.", secret); return }
        if (fresh && !accountId && !username.text.trim()) { result("Enter your FreshRSS username or email.", username); return }
        busy = true
        feedback = ""
        if (!fresh) App.setupMiniflux(accountId, name.text, server.text, secret.text, !accountId && !tested)
        else if (accountId) App.reloginAccount(accountId, secret.text)
        else App.addFreshRssAccount(name.text, server.text, username.text, secret.text, !tested)
    }
    function result(error, field) {
        if (error && busy) secret.text = ""
        busy = false
        tested = !error
        correction = field
        feedback = error || "Connected. Press Enter to save."
        field.focusInput()
        reveal(field)
    }
    Connections {
        target: App
        function onFreshRssTestSucceeded() {
            if (dlg.open && dlg.busy && dlg.fresh) dlg.result("", secret)
        }
        function onAccountSetupFailed(message, serverField) {
            if (dlg.open && dlg.busy && dlg.fresh) dlg.result(message, serverField && !dlg.accountId ? server : secret)
        }
        function onMinifluxSetupFinished(error, serverField) {
            if (!dlg.open || !dlg.busy || dlg.fresh) return
            if (error || (!dlg.accountId && !dlg.tested)) dlg.result(error, serverField && !dlg.accountId ? server : secret)
        }
        function onAccountSetupSucceeded(id) {
            if (!dlg.open || !dlg.busy || (!dlg.accountId && !dlg.tested)) return
            dlg.close()
            dlg.saved(id)
        }
        function onAccountAlreadyConnected(kind, id) {
            if (kind !== dlg.provider || !dlg.open || !dlg.busy) return
            dlg.busy = false
            secret.text = ""
            dlg.duplicateId = id
            view.forceActiveFocus()
            dlg.reveal(view)
        }
    }

    Text {
        visible: !!dlg.duplicateId
        width: parent.width
        text: dlg.duplicateId ? App.accountDetails(dlg.duplicateId).name || "" : ""
        textFormat: Text.PlainText
        color: dlg.bodyColor
        font: Style.desktop.title.font
        wrapMode: Text.Wrap
    }
    Dialog.Action {
        id: view
        visible: !!dlg.duplicateId
        width: parent.width
        glyph: "View account"
        label: glyph
        onClicked: { dlg.close(); dlg.viewAccount(dlg.duplicateId) }
    }
    Dialog.Action {
        visible: !!dlg.duplicateId
        width: parent.width
        glyph: "Sign in again"
        label: glyph
        onClicked: { dlg.accountId = dlg.duplicateId; dlg.show() }
    }

    component Hint: Text {
        visible: !dlg.duplicateId
        width: parent.width
        color: dlg.hintColor
        font.family: Style.desktop.uiFamily
        font.pixelSize: Style.px(11)
        wrapMode: Text.Wrap
    }
    component Field: TextField {
        visible: !dlg.duplicateId
        width: parent.width
        enabled: !dlg.busy && !dlg.accountId
        feedback: dlg.correction === this ? dlg.feedback : ""
        onTextChanged: dlg.invalidate()
        onAccepted: dlg.submit()
    }
    Field { id: name; placeholder: "Account name" }
    Hint { text: "Server URL including any subdirectory, e.g. https://rss.example.org/" + dlg.provider }
    Field { id: server; placeholder: "Server URL" }
    Field { id: username; visible: dlg.fresh && !dlg.duplicateId; placeholder: "Username or email" }
    Hint {
        text: dlg.fresh
              ? "In FreshRSS Settings → Authentication, enable API access. In Profile, set a separate API password. Do not use your website password."
              : "In Miniflux Settings → API Keys, create a key for Rill. Copy it now and paste it below."
    }
    Field {
        id: secret
        placeholder: dlg.fresh ? "API password" : "API key"
        echoMode: TextInput.Password
        enabled: !dlg.busy
    }
    Hint {
        text: "Rill stores feeds and articles locally and syncs read status and stars both ways. "
              + (dlg.fresh ? "Rill saves the login token only, never your password." : "Rill saves the API key in your system keyring.")
    }
    footerMessage: Dialog.Feedback {
        text: dlg.busy ? (dlg.accountId ? "Signing in…" : dlg.tested ? "Saving…" : "Testing connection…") : dlg.feedback
        isError: !dlg.busy && !dlg.tested
        Accessible.role: Accessible.StaticText
        Accessible.name: text
        onTextChanged: if (text) Accessible.announce(text, Accessible.Polite)
    }
    buttons: [
        Dialog.Action { glyph: "Cancel"; label: "Cancel (Esc)"; onClicked: dlg.close() },
        Dialog.Action { visible: !dlg.accountId; glyph: "Back"; label: glyph; onClicked: { dlg.close(); dlg.back() } },
        Dialog.Action {
            visible: !dlg.duplicateId
            glyph: dlg.accountId ? "Sign in" : dlg.tested ? "Save" : "Test"
            label: dlg.accountId ? "Sign in (Enter)" : dlg.tested ? "Save (Enter)" : "Test connection"
            active: true
            enabled: !dlg.busy
            onClicked: dlg.submit()
        }
    ]
}
