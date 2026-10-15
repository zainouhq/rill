import QtQuick
import Rill

FocusScope {
    id: dialog
    property string title: ""
    property bool open: false
    default property alias content: body.data
    anchors.fill: parent
    visible: open || opacity > 0             // visible from the first frame, so Tab finds its stops at once
    opacity: open ? 1 : 0
    z: 60
    Behavior on opacity { NumberAnimation { duration: Style.d(Style.toast); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.almostLinear } }
    function show() { open = true; dialog.forceActiveFocus(); opened() }
    function close() { if (!open) return; open = false; closed() }
    signal opened()
    signal closed()

    // Tab order: every visible, enabled tab stop on the card, wrapping, so focus never leaves the modal.
    function focusStep(step) {
        const stops = []
        ;(function walk(it) { for (let i = 0; i < it.children.length; ++i) { const c = it.children[i]; if (!c.visible || !c.enabled) continue; if (c.activeFocusOnTab) stops.push(c); walk(c) } })(card)
        if (stops.length === 0) return true
        const i = stops.findIndex(s => s.activeFocus)
        stops[i < 0 ? (step > 0 ? 0 : stops.length - 1) : (i + step + stops.length) % stops.length].forceActiveFocus(Qt.TabFocusReason)
        return true
    }
    Keys.onTabPressed: e => e.accepted = focusStep(e.modifiers & Qt.ShiftModifier ? -1 : 1)
    Keys.onBacktabPressed: e => e.accepted = focusStep(-1)
    Keys.onEscapePressed: dialog.close()

    // Takes every press, wheel and hover, also while fading out, so nothing reaches the panes; closes only on clicks
    // outside the card. Not a MouseArea inside the card: disabling the card mid-click would drop its grab and leak the tap.
    MouseArea {
        anchors.fill: parent; acceptedButtons: Qt.AllButtons; hoverEnabled: true
        onClicked: m => { if (!card.contains(mapToItem(card, m.x, m.y))) dialog.close() }
        onWheel: w => w.accepted = true
        Rectangle { anchors.fill: parent; color: Theme.darkerBackground; opacity: 0.5 }
    }
    Rectangle {
        id: card
        anchors.centerIn: parent
        width: Math.min(460, parent.width - 48)
        height: body.implicitHeight + 64
        enabled: dialog.open                     // no second submit from a click during the fade-out
        color: Theme.darkBackground
        border.width: 1; border.color: Theme.withAlpha(Theme.foreground, Style.borderAlpha)
        transform: Translate { y: dialog.open ? 0 : 12; Behavior on y { NumberAnimation { duration: Style.d(Style.toast); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint } } }
        Text { x: 20; y: 16; text: dialog.title; textFormat: Text.PlainText; color: Theme.brightForeground; font.family: Theme.fontFamily; font.pixelSize: 14; font.bold: true }
        Column {
            id: body
            anchors { left: parent.left; right: parent.right; top: parent.top; margins: 20; topMargin: 44 }
            spacing: 10
        }
    }
}
