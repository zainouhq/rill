import QtQuick
import QtQuick.Controls.Basic as Controls
import Rill

Item {
    id: button
    property string glyph: ""
    property string label: ""
    property bool active: false
    // A reused button can change targets while the pointer is held.
    property int targetGeneration: 0
    property bool unmodifiedKeysOnly: false
    signal clicked()
    width: 28; height: 28
    opacity: enabled ? 1 : 0.4
    Behavior on opacity { NumberAnimation { duration: Style.d(Style.hover) } }
    activeFocusOnTab: true
    Controls.ToolTip.visible: hover.hovered && label !== ""
    Controls.ToolTip.text: label
    Controls.ToolTip.delay: 600

    // Tab inside a dialog or Settings stays there: the nearest ancestor with focusStep() owns the order.
    Keys.onTabPressed: e => e.accepted = Style.tabStep(button, e.modifiers & Qt.ShiftModifier ? -1 : 1)
    Keys.onBacktabPressed: e => e.accepted = Style.tabStep(button, -1)
    function activate(event) {
        if (unmodifiedKeysOnly && (event.modifiers & ~Qt.KeypadModifier)) { event.accepted = false; return }
        if (!event.isAutoRepeat) clicked()
    }
    Keys.onSpacePressed: e => button.activate(e)
    Keys.onReturnPressed: e => button.activate(e)
    Keys.onEnterPressed: e => button.activate(e)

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
        font.family: Theme.fontFamily; font.pixelSize: Style.px(13)
        Behavior on color { ColorAnimation { duration: Style.d(Style.hover) } }
    }
    HoverHandler { id: hover }
    // Exclusive grab: the default DragThreshold policy only grabs passively, which lets the tap reach handlers under a dialog or Settings too.
    TapHandler {
        id: tap
        enabled: button.enabled
        gesturePolicy: TapHandler.ReleaseWithinBounds
        property int pressedGeneration: 0
        onPressedChanged: if (pressed) pressedGeneration = button.targetGeneration
        onTapped: if (pressedGeneration === button.targetGeneration) button.clicked()
    }
}
