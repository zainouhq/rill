import QtQuick
import Rill

// Where a pane is while it slides to `x` and `width`. Off `animate`, it is there at once, also out of a slide.
// These are not the pane's own properties: Qt writes those again only when their target changes, so a slide to
// the same place would go on.
QtObject {
    id: place
    property real x
    property real width
    required property bool animate
    property int duration: Style.paneSlide
    Behavior on x { enabled: place.animate; NumberAnimation { duration: Style.d(place.duration); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint } }
    Behavior on width { enabled: place.animate; NumberAnimation { duration: Style.d(Style.paneSlide); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint } }
}
