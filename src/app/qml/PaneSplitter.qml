import QtQuick
import Rill

// A 1 px divider with an 8 px grab area. `value` is the width of the pane to its LEFT.
Item {
    id: splitter
    property int value: 0
    property int minimum: 100
    property int maximum: 1000
    property bool dragging: handler.active
    signal committed(int value)

    width: 1
    property int startValue: 0

    Rectangle { anchors.fill: parent; color: Theme.withAlpha(Theme.foreground, Style.borderAlpha) }
    Rectangle {
        anchors.fill: parent
        anchors.leftMargin: -1; anchors.rightMargin: -1
        color: Theme.accent
        opacity: hover.hovered || handler.active ? 0.6 : 0
        Behavior on opacity { NumberAnimation { duration: Style.d(Style.hover) } }
    }
    Item {
        anchors { top: parent.top; bottom: parent.bottom; horizontalCenter: parent.horizontalCenter }
        width: 9
        HoverHandler { id: hover; cursorShape: Qt.SplitHCursor }
        DragHandler {
            id: handler
            target: null
            xAxis.enabled: true; yAxis.enabled: false
            onActiveChanged: {
                if (active) splitter.startValue = splitter.value
                else splitter.committed(splitter.value)
            }
            onTranslationChanged: if (active) splitter.value = Math.max(splitter.minimum, Math.min(splitter.maximum, splitter.startValue + Math.round(translation.x)))
        }
    }
}
