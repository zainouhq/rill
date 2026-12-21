import QtQuick
import Rill

Rectangle {
    property bool active: false
    property bool rowEdge: false
    anchors { left: parent.left; top: parent.top }
    width: rowEdge ? Style.desktop.rowEdge : parent.width
    height: rowEdge ? parent.height : Style.desktop.focusWidth
    color: Theme.accent
    opacity: active ? 1 : 0
    z: 10
    Behavior on opacity { NumberAnimation { duration: Style.d(Style.hover); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.almostLinear } }
}
