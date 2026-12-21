import QtQuick
import QtQuick.Controls.Basic as Controls
import Rill

Item {
    id: row
    required property int index
    required property var model
    property bool selected: false
    property bool paneFocused: false
    property bool moving: false
    readonly property bool focused: selected && paneFocused
    readonly property color surface: Qt.tint(Style.desktop.sidebarSurface, fill.color)
    readonly property color secondary: Style.readable(Theme.lightForeground, surface)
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
    readonly property real indent: Math.min(Math.max(0, model.depth - 1) * 20, Math.max(0, width - badge.width - 60 - Style.px(36)))
    readonly property bool macHeader: isAccount && Style.desktop.macOS
    height: macHeader ? Style.fit(79) : isAccount ? Style.fit(50)
            : Style.desktop.macOS ? Style.fit(isFolder ? 39 : 33)
            : Style.fit(model.kind === "smart" || isFolder ? 34 : 30)

    Controls.ToolTip.visible: model.hasError && hover.hovered
    Controls.ToolTip.text: model.errorText
    Controls.ToolTip.delay: 500

    Rectangle {
        id: fill
        anchors.fill: parent
        anchors.leftMargin: Style.desktop.macOS ? 9 : 0
        anchors.rightMargin: anchors.leftMargin
        radius: Style.desktop.selectionRadius
        border.width: Style.desktop.macOS && row.focused ? Style.desktop.focusWidth : 0
        border.color: Style.readable(Theme.accent, row.surface, 3)
        color: Style.rowFill(row.selected || row.moving, row.focused || row.moving, hover.hovered && row.model.viewKind >= 0)
        Behavior on color { ColorAnimation { duration: Style.d(Style.hover) } }
    }
    FocusInset { rowEdge: true; active: row.focused; color: Style.readable(Theme.accent, row.surface, 3) }
    HoverHandler { id: hover }
    Rectangle {
        visible: row.isAccount
        anchors { left: parent.left; right: parent.right; margins: 16 }
        y: 12; height: 1
        color: Style.divider
    }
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
        width: Style.desktop.macOS ? Style.fit(20) : 14; height: width
        source: {
            if (!row.isFeed || !row.model.iconPath) return ""
            // The cache path is a filename, including any literal %, # or ? in the profile directory.
            const path = encodeURI(row.model.iconPath).replace(/#/g, "%23").replace(/\?/g, "%3F")
            return (path.startsWith("/") ? "file://" : "file:///") + path
        }
        visible: status === Image.Ready && !row.model.hasError
        sourceSize: Qt.size(width * 2, height * 2)
        Accessible.ignored: true
    }
    Icon {
        id: symbol
        x: (row.isFolder ? 12 : 16) + row.indent
        anchors.verticalCenter: parent.verticalCenter
        visible: ready && !favicon.visible
        size: row.isFolder ? 14 : Style.desktop.macOS && row.isFeed ? Style.fit(20) : 16
        source: {
            if (row.isFolder) return Icons.chevronRight
            if (row.isFeed) return row.model.hasError ? Icons.warning : Icons.rss
            if (row.isTag) return Icons.tag
            if (row.model.kind === "smart")
                return row.model.viewKind === 2 ? Icons.bookmark : row.model.viewKind === 6 ? Icons.clock : Icons.inbox
            return ""
        }
        color: row.model.hasError ? Style.readable(Theme.red, row.surface, 3)
               : row.selected ? Style.readable(Theme.accent, row.surface, 3) : row.secondary
        rotation: row.isFolder && row.model.expanded ? 90 : 0
        Behavior on rotation { NumberAnimation { duration: Style.d(180); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint } }
        Accessible.ignored: !row.isFolder
        Accessible.role: Accessible.Button
        Accessible.name: row.isFolder ? (row.model.expanded ? "Collapse " : "Expand ") + row.model.title : ""
        Accessible.onPressAction: if (row.isFolder && row.index >= 0 && enabled && visible) row.toggled()
        TapHandler { enabled: row.isFolder; gesturePolicy: TapHandler.ReleaseWithinBounds; onTapped: row.toggled() }
    }
    Text {
        objectName: "sidebarLabel"
        anchors.verticalCenter: parent.verticalCenter
        anchors.verticalCenterOffset: row.macHeader ? -3 : row.isAccount ? 8 : 0
        x: row.isAccount ? 16 : symbol.x + symbol.width + (row.isFolder ? 8 : 10)
        width: Math.max(0, parent.width - x - 18 - (badge.visible ? badge.width : 0))
        elide: Text.ElideRight
        text: row.model.title
        textFormat: Text.PlainText                   // feed titles are untrusted: never markup
        maximumLineCount: 1
        color: row.macHeader ? Style.readable(Theme.brightForeground, row.surface) : row.isAccount ? row.secondary : row.model.hasError ? Style.readable(Theme.red, row.surface)
               : Style.readable(row.selected || row.isFolder ? Theme.brightForeground : Theme.foreground, row.surface)
        font.family: Style.desktop.uiFamily
        font.pixelSize: row.macHeader ? Style.px(23) : row.isAccount ? Style.px(11)
                        : Style.desktop.macOS ? Style.px(14) : Style.desktop.label.font.pixelSize
        font.weight: row.macHeader ? Font.Bold : row.isAccount || row.isFolder || row.selected ? Font.DemiBold
                     : Style.desktop.macOS ? Font.Medium : Font.Normal
        font.letterSpacing: row.isAccount && !Style.desktop.macOS ? 1 : 0
        font.capitalization: row.isAccount && !Style.desktop.macOS ? Font.AllUppercase : Font.MixedCase
    }
    Text {
        objectName: "accountSyncTime"
        visible: row.macHeader
        x: 16
        width: Math.max(0, parent.width - 32)
        anchors.bottom: parent.bottom
        anchors.bottomMargin: Style.fit(9)
        text: !visible ? "" : row.model.lastSyncAt > 0
              ? "Last synced " + Qt.formatDateTime(new Date(row.model.lastSyncAt * 1000), "ddd d MMM, HH:mm")
              : "Not yet synced"
        color: row.secondary
        font: Style.desktop.metadata.font
        elide: Text.ElideRight
    }
    Badge {
        id: badge
        anchors { right: parent.right; rightMargin: 12; verticalCenter: parent.verticalCenter }
        value: row.model.unreadCount
        visible: !row.isAccount
        color: row.selected ? Style.readable(Theme.accent, row.surface) : row.secondary
    }
    Rectangle { visible: row.model.hasError; width: 6; height: 6; anchors.right: parent.right; anchors.rightMargin: 4; anchors.verticalCenter: parent.verticalCenter; color: Theme.red }
    TapHandler { acceptedButtons: Qt.LeftButton; enabled: row.model.viewKind >= 0; onTapped: row.activated(); onDoubleTapped: if (row.isFolder) row.toggled() }
    TapHandler { acceptedButtons: Qt.RightButton; enabled: row.isFeed || row.isFolder || row.isTag || row.model.viewKind === 3; onTapped: function(eventPoint) { row.menuRequested(eventPoint.position.x, eventPoint.position.y) } }
}
