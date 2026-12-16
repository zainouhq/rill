import QtQuick
import Rill

// Bottom-left toast. show(text) queues; auto-dismisses after 4 s.
Item {
    id: toast
    property var queue: []
    property string text: ""
    property bool shown: false
    // Auto-dismiss delay; overridable so tests don't have to wait 4 s.
    property int autoHideMs: 4000
    anchors { left: parent.left; bottom: parent.bottom; leftMargin: 16; bottomMargin: 16 + Style.footerHeight }
    width: card.width; height: card.height
    z: 100

    function show(message) { queue.push(message); if (!shown) dequeue() }
    function dequeue() {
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
        width: Math.min(label.implicitWidth + 28, toast.parent.width - 32); height: label.implicitHeight + 16
        color: Theme.darkBackground
        border.width: 1; border.color: Theme.withAlpha(Theme.foreground, Style.borderAlpha)
        opacity: toast.shown ? 1 : 0
        y: toast.shown ? 0 : height
        Behavior on opacity { NumberAnimation { duration: Style.d(Style.toast); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.almostLinear } }
        Behavior on y { NumberAnimation { duration: Style.d(Style.toast); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint } }
        Text { id: label; anchors.centerIn: parent; width: parent.width - 28; wrapMode: Text.Wrap; maximumLineCount: 4; elide: Text.ElideRight; text: toast.text; textFormat: Text.PlainText; color: Theme.foreground; font.family: Theme.fontFamily; font.pixelSize: Style.px(12) }
    }
}
