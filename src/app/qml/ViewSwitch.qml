pragma ComponentBehavior: Bound
import QtQuick
import Rill

// One switch for every list. The labels stay when large type leaves no room for icons.
Rectangle {
    id: bar
    property alias starred: starredButton
    property alias unread: unreadButton
    property alias all: allButton
    property Item nextControl
    readonly property bool segmented: Style.desktop.macOS
    height: segmented ? Math.max(50, Style.navigationFooterHeight) : Style.navigationFooterHeight
    color: Theme.background
    function selectMode(mode) { App.viewMode = mode }

    readonly property real textWidth: starredButton.textWidth + unreadButton.textWidth + allButton.textWidth
    readonly property bool showIcons: !segmented && width >= textWidth + 3 * (20 + 16)
    readonly property int segmentWidth: Math.floor((width - 32) / 3)
    readonly property bool equalWidths: segmentWidth >= Math.max(starredButton.textWidth, unreadButton.textWidth, allButton.textWidth) + 8
    readonly property int padding: Math.max(0, Math.min(12, Math.floor((width - textWidth - (showIcons ? 60 : 0)) / 6)))
    Rectangle { anchors.top: parent.top; width: parent.width; height: 1; color: Style.divider }
    Rectangle {
        visible: bar.segmented
        anchors.centerIn: segments
        width: segments.width + 4; height: segments.height + 4
        radius: 8
        color: Theme.withAlpha(Theme.foreground, 0.08)
    }
    component Segment: ToolButton {
        id: segment
        required property int mode
        required property string title
        required property url symbol
        readonly property int textWidth: Math.ceil(caption.implicitWidth)
        width: !bar.segmented ? textWidth + 2 * bar.padding + (bar.showIcons ? 20 : 0)
             : bar.equalWidths ? bar.segmentWidth : textWidth + Math.max(0, Math.floor((bar.width - bar.textWidth - 16) / 3))
        height: bar.segmented ? Math.max(26, Math.ceil(Style.desktop.label.height) + 6) : bar.height - 1
        cornerRadius: bar.segmented ? 6 : 0
        activeFill: !bar.segmented ? Theme.withAlpha(Theme.foreground, Style.fillSelected)
                  : Theme.dark ? "#626266" : "white"
        label: title + " (" + KeyMap.label("Ctrl+" + (3 - mode)) + ")"
        active: App.viewMode === mode
        Accessible.role: Accessible.RadioButton
        Accessible.checked: active
        Accessible.onToggleAction: Accessible.pressAction()
        onClicked: bar.selectMode(mode)
        Icon {
            x: bar.padding
            anchors.verticalCenter: parent.verticalCenter
            size: 14
            source: segment.symbol
            color: caption.color
            visible: bar.showIcons && segment.mode !== 1
        }
        Rectangle {
            visible: bar.showIcons && segment.mode === 1
            x: bar.padding + 3
            width: 8; height: 8; radius: 4
            anchors.verticalCenter: parent.verticalCenter
            color: caption.color
        }
        Text {
            id: caption
            anchors { right: parent.right; rightMargin: bar.segmented ? (parent.width - width) / 2 : bar.padding; verticalCenter: parent.verticalCenter }
            text: segment.title
            color: bar.segmented ? (segment.active ? Theme.brightForeground : Theme.foreground)
                 : segment.active ? Style.activeButtonText(bar.color) : Style.readable(Theme.lightForeground, bar.color)
            font: Style.desktop.label.font
            Accessible.ignored: true
        }
        Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 2; visible: !bar.segmented && segment.active; color: Theme.accent }
    }
    Row {
        id: segments
        anchors { verticalCenter: parent.verticalCenter; horizontalCenter: parent.horizontalCenter }
        Segment { id: starredButton; mode: 2; title: "Starred"; symbol: Icons.starOutline }
        Segment { id: unreadButton; mode: 1; title: "Unread"; symbol: Icons.circle }
        Segment { id: allButton; mode: 0; title: "All"; symbol: Icons.list; KeyNavigation.tab: bar.nextControl }
    }
}
