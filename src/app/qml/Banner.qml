import QtQuick
import Rill

// Non-modal banner under the top edge: message + one action.
Rectangle {
    id: banner
    property string text: ""
    property string actionLabel: ""
    property bool shown: false
    property bool warning: true
    signal actionTriggered()
    signal dismissed()                           // by the reader, not by hide()
    function show(message, action) { text = message; actionLabel = action; shown = true }
    function hide() { shown = false }
    anchors { left: parent.left; right: parent.right }
    height: 36
    y: shown ? 0 : -height
    visible: y > -height
    z: 40
    color: Theme.darkBackground
    Behavior on y { NumberAnimation { duration: Style.d(Style.toast); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint } }
    // Swallows every tap on the banner, including ones on its buttons: an exclusive grab on press.
    // (A MouseArea is not enough: Qt still offers the press to pointer handlers below it, so a tap on
    // the dismiss button also reached the article row underneath.)
    TapHandler { gesturePolicy: TapHandler.ReleaseWithinBounds }
    Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: icon.color }
    Icon { id: icon; x: 16; anchors.verticalCenter: parent.verticalCenter; source: banner.warning ? Icons.warning : Icons.refresh; color: banner.warning ? Theme.red : Theme.accent }
    Text {
        anchors { left: icon.right; leftMargin: 8; right: action.left; rightMargin: 12; verticalCenter: parent.verticalCenter }
        elide: Text.ElideRight; text: banner.text; textFormat: Text.PlainText
        color: Theme.foreground; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(12)
    }
    Rectangle {
        id: action
        visible: banner.actionLabel !== ""
        anchors { right: parent.right; rightMargin: 44; verticalCenter: parent.verticalCenter }
        width: actionText.implicitWidth + 20; height: 24
        color: Theme.foreground; opacity: hover.hovered ? Style.fillSelected : Style.fillHover
        HoverHandler { id: hover }
        TapHandler { gesturePolicy: TapHandler.ReleaseWithinBounds; onTapped: banner.actionTriggered() }
    }
    Text { id: actionText; anchors.centerIn: action; text: banner.actionLabel; textFormat: Text.PlainText; color: Theme.accent; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(12) }
    ToolButton { anchors { right: parent.right; rightMargin: 8; verticalCenter: parent.verticalCenter } iconSource: Icons.close; label: "Dismiss"; onClicked: { banner.hide(); banner.dismissed() } }
}
