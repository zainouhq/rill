pragma ComponentBehavior: Bound
import QtQuick
import Rill

Rectangle {
    id: bar
    property alias starred: starredButton
    property alias unread: unreadButton
    property alias all: allButton
    readonly property Item current: App.viewMode === 2 ? starredButton : App.viewMode === 1 ? unreadButton : allButton
    height: Style.desktop.macOS ? Math.max(50, Style.navigationFooterHeight) : Style.navigationFooterHeight
    color: Theme.background
    function selectMode(mode) { App.viewMode = mode }

    // Reserve the longest caption in all three slots so switching modes never moves a target.
    readonly property int slotWidth: Math.min(Math.max(0, Math.floor((width - 12) / 3)),
        Math.max(74, Math.max(starredButton.textWidth, unreadButton.textWidth, allButton.textWidth) + 38))

    component Segment: ToolButton {
        id: segment
        required property int mode
        required property string title
        required property url symbol
        readonly property int textWidth: Math.ceil(caption.implicitWidth)
        width: bar.slotWidth
        height: Math.max(28, Math.ceil(Style.desktop.metadata.height) + 10)
        cornerRadius: height / 2
        activeFill: Theme.withAlpha(Theme.foreground, 0.10)
        label: title + " (" + KeyMap.label("Ctrl+" + (3 - mode)) + ")"
        active: App.viewMode === mode
        Accessible.role: Accessible.RadioButton
        Accessible.checked: active
        Accessible.onToggleAction: Accessible.pressAction()
        onClicked: bar.selectMode(mode)
        Row {
            anchors.centerIn: parent
            spacing: 4
            Icon {
                anchors.verticalCenter: parent.verticalCenter
                size: 14
                source: segment.symbol
                color: caption.color
            }
            Text {
                id: caption
                visible: segment.active
                anchors.verticalCenter: parent.verticalCenter
                width: Math.max(0, Math.min(implicitWidth, segment.width - 30))
                text: segment.title
                color: Theme.foreground
                font: Style.desktop.metadata.font
                fontSizeMode: Text.HorizontalFit
                minimumPixelSize: 10
                Accessible.ignored: true
            }
        }
    }
    Row {
        anchors.centerIn: parent
        Segment { id: starredButton; mode: 2; title: "Starred"; symbol: Icons.star }
        Segment { id: unreadButton; mode: 1; title: "Unread"; symbol: Icons.circle }
        Segment { id: allButton; mode: 0; title: "All"; symbol: Icons.list }
    }
}
