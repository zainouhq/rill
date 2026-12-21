pragma ComponentBehavior: Bound
import QtQuick
import Rill

Rectangle {
    id: bar
    property var info: ({})
    // A redraw or Reader completion keeps the story. Leaving it and returning cancels a held press.
    readonly property string storyId: String(info.id || "")
    property int targetGeneration: 0
    onStoryIdChanged: ++targetGeneration
    property bool readerView: false
    property bool readerLoading: false
    property bool bionic: false
    property bool grouped: false
    property real columnInset: 20
    // Keep the command groups over the article where there is room. At the
    // smallest pane size the saved-story actions still need their full targets.
    readonly property real inset: grouped ? (width < 460 ? 14 : 26)
                                         : Math.max(0, Math.min(columnInset, (width - reading.width - gap - actions.width - links.width - 24) / 2))
    readonly property int gap: grouped ? 0 : width < 440 ? 4 : 10
    // Reserve room for all nine saved-story commands and two gaps, even
    // when the OS adds horizontal safe insets to the smallest window.
    readonly property int buttonWidth: grouped ? Math.max(28, Math.min(39, Math.floor((width - 2 * inset - 40) / 9))) : 28
    readonly property Item firstControl: reader.enabled ? reader : bionicButton
    property Item nextControl
    signal readerToggled()
    signal bionicToggled()
    signal starToggled()
    signal readToggled()
    signal openRequested(bool background)
    signal copyRequested()
    signal readLaterRequested()
    signal tagsRequested()
    signal highlightRequested()

    height: Style.toolbarHeight
    color: Theme.background
    Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Style.divider }

    component StoryButton: ToolButton {
        targetGeneration: bar.targetGeneration
        width: bar.buttonWidth
        height: bar.grouped ? 30 : 28
        cornerRadius: bar.grouped ? 15 : 0
    }
    component StoryToggle: StoryButton {
        Accessible.role: Accessible.CheckBox
        Accessible.checked: active
        Accessible.onToggleAction: Accessible.pressAction()
    }

    component Capsule: Rectangle {
        required property Item group
        visible: bar.grouped
        anchors.centerIn: group
        width: group.width + 8
        height: group.height + 4
        radius: height / 2
        color: Theme.lighterBackground
        border.color: Style.divider
    }
    Capsule { group: reading }
    Capsule { group: actions }
    Capsule { group: links }
    Row {
        id: reading
        anchors { left: parent.left; leftMargin: bar.inset; verticalCenter: parent.verticalCenter }
        spacing: bar.gap
        StoryToggle { id: reader; iconSource: Icons.reader; label: "Reader View (T)"; active: bar.readerView; enabled: !bar.readerLoading; onClicked: bar.readerToggled() }
        StoryToggle { id: bionicButton; iconSource: Icons.bionic; label: "Bionic Reading (" + KeyMap.label("Shift+B") + ")"; active: bar.bionic; onClicked: bar.bionicToggled() }
        Item {
            visible: !bar.grouped
            width: 10; height: 28
            Rectangle { anchors.centerIn: parent; width: 1; height: 18; color: Theme.withAlpha(Theme.foreground, Style.borderAlpha) }
        }
    }
    Row {
        id: actions
        x: bar.grouped ? links.x - width - 20 : reading.x + reading.width + bar.gap
        anchors.verticalCenter: parent.verticalCenter
        spacing: bar.gap
        StoryToggle {
            readonly property bool allowed: bar.info.canStar === true
            enabled: allowed
            iconSource: bar.info.isStarred ? Icons.star : Icons.starOutline
            label: allowed ? "Star (S)" : "Starring unavailable for this account"
            active: bar.info.isStarred === true
            onClicked: bar.starToggled()
        }
        StoryButton {
            readonly property bool allowed: bar.info.canMarkRead === true
            enabled: allowed
            iconSource: bar.info.isRead ? Icons.circle : Icons.check
            label: !allowed ? "Read changes unavailable for this account" : bar.info.isRead ? "Mark unread (M)" : "Mark read (M)"
            onClicked: bar.readToggled()
        }
        StoryButton { iconSource: Icons.bookmark; label: "Read Later (L)"; onClicked: bar.readLaterRequested() }
        StoryButton { objectName: "tagsButton"; visible: bar.info.saved === true; iconSource: Icons.tag; label: "Tags (G)"; onClicked: bar.tagsRequested() }
        StoryButton { objectName: "highlightButton"; visible: bar.info.saved === true; iconSource: Icons.highlight; label: "Highlight the selection (H) · all highlights (" + KeyMap.label("Shift+H") + ")"; onClicked: bar.highlightRequested() }
    }
    Row {
        id: links
        anchors { right: parent.right; rightMargin: bar.inset; verticalCenter: parent.verticalCenter }
        spacing: bar.gap
        StoryButton { iconSource: Icons.link; label: "Copy link (" + KeyMap.label("Shift+C") + ")"; onClicked: bar.copyRequested() }
        StoryButton {
            iconSource: Icons.external
            label: "Open in browser (V) · background (B)"
            KeyNavigation.tab: bar.nextControl
            onClicked: bar.openRequested(false)
        }
    }
    Text {
        anchors { left: bar.grouped ? reading.right : actions.right; right: bar.grouped ? actions.left : links.left; margins: 8; verticalCenter: parent.verticalCenter }
        horizontalAlignment: Text.AlignHCenter
        elide: Text.ElideRight
        visible: bar.readerLoading
        text: "Loading Reader View…"
        color: Theme.foreground; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(11)
    }
}
