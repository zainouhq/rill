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

    // Folder chevron rotates 90 degrees when expanded.
    Text {
        visible: row.isFolder
        x: 12 + row.indent - 2
        anchors.verticalCenter: parent.verticalCenter
        text: Icons.chevronRight
        color: Theme.darkForeground
        font.family: Theme.fontFamily; font.pixelSize: Style.px(10)
        rotation: model.expanded ? 90 : 0
        Behavior on rotation { NumberAnimation { duration: Style.d(180); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.easeOutQuint } }
        TapHandler { onTapped: row.toggled() }
    }
    // Favicon with glyph fallback.
    Item {
        visible: row.isFeed
        x: 12 + row.indent - 2
        width: 14; height: 14
        anchors.verticalCenter: parent.verticalCenter
        Image {
            id: iconImage
            anchors.fill: parent
            source: model.iconPath ? "file://" + model.iconPath : ""
            visible: status === Image.Ready && !model.hasError
            sourceSize: Qt.size(28, 28)
            smooth: true
        }
        Text {
            anchors.centerIn: parent
            visible: !iconImage.visible
            text: model.hasError ? Icons.warning : Icons.rss
            color: model.hasError ? Theme.red : Theme.darkForeground
            font.family: Theme.fontFamily; font.pixelSize: Style.px(11)
        }
    }
    Text {
        visible: row.isTag
        x: 12 + row.indent - 2
        width: 14
        horizontalAlignment: Text.AlignHCenter
        anchors.verticalCenter: parent.verticalCenter
        text: Icons.tag
        color: Theme.darkForeground
        font.family: Theme.fontFamily; font.pixelSize: Style.px(11)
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
