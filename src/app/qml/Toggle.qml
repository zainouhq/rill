import QtQuick
import Rill

Item {
    id: toggle
    required property string label
    property bool checked: false
    signal toggled(bool checked)
    width: 42; height: 28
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
    Rectangle {
        anchors.centerIn: parent
        width: 36; height: 20
        radius: Style.desktop.nativeUi ? height / 2 : 0
        readonly property color onColor: Style.desktop.macOS && Theme.dark ? Style.mix(Theme.accent, Theme.background, 0.18) : Theme.accent
        color: toggle.checked ? onColor : Theme.withAlpha(Theme.foreground, 0.32)
        border.color: Theme.withAlpha(Theme.foreground, Style.borderAlpha)
        Behavior on color { ColorAnimation { duration: Style.d(Style.hover) } }
        Rectangle {
            width: 16; height: 16
            radius: parent.radius
            anchors.verticalCenter: parent.verticalCenter
            x: toggle.checked ? parent.width - width - 2 : 2
            color: Style.desktop.macOS ? (Theme.dark ? Theme.brightForeground : Theme.background)
                 : toggle.checked ? Style.readable(Theme.background, Theme.accent, 3) : Theme.brightForeground
            Behavior on x { NumberAnimation { duration: Style.d(Style.selectionMove); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint } }
        }
    }
    Rectangle {
        anchors.fill: parent
        radius: Style.desktop.nativeUi ? height / 2 : 0
        color: "transparent"
        border.width: Style.desktop.focusWidth
        border.color: Theme.accent
        visible: toggle.activeFocus
    }
    TapHandler { gesturePolicy: TapHandler.ReleaseWithinBounds; onTapped: toggle.toggled(!toggle.checked) }   // exclusive grab: see ToolButton
}
