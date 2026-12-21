import QtQuick
import QtQuick.Controls.Basic as Controls
import Rill

Item {
    id: row
    required property int index
    required property var model
    property bool selected: false
    property bool invalidTarget: false
    property string dropPosition: ""
    signal activated()
    signal toggled()
    signal menuRequested(real x, real y)

    readonly property bool isAccount: model.kind === "account"
    readonly property bool isFolder: model.kind === "folder"
    readonly property bool isFeed: model.kind === "feed"
    readonly property bool isTag: model.kind === "tag"
    // Leave space for the label and badge even at the deepest supported level.
    readonly property real indent: Math.min(model.depth * 14, Math.max(0, width - badge.width - 50 - Style.px(36)))
    height: isAccount ? Style.accountHeaderHeight : Style.sidebarRowHeight

    Controls.ToolTip.visible: model.hasError && hover.hovered
    Controls.ToolTip.text: model.errorText
    Controls.ToolTip.delay: 500

    Rectangle {
        anchors.fill: parent
        color: Theme.foreground
        opacity: row.selected ? Style.fillSelected : hover.hovered && model.viewKind >= 0 ? Style.fillHover : 0
        Behavior on opacity { NumberAnimation { duration: Style.d(Style.hover) } }
    }
    HoverHandler { id: hover }
    Rectangle {
        anchors.fill: parent
        color: "transparent"
        border.color: Theme.red
        visible: row.invalidTarget
    }
    Rectangle {
        visible: row.dropPosition !== ""
        readonly property bool into: row.dropPosition === "inside" || row.dropPosition === "root"
        x: row.isAccount ? 4 : row.indent + 8
        width: Math.max(0, parent.width - x - 4)
        height: into ? row.height : 2
        y: row.dropPosition === "after" ? row.height - height : 0
        color: into ? Theme.withAlpha(Theme.accent, Style.fillSelected) : Theme.accent
        border.color: Theme.accent
    }

    // Keep a feed's own colors. A missing or unreadable image falls back to RSS.
    Image {
        id: favicon
        anchors.centerIn: symbol
        width: 14; height: 14
        source: {
            if (!row.isFeed || !model.iconPath) return ""
            // The cache path is a filename, including any literal %, # or ? in the profile directory.
            const path = encodeURI(model.iconPath).replace(/#/g, "%23").replace(/\?/g, "%3F")
            return (path.startsWith("/") ? "file://" : "file:///") + path
        }
        visible: status === Image.Ready && !model.hasError
        sourceSize: Qt.size(28, 28)
        Accessible.ignored: true
    }
    Icon {
        id: symbol
        x: 10 + row.indent
        anchors.verticalCenter: parent.verticalCenter
        visible: ready && !favicon.visible
        source: {
            if (row.isFolder) return Icons.chevronRight
            if (row.isFeed) return model.hasError ? Icons.warning : Icons.rss
            if (row.isTag) return Icons.tag
            if (model.kind === "smart")
                return model.viewKind === 2 ? Icons.bookmark : model.viewKind === 6 ? Icons.clock : Icons.inbox
            return ""
        }
        color: model.hasError ? Theme.red : Theme.darkForeground
        rotation: row.isFolder && model.expanded ? 90 : 0
        Behavior on rotation { NumberAnimation { duration: Style.d(180); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint } }
        Accessible.ignored: !row.isFolder
        Accessible.role: Accessible.Button
        Accessible.name: row.isFolder ? (model.expanded ? "Collapse " : "Expand ") + model.title : ""
        Accessible.onPressAction: if (row.isFolder && row.index >= 0 && enabled && visible) row.toggled()
        TapHandler { enabled: row.isFolder; gesturePolicy: TapHandler.ReleaseWithinBounds; onTapped: row.toggled() }
    }
    Text {
        anchors.verticalCenter: parent.verticalCenter
        x: row.isAccount ? 12 : 12 + row.indent + 18
        width: Math.max(0, parent.width - x - 20 - (badge.visible ? badge.width : 0))
        elide: Text.ElideRight
        text: model.title
        textFormat: Text.PlainText                   // feed titles are untrusted: never markup
        color: row.isAccount ? Theme.darkForeground : model.hasError ? Theme.red : model.unreadCount > 0 ? Theme.brightForeground : Theme.foreground
        font.family: Style.desktop.uiFamily
        font.pixelSize: Style.px(row.isAccount ? 11 : 13)
        font.bold: row.isAccount
        font.capitalization: row.isAccount ? Font.AllUppercase : Font.MixedCase
    }
    Badge { id: badge; anchors.right: parent.right; anchors.rightMargin: 10; anchors.verticalCenter: parent.verticalCenter; value: model.unreadCount; visible: !row.isAccount }
    Rectangle { visible: model.hasError; width: 6; height: 6; anchors.right: parent.right; anchors.rightMargin: 4; anchors.verticalCenter: parent.verticalCenter; color: Theme.red }
    TapHandler { acceptedButtons: Qt.LeftButton; enabled: model.viewKind >= 0; onTapped: row.activated(); onDoubleTapped: if (row.isFolder) row.toggled() }
    TapHandler { acceptedButtons: Qt.RightButton; enabled: row.isFeed || row.isFolder || row.isTag || row.model.viewKind === 3; onTapped: function(eventPoint) { row.menuRequested(eventPoint.position.x, eventPoint.position.y) } }
}
