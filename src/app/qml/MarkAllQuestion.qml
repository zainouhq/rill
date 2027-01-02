import QtQuick
import Rill

// The header of the article list while it asks whether to mark everything in the view as read. It has the keys:
// Enter confirms and Escape cancels. Any other key takes the question back and then does what it always does.
Rectangle {
    id: question
    objectName: "markAllQuestion"
    property bool open: false
    property bool covering: false            // open and focused, so what is under it can go without taking the focus along
    property int count: 0
    property bool inTitleBar: false
    property bool typing: false              // asked while the search field had the keys, where A is a letter
    property bool fromFocusedButton: false   // asked with a key on the icon, where a second Enter is a double click
    readonly property color surface: inTitleBar ? Theme.background : color
    readonly property string action: "Mark " + count + " as read"
    signal answered(bool yes)

    enabled: open
    visible: open || opacity > 0
    opacity: open ? 1 : 0
    color: inTitleBar ? "transparent" : Theme.background
    Behavior on opacity { NumberAnimation { duration: Style.d(Style.fade) } }
    Accessible.role: Accessible.Grouping
    Accessible.name: count === 1 ? "Mark 1 unread article as read?" : "Mark " + count + " unread articles as read?"
    Accessible.description: "Enter confirms, Escape cancels"
    Accessible.focusable: true

    function ask(n, whileTyping = false, onButton = false) {
        count = n
        typing = whileTyping
        fromFocusedButton = onButton
        open = true
        settling.restart()
        forceActiveFocus()
        covering = true
        Accessible.announce(Accessible.name + " " + Accessible.description, Accessible.Assertive)
    }
    function close() { open = false; covering = false; settling.stop() }
    function holds(item) {
        for (; item; item = item.parent) if (item === question) return true
        return false
    }

    function focusStep(step) {
        Style.tabTarget(question, step).forceActiveFocus(step > 0 ? Qt.TabFocusReason : Qt.BacktabFocusReason)
        return true
    }
    // Before the window's shortcuts see the key. A is a key of the question too, so that pressing it twice does nothing.
    function screen(event) {
        // Only the key that asked can still be held, whatever letter it types in this keyboard layout.
        if (event.isAutoRepeat) { event.accepted = true; return }
        if ([Qt.Key_Shift, Qt.Key_Control, Qt.Key_Alt, Qt.Key_AltGr, Qt.Key_Meta, Qt.Key_CapsLock, Qt.Key_NumLock, Qt.Key_ScrollLock,
             Qt.Key_VolumeDown, Qt.Key_VolumeMute, Qt.Key_VolumeUp].includes(event.key)) return
        const modifiers = event.modifiers & ~Qt.KeypadModifier
        const own = [Qt.Key_Return, Qt.Key_Enter, Qt.Key_Escape, Qt.Key_Left, Qt.Key_Right]
        if (!typing) own.push(Qt.Key_A)
        if ([Qt.Key_Tab, Qt.Key_Backtab].includes(event.key) ? !(modifiers & ~Qt.ShiftModifier) : !modifiers && own.includes(event.key))
            event.accepted = true
        else if (!event.accepted) answered(false)
    }
    Keys.onShortcutOverride: event => screen(event)
    Keys.onTabPressed: event => focusStep(event.modifiers & Qt.ShiftModifier ? -1 : 1)
    Keys.onBacktabPressed: focusStep(-1)
    Keys.onLeftPressed: cancel.forceActiveFocus(Qt.BacktabFocusReason)
    Keys.onRightPressed: confirm.forceActiveFocus(Qt.TabFocusReason)
    Keys.onEscapePressed: event => { if (!event.isAutoRepeat) answered(false) }
    function enter(event) { if (!event.isAutoRepeat && !(fromFocusedButton && settling.running)) answered(true) }
    Keys.onReturnPressed: event => enter(event)
    Keys.onEnterPressed: event => enter(event)

    component Choice: ToolButton {
        anchors.verticalCenter: parent.verticalCenter
        height: Math.min(question.height - 8, Math.max(32, Math.ceil(Style.desktop.title.height) + 10))
        cornerRadius: Style.desktop.selectionRadius
        font: Style.desktop.title.font
        // The button claims Enter and Space first.
        Keys.onShortcutOverride: event => question.screen(event)
    }
    // In the narrowest list with large text, Cancel turns into its icon first, and then the other one gets shorter.
    readonly property int edge: 10
    readonly property int gap: 8
    readonly property int padding: 20
    readonly property real room: width - 2 * edge - gap
    readonly property real cancelSize: Math.ceil(cancelText.advanceWidth) + padding
    readonly property real confirmSize: Math.ceil(confirmText.advanceWidth) + padding
    readonly property real iconSize: Math.min(Style.fit(18), 22) + 6
    TextMetrics { id: cancelText; font: cancel.font; text: "Cancel" }
    TextMetrics { id: confirmText; font: Style.desktop.title.font; text: question.action }

    Choice {
        id: cancel
        objectName: "cancelMarkAll"
        z: 1                                 // over the area below that takes early clicks
        readonly property bool small: question.cancelSize + question.confirmSize > question.room
        x: question.edge
        width: small ? 32 : Math.max(question.cancelSize, Math.min(question.room * 0.37, question.room - question.confirmSize - question.iconSize))
        iconSource: small ? Icons.close : ""
        glyph: small ? "" : "Cancel"
        label: "Cancel (Esc)"
        textColor: Style.readable(Theme.foreground, question.surface)
        active: true
        accentText: false
        activeFill: Theme.withAlpha(Theme.foreground, Style.fillHover)
        onClicked: question.answered(false)
    }
    Choice {
        id: confirm
        objectName: "confirmMarkAll"
        x: cancel.x + cancel.width + question.gap
        width: Math.max(0, question.room - cancel.width)
        readonly property real textRoom: width - 12
        iconSource: confirmText.advanceWidth + question.iconSize <= textRoom ? Icons.check : ""
        textBesideIcon: true
        glyph: question.action
        readonly property font normal: Style.desktop.title.font
        font: Qt.font({ family: normal.family, weight: normal.weight,
                        pixelSize: Math.max(1, Math.floor(normal.pixelSize * Math.min(1, textRoom / Math.max(1, confirmText.advanceWidth)))) })
        label: question.action + " (Enter)"
        active: true
        activeFill: Theme.accent
        textColor: Style.contrast(Theme.background, Theme.accent) >= Style.contrast(Theme.brightForeground, Theme.accent) ? Theme.background : Theme.brightForeground
        onClicked: question.answered(true)
    }
    // The button that confirms is where the icon was. A second click there, until there was time to see the question,
    // must not confirm.
    MouseArea {
        anchors.fill: parent
        visible: settling.running
        acceptedButtons: Qt.AllButtons
        Timer { id: settling; interval: Math.max(1000, Application.styleHints.mouseDoubleClickInterval) }
    }
}
