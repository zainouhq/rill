import QtQuick
import Rill

Rectangle {
    property bool shown: false
    signal clicked()
    anchors.fill: parent
    color: Theme.darkerBackground
    opacity: shown ? 0.3 : 0
    visible: shown || opacity > 0            // from the first moment, or a quick click still reaches what is under it
    Behavior on opacity { NumberAnimation { duration: Style.d(200); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.almostLinear } }
    // ReleaseWithinBounds grabs exclusively on press: the default passive grab let the same tap
    // through to the article row under the scrim, opening it while dismissing the overlay.
    TapHandler { acceptedButtons: Qt.AllButtons; gesturePolicy: TapHandler.ReleaseWithinBounds; onTapped: parent.clicked() }
}
