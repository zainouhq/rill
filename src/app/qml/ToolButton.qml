import QtQuick
import QtQuick.Controls.Basic as Controls
import Rill

Item {
    id: button
    property string glyph: ""
    property string label: ""
    property bool active: false
    signal clicked()
    width: 28; height: 28
    opacity: enabled ? 1 : 0.4
    Behavior on opacity { NumberAnimation { duration: Style.d(Style.hover) } }
    activeFocusOnTab: true
    Controls.ToolTip.visible: hover.hovered && label !== ""
    Controls.ToolTip.text: label
    Controls.ToolTip.delay: 600

    // Tab inside a dialog or Settings stays there: the nearest ancestor with focusStep() owns the order.
    function tabStep(step) { for (let p = parent; p; p = p.parent) if (p.focusStep) return p.focusStep(step); return false }
    Keys.onTabPressed: e => e.accepted = tabStep(e.modifiers & Qt.ShiftModifier ? -1 : 1)
    Keys.onBacktabPressed: e => e.accepted = tabStep(-1)
    Keys.onSpacePressed: e => { if (!e.isAutoRepeat) button.clicked() }
    Keys.onReturnPressed: button.clicked()
    Keys.onEnterPressed: button.clicked()

    Rectangle {
        anchors.fill: parent
        color: Theme.foreground
        opacity: tap.pressed ? Style.fillPressed : button.active ? Style.fillSelected : hover.hovered ? Style.fillHover : 0
        Behavior on opacity { NumberAnimation { duration: Style.d(Style.hover) } }
    }
    Rectangle { anchors.fill: parent; color: "transparent"; border.width: 1; border.color: Theme.accent; visible: button.activeFocus }
    Text {
        anchors.centerIn: parent
        text: button.glyph
        color: button.active ? Theme.accent : Theme.foreground
        font.family: Theme.fontFamily; font.pixelSize: 13
        Behavior on color { ColorAnimation { duration: Style.d(Style.hover) } }
    }
    HoverHandler { id: hover }
    // Exclusive grab: the default DragThreshold policy only grabs passively, which lets the tap reach handlers under a dialog or Settings too.
    TapHandler { id: tap; enabled: button.enabled; gesturePolicy: TapHandler.ReleaseWithinBounds; onTapped: button.clicked() }
}
