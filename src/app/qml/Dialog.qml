import QtQuick
import Rill

FocusScope {
    id: dialog
    property string title: ""
    property bool open: false
    property bool closeOnOutsideClick: true   // false while closing would interrupt work the dialog shows
    readonly property real maxBodyHeight: height - 24 - heading.height - 48
    readonly property real bodySpacing: body.spacing
    default property alias content: body.data
    anchors.fill: parent
    visible: open || opacity > 0             // visible from the first frame, so Tab finds its stops at once
    opacity: open ? 1 : 0
    z: 60
    Behavior on opacity { NumberAnimation { duration: Style.d(Style.toast); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.almostLinear } }
    function show() { scroll.contentY = 0; open = true; dialog.forceActiveFocus(); opened() }
    function close() { if (!open) return; open = false; closed() }
    signal opened()
    signal closed()

    // Tab order: every visible, enabled tab stop on the card, wrapping, so focus never leaves the modal.
    function focusStep(step) {
        const stops = []
        ;(function walk(it) { for (let i = 0; i < it.children.length; ++i) { const c = it.children[i]; if (!c.visible || !c.enabled) continue; if (c.activeFocusOnTab) stops.push(c); walk(c) } })(card)
        if (stops.length === 0) return true
        const i = stops.findIndex(s => s.activeFocus)
        const next = stops[i < 0 ? (step > 0 ? 0 : stops.length - 1) : (i + step + stops.length) % stops.length]
        next.forceActiveFocus(Qt.TabFocusReason)
        reveal(next)
        return true
    }
    // Scrolls the card's body so that `item`, inside it, is in view.
    function reveal(item) {
        body.forceLayout()                   // an item just shown may not have its place in the column yet
        const y = item.mapToItem(body, 0, 0).y
        if (y < scroll.contentY) scroll.contentY = y
        else if (y + item.height > scroll.contentY + scroll.height) scroll.contentY = y + item.height - scroll.height
    }
    Keys.onTabPressed: e => e.accepted = focusStep(e.modifiers & Qt.ShiftModifier ? -1 : 1)
    Keys.onBacktabPressed: e => e.accepted = focusStep(-1)
    Keys.onEscapePressed: dialog.close()

    // Takes every press, wheel and hover, also while fading out, so nothing reaches the panes; closes only on clicks
    // outside the card. Not a MouseArea inside the card: disabling the card mid-click would drop its grab and leak the tap.
    MouseArea {
        anchors.fill: parent; acceptedButtons: Qt.AllButtons; hoverEnabled: true
        onClicked: m => { if (dialog.closeOnOutsideClick && !card.contains(mapToItem(card, m.x, m.y))) dialog.close() }
        onWheel: w => w.accepted = true
        Rectangle { anchors.fill: parent; color: Theme.darkerBackground; opacity: 0.5 }
    }
    Rectangle {
        id: card
        anchors.centerIn: parent
        width: Math.min(Style.fit(460), parent.width - 48)
        height: Math.min(dialog.maxBodyHeight, body.implicitHeight) + heading.height + 48
        enabled: dialog.open                     // no second submit from a click during the fade-out
        color: Theme.darkBackground
        border.width: 1; border.color: Theme.withAlpha(Theme.foreground, Style.borderAlpha)
        transform: Translate { y: dialog.open ? 0 : 12; Behavior on y { NumberAnimation { duration: Style.d(Style.toast); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint } } }
        Text { id: heading; x: 20; y: 16; width: parent.width - 40; elide: Text.ElideRight; text: dialog.title; textFormat: Text.PlainText; color: Theme.brightForeground; font.family: Theme.fontFamily; font.pixelSize: Style.px(14); font.bold: true }
        Flickable {
            id: scroll
            anchors { left: parent.left; right: parent.right; top: heading.bottom; bottom: parent.bottom; margins: 20; topMargin: 12 }
            clip: true
            contentHeight: body.implicitHeight
            interactive: contentHeight > height
            boundsBehavior: Flickable.StopAtBounds
            Column { id: body; width: scroll.width; spacing: 10 }
        }
    }
}
