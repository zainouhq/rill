pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic as Controls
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
    readonly property bool windows: Style.desktop.windows
    readonly property bool menuOpen: overflow.visible
    onTargetGenerationChanged: overflow.close()
    onEnabledChanged: if (!enabled) overflow.close()
    onVisibleChanged: if (!visible) overflow.close()
    // Reserve room for all nine actions, including Tags and Highlights on a saved story.
    readonly property int inset: width < 460 ? Style.desktop.groupInset : 26
    readonly property int buttonWidth: Math.max(Style.desktop.actionMin,
        Math.min(44, Math.floor((width - 2 * (inset + Style.desktop.groupGap)) / 9)))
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

    component StoryButton: ToolButton {
        targetGeneration: bar.targetGeneration
        accentText: active && (!bar.windows || Qt.colorEqual(Theme.accent, Style.activeButtonText(bar.color)))
        width: bar.buttonWidth
        height: bar.windows ? 32 : 30
        cornerRadius: height / 2
    }
    component StoryToggle: StoryButton {
        Accessible.role: Accessible.CheckBox
        Accessible.checked: active
        Accessible.onToggleAction: Accessible.pressAction()
    }

    Row {
        id: reading
        anchors { left: parent.left; leftMargin: bar.inset; verticalCenter: parent.verticalCenter }
        StoryToggle {
            id: reader
            iconSource: Icons.reader
            label: "Reader View (T)"
            active: bar.readerView
            enabled: !bar.readerLoading
            onClicked: bar.readerToggled()
        }
        StoryToggle { id: bionicButton; visible: !bar.windows; iconSource: Icons.bionic; label: "Bionic Reading (" + KeyMap.label("Shift+B") + ")"; active: bar.bionic; onClicked: bar.bionicToggled() }
    }
    Row {
        id: actions
        anchors { right: links.left; rightMargin: Style.desktop.groupGap; verticalCenter: parent.verticalCenter }
        StoryToggle {
            id: star
            readonly property bool allowed: bar.info.canStar === true
            enabled: allowed
            iconSource: bar.info.isStarred ? Icons.star : Icons.starOutline
            label: allowed ? "Star (S)" : "Starring unavailable for this account"
            active: bar.info.isStarred === true
            onClicked: bar.starToggled()
        }
        StoryButton {
            id: mark
            objectName: "markButton"
            parent: bar.windows ? readSlot : actions
            readonly property bool allowed: bar.info.canMarkRead === true
            enabled: allowed
            iconSource: bar.info.isRead ? Icons.circle : Icons.check
            label: !allowed ? "Read changes unavailable for this account" : bar.info.isRead ? "Mark unread (M)" : "Mark read (M)"
            onClicked: bar.readToggled()
        }
        StoryButton {
            id: save
            iconSource: Icons.bookmark
            label: bar.windows ? "Save to Read Later (L)" : "Read Later (L)"
            onClicked: bar.readLaterRequested()
        }
        StoryButton { objectName: "tagsButton"; visible: bar.info.saved === true; iconSource: Icons.tag; label: "Tags (G)"; onClicked: bar.tagsRequested() }
        StoryButton { objectName: "highlightButton"; visible: bar.info.saved === true; iconSource: Icons.highlight; label: "Highlight the selection (H) · all highlights (" + KeyMap.label("Shift+H") + ")"; onClicked: bar.highlightRequested() }
    }
    Row {
        id: links
        anchors { right: parent.right; rightMargin: bar.inset; verticalCenter: parent.verticalCenter }
        Row { id: readSlot; visible: bar.windows }
        StoryButton { id: copy; iconSource: Icons.link; label: "Copy link (" + KeyMap.label("Shift+C") + ")"; onClicked: bar.copyRequested() }
        StoryButton {
            iconSource: Icons.external
            label: "Open in browser (V) · background (B)"
            KeyNavigation.tab: bar.nextControl
            onClicked: bar.openRequested(false)
        }
        StoryButton {
            id: more
            objectName: "moreCommands"
            visible: bar.windows
            glyph: "…"
            label: "More article commands"
            onClicked: overflow.popup(more, more.LayoutMirroring.enabled ? 0 : width - overflow.width, height)
        }
    }
    Controls.Menu {
        id: overflow
        objectName: "commandMenu"
        modal: true
        // Closing the popup does not necessarily cancel a pending activation.
        // Keep the command attached to the story that opened the menu.
        property int openedFor: -1
        onAboutToShow: openedFor = bar.targetGeneration
        readonly property bool current: openedFor === bar.targetGeneration && bar.visible && bar.enabled && bar.windows
        // The account permission message is longer than the action itself.
        width: Math.max(Style.fit(244), Math.ceil(readCommand.implicitWidth))
        background: Rectangle { radius: 5; color: Theme.lighterBackground; border.color: Style.divider }
        MenuEntry {
            objectName: "toggleBionic"
            icon.source: bionicButton.iconSource
            text: (bar.bionic ? "Disable " : "Enable ") + bionicButton.label
            onTriggered: if (overflow.current) bionicButton.clicked()
        }
        MenuEntry {
            id: readCommand
            icon.source: mark.iconSource
            text: mark.label
            enabled: mark.enabled
            onTriggered: if (overflow.current && mark.enabled) mark.clicked()
        }
        MenuEntry { icon.source: copy.iconSource; text: copy.label; onTriggered: if (overflow.current) copy.clicked() }
        MenuEntry { icon.source: Icons.external; text: "Open in background (B)"; onTriggered: if (overflow.current) bar.openRequested(true) }
    }
    Text {
        anchors { left: reading.right; right: actions.left; margins: 8; verticalCenter: parent.verticalCenter }
        horizontalAlignment: Text.AlignHCenter
        elide: Text.ElideRight
        visible: bar.readerLoading
        text: "Loading Reader View…"
        color: Theme.foreground; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(11)
    }
}
