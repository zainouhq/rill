import QtQuick
import Rill

Dialog {
    id: dlg
    required property string provider
    property var accountId: 0
    property var duplicateId: 0
    property bool busy: false
    property Item correction
    property string feedback: ""
    property bool isError: true

    function showFeedback(message, field, error = true) {
        correction = field
        isError = error
        feedback = message
        field.focusInput()
        reveal(field)
    }
    footerMessage: Dialog.Feedback {
        text: dlg.busy ? "Signing in…" : dlg.feedback
        isError: !dlg.busy && dlg.isError
        Accessible.role: Accessible.StaticText
        Accessible.name: text
        onTextChanged: if (text) Accessible.announce(text, Accessible.Polite)
    }
    signal viewAccount(var id)
    signal clearSecret()

    Connections {
        target: App
        function onAccountAlreadyConnected(kind, id) {
            if (kind !== dlg.provider || !dlg.open || !dlg.busy) return
            dlg.busy = false
            dlg.clearSecret()
            dlg.duplicateId = id
            view.forceActiveFocus()
        }
    }
    Connections {
        target: dlg
        function onOpened() { dlg.duplicateId = 0; dlg.feedback = "" }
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
        onClicked: { dlg.accountId = dlg.duplicateId; dlg.duplicateId = 0; dlg.show() }
    }
    buttons: [
        Dialog.Action { glyph: "Cancel"; label: "Cancel (Esc)"; onClicked: dlg.close() }
    ]
}
