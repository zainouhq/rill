import QtQuick
import Rill

Rectangle {
    id: bar
    property var info: ({})
    property bool readerView: false
    property bool readerLoading: false
    property bool bionic: false
    property real columnInset: 20
    // Keep the command groups over the article where there is room. At the
    // smallest pane size the saved-story actions still need their full targets.
    readonly property real inset: Math.max(0, Math.min(columnInset, (width - actions.width - links.width - 24) / 2))
    readonly property int gap: width < 440 ? 4 : 10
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
    Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.withAlpha(Theme.foreground, Style.borderAlpha) }

    Row {
        id: actions
        anchors { left: parent.left; leftMargin: bar.inset; verticalCenter: parent.verticalCenter }
        spacing: bar.gap
        ToolButton { iconSource: Icons.reader; label: "Reader View (T)"; active: bar.readerView; enabled: !bar.readerLoading; onClicked: bar.readerToggled() }
        ToolButton { iconSource: Icons.bionic; label: "Bionic Reading (Shift+B)"; active: bar.bionic; onClicked: bar.bionicToggled() }
        Item {
            width: 10; height: 28
            Rectangle { anchors.centerIn: parent; width: 1; height: 18; color: Theme.withAlpha(Theme.foreground, Style.borderAlpha) }
        }
        ToolButton {
            readonly property bool allowed: bar.info.canStar === true
            enabled: allowed
            iconSource: bar.info.isStarred ? Icons.star : Icons.starOutline
            label: allowed ? "Star (S)" : "Starring unavailable for this account"
            active: bar.info.isStarred === true
            onClicked: bar.starToggled()
        }
        ToolButton {
            readonly property bool allowed: bar.info.canMarkRead === true
            enabled: allowed
            iconSource: bar.info.isRead ? Icons.circle : Icons.check
            label: !allowed ? "Read changes unavailable for this account" : bar.info.isRead ? "Mark unread (M)" : "Mark read (M)"
            onClicked: bar.readToggled()
        }
        ToolButton { iconSource: Icons.bookmark; label: "Read Later (L)"; onClicked: bar.readLaterRequested() }
        ToolButton { objectName: "tagsButton"; visible: bar.info.saved === true; iconSource: Icons.tag; label: "Tags (G)"; onClicked: bar.tagsRequested() }
        ToolButton { objectName: "highlightButton"; visible: bar.info.saved === true; iconSource: Icons.highlight; label: "Highlight the selection (H) · all highlights (Shift+H)"; onClicked: bar.highlightRequested() }
    }
    Row {
        id: links
        anchors { right: parent.right; rightMargin: bar.inset; verticalCenter: parent.verticalCenter }
        spacing: bar.gap
        ToolButton { iconSource: Icons.link; label: "Copy link (Shift+C)"; onClicked: bar.copyRequested() }
        ToolButton { iconSource: Icons.external; label: "Open in browser (V) · background (B)"; onClicked: bar.openRequested(false) }
    }
    Text {
        anchors { left: actions.right; right: links.left; margins: 8; verticalCenter: parent.verticalCenter }
        horizontalAlignment: Text.AlignHCenter
        elide: Text.ElideRight
        visible: bar.readerLoading
        text: "Loading Reader View…"
        color: Theme.foreground; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(11)
    }
}
