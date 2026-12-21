import QtQuick
import Rill

// Unread count that rolls its digits when the value changes and scales away at 0.
Item {
    id: badge
    property int value: 0
    property color color: Theme.accent
    readonly property string shownText: current.text
    readonly property bool rolling: roll.running

    implicitWidth: Math.max(current.implicitWidth, incoming.implicitWidth) + 8
    implicitHeight: Style.fit(16)
    clip: true
    scale: value > 0 ? 1 : 0
    Behavior on scale { NumberAnimation { duration: Style.d(Style.badgeRoll); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint } }

    Text {
        id: current
        anchors.horizontalCenter: parent.horizontalCenter
        y: 0
        text: badge.value > 0 ? String(badge.value) : ""
        color: badge.color
        font.family: Style.desktop.uiFamily
        font.pixelSize: Style.px(11)
        verticalAlignment: Text.AlignVCenter
        height: parent.height
    }
    Text {
        id: incoming
        anchors.horizontalCenter: parent.horizontalCenter
        y: parent.height
        text: ""
        color: badge.color
        font.family: Style.desktop.uiFamily
        font.pixelSize: Style.px(11)
        verticalAlignment: Text.AlignVCenter
        height: parent.height
    }

    property int _pending: -1
    property bool _ready: false                  // the initial binding shows its value as is; only later changes roll
    Component.onCompleted: _ready = true
    onValueChanged: {
        if (!_ready) return
        if (value <= 0) { _pending = -1; roll.stop(); current.y = 0; current.text = ""; incoming.text = ""; return }
        if (roll.running) { _pending = value; return }
        roll.target = value
        roll.start()
    }

    SequentialAnimation {
        id: roll
        property int target: 0
        ScriptAction { script: { incoming.text = String(roll.target); incoming.y = badge.height } }
        ParallelAnimation {
            NumberAnimation { target: current; property: "y"; to: -badge.height; duration: Style.d(Style.badgeRoll); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint }
            NumberAnimation { target: incoming; property: "y"; to: 0; duration: Style.d(Style.badgeRoll); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint }
        }
        ScriptAction {
            script: {
                current.text = incoming.text; current.y = 0; incoming.y = badge.height
                if (badge._pending > 0) { const v = badge._pending; badge._pending = -1; roll.target = v; roll.restart() }
            }
        }
    }
}
