import QtQuick
import Rill

// Non-modal banner under the top edge: message + one or two actions.
Rectangle {
    id: banner
    property string text: ""
    property string actionLabel: ""
    property string moreLabel: ""                // the second action, before the first
    property bool shown: false
    property bool warning: true
    property bool covered: false                 // by another banner in the same place
    // Only then do the buttons work, whatever still has their focus: `focus` outlasts a switch to another window.
    readonly property bool live: shown && !covered
    signal actionTriggered()
    signal moreTriggered()
    signal focusReleased()                       // a button had it and works no more
    signal dismissed()                           // by the reader, not by hide()
    function show(message, action, more = "") {
        if (!shown || message !== text || action !== actionLabel || more !== moreLabel) cancelPresses()
        const focused = [moreButton, actionButton].find(button => button.focus)
        text = message; actionLabel = action; moreLabel = more; shown = true
        if (focused && !focused.glyph) dismissButton.forceActiveFocus(Qt.TabFocusReason)
    }
    function hide() { shown = false }
    onLiveChanged: {
        if (live) return
        cancelPresses()
        if (buttons.some(button => button.focus)) focusReleased()
    }
    readonly property var buttons: [moreButton, actionButton, dismissButton]
    // A button held while the message changes must not do what it means now.
    function cancelPresses() { for (const button of buttons) ++button.targetGeneration }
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
        anchors { left: icon.right; leftMargin: 8; right: moreButton.left; rightMargin: 12; verticalCenter: parent.verticalCenter }
        elide: Text.ElideRight; text: banner.text; textFormat: Text.PlainText
        color: Theme.foreground; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(12)
    }
    component Action: ToolButton {
        anchors.verticalCenter: parent.verticalCenter
        visible: glyph !== ""
        activeFocusOnTab: banner.live
        width: visible ? Math.ceil(implicitWidth) + 20 : 0
        height: 24
        accentText: true
        font.pixelSize: Style.px(12)
        Rectangle { anchors.fill: parent; z: -1; color: Theme.foreground; opacity: Style.fillHover }
    }
    Action { id: moreButton; objectName: "bannerMore"; anchors { right: actionButton.left; rightMargin: visible ? 8 : 0 } glyph: banner.moreLabel; onClicked: if (banner.live && glyph) banner.moreTriggered() }
    Action { id: actionButton; objectName: "bannerAction"; anchors { right: parent.right; rightMargin: 44 } glyph: banner.actionLabel; onClicked: if (banner.live && glyph) banner.actionTriggered() }
    ToolButton { id: dismissButton; anchors { right: parent.right; rightMargin: 8; verticalCenter: parent.verticalCenter } iconSource: Icons.close; label: "Dismiss"; activeFocusOnTab: banner.live; onClicked: if (banner.live) { banner.hide(); banner.dismissed() } }
}
