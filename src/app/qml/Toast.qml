import QtQuick
import Rill

// Bottom-left toast. show(text) queues; auto-dismisses after 4 s.
Item {
    id: toast
    property var queue: []
    property string text: ""
    property bool shown: false
    anchors { left: parent.left; bottom: parent.bottom; leftMargin: 16; bottomMargin: 16 + Style.footerHeight }
    width: card.width; height: card.height
    z: 100

    function show(message) { queue.push(message); if (!shown) dequeue() }
    function dequeue() {
        if (queue.length === 0) { shown = false; return }
        text = queue.shift(); shown = true; timer.restart()
    }
    Timer { id: timer; interval: 4000; onTriggered: { toast.shown = false; hideDelay.restart() } }
    Timer { id: hideDelay; interval: Style.d(Style.toast); onTriggered: toast.dequeue() }

    Rectangle {
        id: card
        width: label.implicitWidth + 28; height: label.implicitHeight + 16
        color: Theme.darkBackground
        border.width: 1; border.color: Theme.withAlpha(Theme.foreground, Style.borderAlpha)
        opacity: toast.shown ? 1 : 0
        y: toast.shown ? 0 : height
        Behavior on opacity { NumberAnimation { duration: Style.d(Style.toast); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.almostLinear } }
        Behavior on y { NumberAnimation { duration: Style.d(Style.toast); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint } }
        Text { id: label; anchors.centerIn: parent; text: toast.text; color: Theme.foreground; font.family: Theme.fontFamily; font.pixelSize: 12 }
    }
}
