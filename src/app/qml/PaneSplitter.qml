import QtQuick
import Rill

// A 1 px divider with an 8 px grab area. `value` is the width of the pane to its LEFT.
Item {
    id: splitter
    property int value: 0
    property int minimum: 100
    property int maximum: 1000
    property bool dragging: handler.active
    // Live position while dragging; `value` stays a pure input so an external binding
    // (e.g. `value: App.settings.xWidth`) is never broken by the drag itself.
    property int dragValue: value
    signal committed(int value)

    width: 1
    property int startValue: 0

    // Runs the same start/translate/release sequence as the DragHandler, for tests that
    // cannot easily synthesize a real drag gesture against this thin grab area.
    function simulateDrag(dx) {
        startValue = value
        dragValue = value
        dragValue = Math.max(minimum, Math.min(maximum, startValue + Math.round(dx)))
        committed(dragValue)
    }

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
                if (active) { splitter.startValue = splitter.value; splitter.dragValue = splitter.value }
                else splitter.committed(splitter.dragValue)
            }
            onTranslationChanged: if (active) splitter.dragValue = Math.max(splitter.minimum, Math.min(splitter.maximum, splitter.startValue + Math.round(translation.x)))
        }
    }
}
