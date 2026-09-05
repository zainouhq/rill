import QtQuick
import Rill

Item {
    id: toggle
    property bool checked: false
    signal toggled(bool checked)
    width: 36; height: 18
    Rectangle { anchors.fill: parent; color: toggle.checked ? Theme.accent : Theme.withAlpha(Theme.foreground, Style.fillSelected); border.width: 1; border.color: Theme.withAlpha(Theme.foreground, Style.borderAlpha)
                Behavior on color { ColorAnimation { duration: Style.d(Style.hover) } } }
    Rectangle { width: 14; height: 14; y: 2; x: toggle.checked ? 20 : 2; color: toggle.checked ? Theme.background : Theme.foreground
                Behavior on x { NumberAnimation { duration: Style.d(Style.selectionMove); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint } } }
    TapHandler { onTapped: { toggle.checked = !toggle.checked; toggle.toggled(toggle.checked) } }
}
