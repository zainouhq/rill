pragma ComponentBehavior: Bound
import QtQuick
import Rill

// Connects Read Later to a WebDAV folder: the address and the sign-in, then what connecting would bring
// together, then the connection. Nothing is written before the last step. With `again` it asks only for a
// new password.
Dialog {
    id: dlg
    property bool again: false
    property bool busy: false
    property var preview: null               // what App.readLater.preview() found, until a field changes
    property Item correction
    property string feedback: ""
    property string advice: ""
    signal saved()

    title: again ? "Sign in to Read Later sync again" : preview ? "Connect Read Later?" : "Set up Read Later sync"
    closeOnOutsideClick: !busy

    onOpened: {
        invalidate()
        const status = App.readLater.status
        server.text = again ? status.endpoint : "https://"
        username.text = again ? status.username : ""
        secret.text = ""
        if (again) secret.focusInput()
        else server.focusInput()
    }
    onClosed: {
        App.readLater.cancelRequest()
        busy = false
        secret.text = ""
        invalidate()
    }
    function begin(signInAgain) { again = signInAgain; show() }
    function invalidate() { preview = null; feedback = ""; advice = "" }
    function submit() {
        if (!open || busy) return
        busy = true
        feedback = ""
        advice = ""
        if (again) App.readLater.signIn(secret.text)
        else if (preview) App.readLater.connectTo(preview.endpoint, username.text, secret.text)
        else App.readLater.preview(server.text, username.text, secret.text)
    }
    function edit() {
        invalidate()
        server.focusInput()
        scrollToTop()
    }
    function failed(error, what, field) {
        busy = false
        preview = null
        correction = field === "password" ? secret : field === "username" ? username : again ? secret : server
        advice = what
        feedback = error
        correction.focusInput()
        reveal(correction)
    }
    Connections {
        target: App.readLater
        enabled: dlg.open && dlg.busy
        function onPreviewReady(found) {
            if (dlg.again) return
            if (found.error) { dlg.failed(found.error, found.advice, found.field); return }
            dlg.busy = false
            dlg.preview = found
            connect.forceActiveFocus()
            dlg.scrollToTop()
        }
        function onConnectFinished(error, what, field) {
            if (dlg.again) return
            if (error) dlg.failed(error, what, field)
            else { dlg.busy = false; dlg.close(); dlg.saved() }
        }
        function onSignInFinished(error, what) {
            if (!dlg.again) return
            if (error) dlg.failed(error, what, "password")
            else { dlg.busy = false; dlg.close(); dlg.saved() }
        }
    }

    component Hint: Text {
        width: parent.width
        color: dlg.hintColor
        textFormat: Text.PlainText
        font.family: Style.desktop.uiFamily
        font.pixelSize: Style.px(11)
        wrapMode: Text.Wrap
    }
    component Field: TextField {
        visible: !dlg.preview
        width: parent.width
        enabled: !dlg.busy && !dlg.again
        feedback: dlg.correction === this && dlg.feedback ? dlg.feedback + " " + dlg.advice : ""
        onTextChanged: dlg.invalidate()
        onAccepted: dlg.submit()
    }
    Hint {
        visible: !dlg.again && !dlg.preview
        text: "The WebDAV address of a folder, for example https://cloud.example.org/remote.php/dav/files/me/Rill. Rill creates the last folder if it is missing. Use a folder for Rill alone."
    }
    Field { id: server; objectName: "syncAddress"; placeholder: "WebDAV address" }
    Field { id: username; objectName: "syncUser"; placeholder: "User name" }
    Field { id: secret; objectName: "syncPassword"; placeholder: "Password"; echoMode: TextInput.Password; enabled: !dlg.busy }
    Hint {
        visible: !dlg.preview
        text: (dlg.again ? "" : "Many servers let you create an app password for this. ") + "Rill keeps the password in the system keyring only."
    }
    Text {
        visible: !!dlg.preview
        width: parent.width
        text: dlg.preview ? username.text.trim() + " at " + dlg.preview.location : ""
        textFormat: Text.PlainText
        color: dlg.bodyColor
        font: Style.desktop.title.font
        wrapMode: Text.WrapAnywhere
    }
    Column {
        id: summary
        objectName: "syncPreview"
        visible: !!dlg.preview
        width: parent.width
        spacing: 8
        readonly property string text: dlg.preview ? dlg.preview.lines.join("\n") : ""
        Accessible.role: Accessible.StaticText
        Accessible.name: text
        onTextChanged: if (text) Accessible.announce(text, Accessible.Polite)
        Repeater {
            model: dlg.preview ? dlg.preview.lines : []
            Text {
                required property string modelData
                width: summary.width
                text: modelData
                textFormat: Text.PlainText
                color: dlg.bodyColor
                font.family: Style.desktop.uiFamily
                font.pixelSize: Style.px(13)
                wrapMode: Text.Wrap
            }
        }
    }
    Hint {
        visible: !!dlg.preview
        text: "Nothing has been written yet. Rill does not encrypt the files it puts there: whoever can read the folder can read your links, tags, highlights and notes."
    }
    footerMessage: Column {
        width: parent ? parent.width : 0
        spacing: 4
        Dialog.Feedback {
            objectName: "syncFeedback"
            text: !dlg.busy ? dlg.feedback : dlg.again ? "Signing in…" : dlg.preview ? "Connecting…" : "Looking at the location…"
            isError: !dlg.busy
            Accessible.role: Accessible.StaticText
            Accessible.name: text + (dlg.advice ? " " + dlg.advice : "")
            onTextChanged: if (text) Accessible.announce(Accessible.name, Accessible.Polite)
        }
        Dialog.Feedback { visible: !dlg.busy && text !== ""; text: dlg.advice; isError: false; Accessible.ignored: true }
    }
    buttons: [
        Dialog.Action { glyph: "Cancel"; label: "Cancel (Esc)"; onClicked: dlg.close() },
        Dialog.Action { visible: !!dlg.preview; enabled: !dlg.busy; glyph: "Back"; label: "Back to the address"; onClicked: dlg.edit() },
        Dialog.Action {
            id: connect
            objectName: "syncSubmit"
            glyph: dlg.again ? "Sign in" : dlg.preview ? "Connect" : "Preview"
            label: dlg.again ? "Sign in (Enter)" : dlg.preview ? "Connect (Enter)" : "Preview what connecting brings together"
            active: true
            enabled: !dlg.busy
            onClicked: dlg.submit()
        }
    ]
}
