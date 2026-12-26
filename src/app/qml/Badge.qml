import QtQuick
import Rill

// Unread count. A change slides and cross-fades only the digits that differ, down when the
// count falls and up when it grows. At 0 the last number scales away.
Item {
    id: badge
    property int value: 0
    property color color: Theme.accent
    readonly property string shownText: _to
    readonly property bool rolling: roll.running

    property string _from: ""                    // the number being replaced
    property string _to: ""
    property int _kept: 0                        // leading digits that both numbers share, which stay still
    property bool _falling: false
    property real _progress: 1
    readonly property real _travel: height * 0.4
    property bool _ready: false                  // the initial binding shows its value as is; only later changes roll

    implicitWidth: kept.implicitWidth + Math.max(incoming.implicitWidth, rolling ? outgoing.implicitWidth : 0) + 8
    implicitHeight: Style.fit(16)
    scale: value > 0 ? 1 : 0
    Behavior on scale { NumberAnimation { duration: Style.d(Style.badgeRoll); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint } }
    onScaleChanged: if (scale === 0 && value <= 0) _to = ""

    component Digits: Text {
        height: badge.height
        verticalAlignment: Text.AlignVCenter
        color: badge.color
        font.family: Style.desktop.uiFamily
        font.pixelSize: Style.px(11)
        font.features: { "tnum": 1 }             // equal widths, so the digits that stay do not shift
    }
    Digits { id: kept; anchors.right: incoming.left; text: badge._to.substring(0, badge._kept) }
    Digits {
        id: outgoing
        anchors.right: incoming.right
        visible: badge.rolling
        text: badge._from.substring(badge._kept)
        y: (badge._falling ? 1 : -1) * badge._travel * badge._progress
        opacity: Math.max(0, 1 - 2 * badge._progress) // gone before the new digits settle over it
    }
    Digits {
        id: incoming
        anchors.right: parent.right
        anchors.rightMargin: 4
        text: badge._to.substring(badge._kept)
        y: (badge._falling ? -1 : 1) * badge._travel * (1 - badge._progress)
        opacity: badge._progress
    }

    Component.onCompleted: { if (value > 0) _to = String(value); _ready = true }
    onValueChanged: {
        if (!_ready) return
        if (value <= 0) {
            roll.stop()
            _progress = 1
            if (scale === 0) _to = ""
            return
        }
        const next = String(value)
        if (next === _to) return
        if (_to === "") { _kept = 0; _to = next; return }
        // A change during a roll replaces the number on its way in, so quick changes never queue.
        if (!rolling) { _from = _to; _falling = value < Number(_from) }
        let same = 0
        if (next.length === _from.length)
            while (same < next.length && next[same] === _from[same]) ++same
        _kept = same
        _to = next
        if (!rolling) roll.start()
    }

    NumberAnimation {
        id: roll
        target: badge; property: "_progress"
        from: 0; to: 1
        duration: Style.d(Style.badgeRoll)
        easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint
    }
}
