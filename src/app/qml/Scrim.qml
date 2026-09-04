import QtQuick
import Rill

Rectangle {
    property bool shown: false
    signal clicked()
    anchors.fill: parent
    color: Theme.darkerBackground
    opacity: shown ? 0.5 : 0
    visible: opacity > 0
    Behavior on opacity { NumberAnimation { duration: Style.d(200); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.almostLinear } }
    TapHandler { onTapped: parent.clicked() }
}
