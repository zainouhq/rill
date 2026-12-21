import QtQuick
import Rill

Dialog {
    id: dlg
    property var accountId: 0
    property bool busy: false
    property bool testing: false
    title: accountId ? "Sign in to Miniflux again" : "Add Miniflux account"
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
        if (!open || busy || !key.text) return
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
            message.color = error ? Theme.red : Theme.foreground
        }
    }
    TextField { id: name; width: parent.width; placeholder: "Account name"; enabled: !dlg.accountId && !dlg.busy; onAccepted: server.focusInput() }
    TextField { id: server; width: parent.width; placeholder: "Server URL"; enabled: !dlg.accountId && !dlg.busy; onAccepted: key.focusInput(); onTextChanged: message.text = "" }
    TextField {
        id: key
        width: parent.width
        placeholder: "API key"
        echoMode: TextInput.Password
        enabled: !dlg.busy
        onAccepted: dlg.submit(false)
        onTextChanged: message.text = ""
    }
    Text {
        id: message
        width: parent.width
        visible: text !== ""
        textFormat: Text.PlainText
        font.family: Theme.fontFamily
        font.pixelSize: Style.px(11)
        wrapMode: Text.Wrap
    }
    Text {
        width: parent.width
        text: dlg.busy ? "Connecting…" : "Create an API key in Miniflux Settings. Rill saves it in your system keyring."
        color: Theme.darkForeground
        font.family: Theme.fontFamily
        font.pixelSize: Style.px(11)
        wrapMode: Text.Wrap
    }
    Row {
        spacing: 8
        anchors.right: parent.right
        ToolButton { iconSource: Icons.close; label: "Cancel (Esc)"; onClicked: dlg.close() }
        ToolButton { iconSource: Icons.link; label: "Test connection"; enabled: !dlg.busy && !!key.text; onClicked: dlg.submit(true) }
        ToolButton { iconSource: Icons.check; label: "Save (Enter)"; active: true; enabled: !dlg.busy && !!key.text; onClicked: dlg.submit(false) }
    }
}
