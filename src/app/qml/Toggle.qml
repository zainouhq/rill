import QtQuick
import Rill

Item {
    id: toggle
    required property string label
    property bool checked: false
    signal toggled(bool checked)
    width: 36; height: 28
    activeFocusOnTab: true
    Accessible.role: Accessible.CheckBox
    Accessible.name: label
    Accessible.checked: checked
    Accessible.onPressAction: if (visible && enabled) toggled(!checked)
    Accessible.onToggleAction: Accessible.pressAction()
    Keys.onTabPressed: e => e.accepted = Style.tabStep(toggle, e.modifiers & Qt.ShiftModifier ? -1 : 1)
    Keys.onBacktabPressed: e => e.accepted = Style.tabStep(toggle, -1)
    Keys.onSpacePressed: e => { if (!e.isAutoRepeat) toggle.toggled(!toggle.checked) }
    Keys.onReturnPressed: e => { if (!e.isAutoRepeat) toggle.toggled(!toggle.checked) }
    Keys.onEnterPressed: e => { if (!e.isAutoRepeat) toggle.toggled(!toggle.checked) }
    Rectangle { anchors.centerIn: parent; width: parent.width; height: 18; color: toggle.checked ? Theme.accent : Theme.withAlpha(Theme.foreground, Style.fillSelected); border.width: 1; border.color: Theme.withAlpha(Theme.foreground, Style.borderAlpha)
                Behavior on color { ColorAnimation { duration: Style.d(Style.hover) } } }
    Rectangle { width: 14; height: 14; anchors.verticalCenter: parent.verticalCenter; x: toggle.checked ? 20 : 2; color: toggle.checked ? Theme.background : Theme.foreground
                Behavior on x { NumberAnimation { duration: Style.d(Style.selectionMove); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint } } }
    Rectangle { anchors.fill: parent; color: "transparent"; border.width: Style.desktop.focusWidth; border.color: Theme.accent; visible: toggle.activeFocus }
    TapHandler { gesturePolicy: TapHandler.ReleaseWithinBounds; onTapped: toggle.toggled(!toggle.checked) }   // exclusive grab: see ToolButton
}
