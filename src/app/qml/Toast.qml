import QtQuick
import Rill

// Bottom-left toast. show(text) queues; auto-dismisses after 4 s.
Item {
    id: toast
    property var queue: []
    property string text: ""
    property bool shown: false
    property bool undoable: false
    signal undoRequested()
    // Auto-dismiss delay; overridable so tests don't have to wait 4 s.
    property int autoHideMs: 4000
    anchors { left: parent.left; bottom: parent.bottom; leftMargin: 16; bottomMargin: 16 + Style.footerHeight }
    width: card.width; height: card.height
    z: 100

    function show(message) { queue.push(message); if (!shown) dequeue() }
    // Only the latest mark can be undone. Never queue a stale Undo button.
    function showUndo(message) {
        hideDelay.stop()
        if (shown && !undoable) queue.unshift(text)
        undo.targetGeneration++
        undoable = true
        text = message
        shown = true
        timer.restart()
    }
    function dismissUndo() {
        if (!undoable) return
        timer.stop()
        shown = false
        hideDelay.restart()
    }
    function dequeue() {
        undoable = false
        // Cancel any hideDelay left over from a previous cycle: without this, a show()
        // that lands in the gap between the auto-hide timer firing and hideDelay firing
        // would display the new message, then have the stale hideDelay hide it again.
        hideDelay.stop()
        if (queue.length === 0) { shown = false; return }
        text = queue.shift(); shown = true; timer.restart()
    }
    Timer { id: timer; interval: toast.autoHideMs; onTriggered: { toast.shown = false; hideDelay.restart() } }
    Timer { id: hideDelay; interval: Style.d(Style.toast); onTriggered: if (!toast.shown) toast.dequeue() }

    Rectangle {
        id: card
        readonly property real actionWidth: toast.undoable ? undo.width + 8 : 0
        width: Math.min(label.implicitWidth + 28 + actionWidth, toast.parent.width - 32)
        height: Math.max(label.implicitHeight + 16, toast.undoable ? undo.height + 8 : 0)
        color: Theme.darkBackground
        border.width: 1; border.color: Theme.withAlpha(Theme.foreground, Style.borderAlpha)
        opacity: toast.shown ? 1 : 0
        y: toast.shown ? 0 : height
        Behavior on opacity { NumberAnimation { duration: Style.d(Style.toast); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.almostLinear } }
        Behavior on y { NumberAnimation { duration: Style.d(Style.toast); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint } }
        Text { id: label; x: 14; anchors.verticalCenter: parent.verticalCenter; width: parent.width - 28 - card.actionWidth; wrapMode: Text.Wrap; maximumLineCount: 4; elide: Text.ElideRight; text: toast.text; textFormat: Text.PlainText; color: Theme.foreground; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(12) }
        ToolButton {
            id: undo
            objectName: "undoMarkRead"
            anchors { right: parent.right; rightMargin: 8; verticalCenter: parent.verticalCenter }
            visible: toast.undoable
            enabled: toast.shown && visible
            width: Style.fit(64); height: Style.fit(28)
            glyph: "Undo"; label: "Undo mark all read"
            active: true
            activeFocusOnTab: false
            onClicked: toast.undoRequested()
        }
    }
}
