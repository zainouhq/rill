pragma ComponentBehavior: Bound
import QtQuick
import Rill

// Keep the full set of choices accessible when large fonts need another line.
Rectangle {
    id: group
    required property real availableWidth
    required property string name
    required property var options
    required property var value
    required property var describe
    property var format: v => String(v)
    property color surface: Theme.background
    signal chosen(var value)

    radius: Style.desktop.selectionRadius
    color: Theme.withAlpha(Theme.foreground, 0.065)
    width: Math.min(availableWidth, buttons.naturalWidth + 6)
    height: buttons.implicitHeight + 6

    Flow {
        id: buttons
        x: 3; y: 3
        width: group.width - 6
        spacing: 2
        readonly property real naturalWidth: {
            let total = 0
            for (const child of children)
                if (child.width > 0) total += (total ? spacing : 0) + child.width
            return total
        }
        Repeater {
            id: choices
            model: group.options
            ToolButton {
                required property int index
                required property var modelData
                objectName: group.name
                glyph: group.format(modelData)
                label: group.describe(modelData)
                active: modelData === group.value
                activeFocusOnTab: activeFocus || active || (index === 0 && !group.options.includes(group.value))
                cornerRadius: Math.max(0, group.radius - 2)
                width: Math.max(Style.fit(36), Math.ceil(implicitWidth) + 18)
                height: Math.max(28, Math.ceil(implicitHeight) + 10)
                textColor: Style.readable(active ? Theme.brightForeground : Theme.foreground,
                                          Qt.tint(group.surface, active ? activeFill : group.color))
                font.family: Style.desktop.uiFamily
                font.pixelSize: Style.px(13)
                font.weight: Font.Medium
                Accessible.role: Accessible.RadioButton
                Accessible.checked: active
                Accessible.onToggleAction: Accessible.pressAction()
                onClicked: {
                    if (!activeFocus) forceActiveFocus(Qt.MouseFocusReason)
                    group.chosen(modelData)
                }
                function move(step) {
                    const next = choices.itemAt((index + step + choices.count) % choices.count)
                    next.forceActiveFocus(Qt.TabFocusReason)
                    next.clicked()
                }
                Keys.onLeftPressed: move(-1)
                Keys.onRightPressed: move(1)
            }
        }
    }
}
