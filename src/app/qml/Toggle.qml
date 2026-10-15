import QtQuick
import Rill

Item {
    id: toggle
    property bool checked: false
    signal toggled(bool checked)
    width: 36; height: 18
    activeFocusOnTab: true
    function tabStep(step) { for (let p = parent; p; p = p.parent) if (p.focusStep) return p.focusStep(step); return false }
    Keys.onTabPressed: e => e.accepted = tabStep(e.modifiers & Qt.ShiftModifier ? -1 : 1)
    Keys.onBacktabPressed: e => e.accepted = tabStep(-1)
    Keys.onSpacePressed: e => { if (!e.isAutoRepeat) toggle.toggled(!toggle.checked) }
    Keys.onReturnPressed: toggle.toggled(!toggle.checked)
    Keys.onEnterPressed: toggle.toggled(!toggle.checked)
    Rectangle { anchors.fill: parent; color: toggle.checked ? Theme.accent : Theme.withAlpha(Theme.foreground, Style.fillSelected); border.width: 1; border.color: Theme.withAlpha(Theme.foreground, Style.borderAlpha)
                Behavior on color { ColorAnimation { duration: Style.d(Style.hover) } } }
    Rectangle { width: 14; height: 14; y: 2; x: toggle.checked ? 20 : 2; color: toggle.checked ? Theme.background : Theme.foreground
                Behavior on x { NumberAnimation { duration: Style.d(Style.selectionMove); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint } } }
    Rectangle { anchors { fill: parent; margins: -2 } color: "transparent"; border.width: 1; border.color: Theme.accent; visible: toggle.activeFocus }
    TapHandler { gesturePolicy: TapHandler.ReleaseWithinBounds; onTapped: toggle.toggled(!toggle.checked) }   // exclusive grab: see ToolButton
}
