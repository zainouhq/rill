import QtQuick
import Rill

// Non-modal banner under the top edge: message + one action.
Rectangle {
    id: banner
    property string text: ""
    property string actionLabel: ""
    property bool shown: false
    signal actionTriggered()
    function show(message, action) { text = message; actionLabel = action; shown = true }
    function hide() { shown = false }
    anchors { left: parent.left; right: parent.right; top: parent.top }
    height: 36
    y: shown ? 0 : -height
    visible: y > -height
    z: 40
    color: Theme.darkBackground
    Behavior on y { NumberAnimation { duration: Style.d(Style.toast); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint } }
    Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.red }
    Text { x: 16; anchors.verticalCenter: parent.verticalCenter; width: parent.width - action.width - 90; elide: Text.ElideRight
           text: Icons.warning + "  " + banner.text; color: Theme.foreground; font.family: Theme.fontFamily; font.pixelSize: 12 }
    Rectangle {
        id: action
        anchors { right: parent.right; rightMargin: 44; verticalCenter: parent.verticalCenter }
        width: actionText.implicitWidth + 20; height: 24
        color: Theme.foreground; opacity: hover.hovered ? Style.fillSelected : Style.fillHover
        HoverHandler { id: hover }
        TapHandler { onTapped: banner.actionTriggered() }
    }
    Text { id: actionText; anchors.centerIn: action; text: banner.actionLabel; color: Theme.accent; font.family: Theme.fontFamily; font.pixelSize: 12 }
    ToolButton { anchors { right: parent.right; rightMargin: 8; verticalCenter: parent.verticalCenter } glyph: Icons.close; label: "Dismiss"; onClicked: banner.hide() }
}
