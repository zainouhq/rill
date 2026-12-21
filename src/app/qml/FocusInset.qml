import QtQuick
import Rill

Rectangle {
    property bool active: false
    anchors { left: parent.left; right: parent.right; top: parent.top }
    height: Style.desktop.focusWidth
    color: Theme.accent
    opacity: active ? 1 : 0
    z: 10
    Behavior on opacity { NumberAnimation { duration: Style.d(Style.hover); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.almostLinear } }
}
