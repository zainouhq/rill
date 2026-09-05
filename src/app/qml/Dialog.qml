import QtQuick
import Rill

Item {
    id: dialog
    property string title: ""
    property bool open: false
    default property alias content: body.data
    anchors.fill: parent
    visible: opacity > 0
    opacity: open ? 1 : 0
    z: 60
    Behavior on opacity { NumberAnimation { duration: Style.d(Style.toast); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.almostLinear } }
    function show() { open = true; dialog.forceActiveFocus(); opened() }
    function close() { open = false; closed() }
    signal opened()
    signal closed()

    Rectangle { anchors.fill: parent; color: Theme.darkerBackground; opacity: 0.5; TapHandler { onTapped: dialog.close() } }
    Rectangle {
        id: card
        anchors.centerIn: parent
        width: Math.min(460, parent.width - 48)
        height: body.implicitHeight + 64
        y: dialog.open ? 0 : 12
        color: Theme.darkBackground
        border.width: 1; border.color: Theme.withAlpha(Theme.foreground, Style.borderAlpha)
        Behavior on y { NumberAnimation { duration: Style.d(Style.toast); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint } }
        TapHandler { }   // swallow taps so the scrim does not close
        Text { x: 20; y: 16; text: dialog.title; color: Theme.brightForeground; font.family: Theme.fontFamily; font.pixelSize: 14; font.bold: true }
        Column {
            id: body
            anchors { left: parent.left; right: parent.right; top: parent.top; margins: 20; topMargin: 44 }
            spacing: 10
        }
    }
    Keys.onEscapePressed: dialog.close()
}
