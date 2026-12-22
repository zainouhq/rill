import QtQuick
import Rill

FocusScope {
    id: dialog
    property string title: ""
    property bool open: false
    property real preferredWidth: 460        // at the base text size
    property bool closeOnOutsideClick: true   // false while closing would interrupt work the dialog shows
    readonly property real maxBodyHeight: Math.max(0, height - 24 - heading.height - 48 - footerSpace)
    readonly property real footerSpace: actions.height > 0 ? actions.height + bodySpacing : 0
    readonly property real bodySpacing: body.spacing
    readonly property color hintColor: Style.readable(Theme.darkForeground, card.color)
    readonly property color bodyColor: Style.readable(Theme.foreground, card.color)
    default property alias content: body.data
    property alias footerMessage: messages.data
    property alias buttons: footer.data
    anchors.fill: parent
    visible: open || opacity > 0             // visible from the first frame, so Tab finds its stops at once
    opacity: open ? 1 : 0
    z: 60
    Behavior on opacity { NumberAnimation { duration: Style.d(Style.toast); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.almostLinear } }
    function show() { scrollToTop(); open = true; scroll.forceActiveFocus(); opened() }
    function close() { if (!open) return; open = false; closed() }
    signal opened()
    signal closed()

    component Action: ToolButton {
        font: Style.desktop.title.font
        width: Math.ceil(implicitWidth) + 22
        height: Math.max(32, Math.ceil(implicitHeight) + 10)
        textColor: active ? Style.activeButtonText(Theme.darkBackground) : Style.readable(Theme.foreground, Theme.darkBackground)
    }
    component Feedback: Text {
        property bool isError: true
        objectName: "dialogFeedback"
        width: parent.width
        visible: text !== ""
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
        font.family: Style.desktop.uiFamily
        font.pixelSize: Style.px(11)
        // Keep the distinction when a low-contrast red falls back to normal text.
        font.bold: isError
        color: Style.readable(isError ? Theme.red : Theme.foreground, Theme.darkBackground)
    }
    function focusStep(step) {
        const next = Style.tabTarget(card, step)
        if (!next) return true
        next.forceActiveFocus(step > 0 ? Qt.TabFocusReason : Qt.BacktabFocusReason)
        reveal(next)
        return true
    }
    // Scrolls the card's body so that `item`, inside it, is in view.
    function reveal(item) {
        body.forceLayout()                   // an item just shown may not have its place in the column yet
        Style.reveal(scroll, item)
    }
    function revealFocus() {
        if (open && activeFocus) Style.reveal(scroll, Window.activeFocusItem)
    }
    function scrollToTop() { Style.scrollToY(scroll, 0) }
    function scrollBy(distance) { Style.scrollToY(scroll, scroll.contentY + distance) }
    Keys.onPressed: e => e.accepted = Style.pageKey(scroll, e)
    Keys.onTabPressed: e => e.accepted = focusStep(e.modifiers & Qt.ShiftModifier ? -1 : 1)
    Keys.onBacktabPressed: e => e.accepted = focusStep(-1)
    Keys.onEscapePressed: e => { if (!e.isAutoRepeat) dialog.close() }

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
        width: Math.min(Style.fit(dialog.preferredWidth), parent.width - 48)
        height: Math.min(dialog.maxBodyHeight, body.implicitHeight) + heading.height + 48 + dialog.footerSpace
        enabled: dialog.open                     // no second submit from a click during the fade-out
        color: Theme.darkBackground
        radius: Style.desktop.selectionRadius
        border.width: 1; border.color: Theme.withAlpha(Theme.foreground, Style.borderAlpha)
        transform: Translate { y: dialog.open ? 0 : 12; Behavior on y { NumberAnimation { duration: Style.d(Style.toast); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint } } }
        Text { id: heading; x: 20; y: 16; width: parent.width - 40; wrapMode: Text.Wrap; text: dialog.title; textFormat: Text.PlainText; color: Theme.brightForeground; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(14); font.bold: true }
        Flickable {
            id: scroll
            objectName: "dialogContent"
            onHeightChanged: Qt.callLater(dialog.revealFocus)
            onContentHeightChanged: Qt.callLater(dialog.revealFocus)
            anchors { left: parent.left; right: parent.right; top: heading.bottom; bottom: parent.bottom; margins: 20; topMargin: 12; bottomMargin: 20 + dialog.footerSpace }
            clip: true
            contentHeight: body.implicitHeight
            interactive: contentHeight > height
            boundsBehavior: Flickable.StopAtBounds
            Column { id: body; width: scroll.width; spacing: 10 }
        }
        Column {
            id: actions
            anchors { left: parent.left; right: parent.right; bottom: parent.bottom; margins: 20 }
            spacing: dialog.bodySpacing
            Column { id: messages; width: parent.width }
            Row { id: footer; anchors.right: parent.right; spacing: 8 }
        }
    }
}
