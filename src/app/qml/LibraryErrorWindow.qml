import QtQuick
import QtQuick.Controls.Basic
import Rill

// Shown instead of Main when the library cannot be opened. App does not exist here, so use only
// Theme: Style and the shared controls read App.settings.
Window {
    id: win
    property string path: ""
    property string reason: ""
    property string kind: "unreadable"     // "newer" | "incompatible" | "unreadable"
    readonly property string fileName: path.split(/[\\/]/).pop()
    readonly property string explanation: kind === "newer"
        ? "This library was last opened by a newer version of Rill. Update Rill, then open it again."
        : kind === "incompatible"
        ? "This library comes from a version of Rill that this one can't read, such as a development build.\n\n"
          + "To start with a new library, move this file somewhere safe, along with any files beside it whose names "
          + "start with " + fileName + ". Then open Rill again."
        : "The file may be damaged, in use by another program or not accessible to you."
    readonly property int edge: 24
    readonly property int idealHeight: message.implicitHeight + closeButton.height + 16 + 2 * edge

    width: 520
    height: Math.min(idealHeight, Screen.desktopAvailableHeight || 600)
    minimumWidth: 320; minimumHeight: 240
    visible: true
    title: "Rill"
    color: Theme.background

    Shortcut { sequences: ["Escape", StandardKey.Close]; onActivated: win.close() }

    component Body: Text {
        width: parent.width
        color: Theme.foreground
        font.family: Theme.systemFontFamily
        font.pixelSize: 14
        wrapMode: Text.Wrap
        textFormat: Text.PlainText
    }

    Flickable {
        id: area
        anchors { fill: parent; margins: win.edge; bottomMargin: win.edge + closeButton.height + 16 }
        contentHeight: message.implicitHeight
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        Column {
            id: message
            width: area.width
            spacing: 12
            Body {
                text: "Rill can't open your library"
                color: Theme.brightForeground
                font.pixelSize: 20
                font.weight: Font.DemiBold
                Accessible.role: Accessible.Heading
            }
            Body { objectName: "libraryErrorText"; text: win.explanation }
            Body {
                objectName: "libraryErrorReason"
                visible: win.kind === "unreadable" && win.reason !== ""
                text: "Details: " + win.reason
            }
            TextEdit {
                objectName: "libraryErrorPath"
                width: parent.width
                text: win.path
                readOnly: true
                selectByMouse: true
                color: Theme.foreground
                selectionColor: Theme.selection
                font.family: Theme.fontFamily
                font.pixelSize: 13
                wrapMode: TextEdit.WrapAnywhere
                textFormat: TextEdit.PlainText
                Accessible.name: "Library file"
            }
            // Only a refused library is known to be untouched: other failures can come after the first write.
            Body { objectName: "libraryErrorSafe"; visible: win.kind !== "unreadable"; text: "Rill has not changed this file." }
        }
    }

    Button {
        id: closeButton
        objectName: "libraryErrorClose"
        anchors { right: parent.right; bottom: parent.bottom; margins: win.edge }
        text: "Close Rill"
        focus: true
        padding: 10
        leftPadding: 16; rightPadding: 16
        onClicked: win.close()
        Keys.onReturnPressed: win.close()
        Keys.onEnterPressed: win.close()
        contentItem: Text {
            text: closeButton.text
            color: Theme.brightForeground
            font.family: Theme.systemFontFamily
            font.pixelSize: 14
            horizontalAlignment: Text.AlignHCenter
        }
        background: Rectangle {
            radius: 6
            color: Theme.withAlpha(Theme.foreground, closeButton.down ? 0.22 : closeButton.hovered ? 0.14 : 0.08)
            border.width: closeButton.activeFocus ? 2 : 1
            border.color: closeButton.activeFocus ? Theme.accent : Theme.withAlpha(Theme.foreground, 0.25)
        }
    }
}
