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
    property bool grouped: false
    property real columnInset: 20
    readonly property bool windows: Style.desktop.windows
    readonly property bool menuOpen: overflow.visible
    onTargetGenerationChanged: overflow.close()
    onEnabledChanged: if (!enabled) overflow.close()
    onVisibleChanged: if (!visible) overflow.close()
    // Keep the command groups over the article where there is room. At the
    // smallest pane size the saved-story actions still need their full targets.
    readonly property real inset: windows ? 12 : grouped ? (width < 460 ? Style.desktop.groupInset : 26)
                                         : Math.max(0, Math.min(columnInset, (width - reading.width - gap - actions.width - links.width - 24) / 2))
    readonly property int gap: grouped ? 0 : windows || width < 440 ? 4 : 10
    readonly property int buttonWidth: windows ? 32 : grouped
        ? Math.max(Style.desktop.actionMin, Math.min(39, Math.floor((width - 2 * (inset + Style.desktop.groupGap)) / 9)))
        : Style.desktop.actionMin
    readonly property Item firstControl: reader.enabled ? reader : bionicButton
    property Item nextControl
    // Measure the labels before showing them. Reserve the separator, the two
    // command groups and all saved-story targets even at the smallest width.
    readonly property int otherButtons: info.saved === true ? 6 : 4
    readonly property bool showLabels: windows && width >= reader.labeledWidth + star.labeledWidth + save.labeledWidth
                                     + otherButtons * (buttonWidth + gap) + 2 * inset + 2 * gap + 10 + 12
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
        textBesideIcon: bar.showLabels && glyph !== "" && iconSource.toString() !== ""
        accentText: active && (!bar.windows || Qt.colorEqual(Theme.accent, Style.activeButtonText(bar.color)))
        width: textBesideIcon ? labeledWidth : bar.buttonWidth
        height: bar.windows ? Math.max(32, Math.ceil(Style.desktop.title.height) + 4) : bar.grouped ? 30 : 28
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
        StoryToggle {
            id: reader
            iconSource: Icons.reader
            glyph: bar.windows ? "Reader view" : ""
            label: "Reader View (T)"
            active: bar.readerView
            enabled: !bar.readerLoading
            onClicked: bar.readerToggled()
        }
        StoryToggle { id: bionicButton; visible: !bar.windows; iconSource: Icons.bionic; label: "Bionic Reading (" + KeyMap.label("Shift+B") + ")"; active: bar.bionic; onClicked: bar.bionicToggled() }
        Item {
            visible: !bar.grouped
            width: 10; height: bar.windows ? reader.height : 28
            Rectangle { anchors.centerIn: parent; width: 1; height: 18; color: Theme.withAlpha(Theme.foreground, Style.borderAlpha) }
        }
    }
    Row {
        id: actions
        anchors {
            left: bar.grouped ? undefined : reading.right
            leftMargin: bar.gap
            right: bar.grouped ? links.left : undefined
            rightMargin: Style.desktop.groupGap
            verticalCenter: parent.verticalCenter
        }
        spacing: bar.gap
        StoryToggle {
            id: star
            readonly property bool allowed: bar.info.canStar === true
            enabled: allowed
            iconSource: bar.info.isStarred ? Icons.star : Icons.starOutline
            glyph: bar.windows ? "Star" : ""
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
            glyph: bar.windows ? "Save" : ""
            label: bar.windows ? "Save to Read Later (L)" : "Read Later (L)"
            onClicked: bar.readLaterRequested()
        }
        StoryButton { objectName: "tagsButton"; visible: bar.info.saved === true; iconSource: Icons.tag; label: "Tags (G)"; onClicked: bar.tagsRequested() }
        StoryButton { objectName: "highlightButton"; visible: bar.info.saved === true; iconSource: Icons.highlight; label: "Highlight the selection (H) · all highlights (" + KeyMap.label("Shift+H") + ")"; onClicked: bar.highlightRequested() }
    }
    Row {
        id: links
        anchors { right: parent.right; rightMargin: bar.inset; verticalCenter: parent.verticalCenter }
        spacing: bar.gap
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
        anchors { left: bar.grouped ? reading.right : actions.right; right: bar.grouped ? actions.left : links.left; margins: 8; verticalCenter: parent.verticalCenter }
        horizontalAlignment: Text.AlignHCenter
        elide: Text.ElideRight
        visible: bar.readerLoading
        text: "Loading Reader View…"
        color: Theme.foreground; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(11)
    }
}
