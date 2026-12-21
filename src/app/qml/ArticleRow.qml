import QtQuick
import Rill

// One article row. Horizontal drag or two-finger swipe reveals an action icon behind the row:
// right → toggle read, left → toggle star. Release past the threshold fires the action; the row springs back.
Item {
    id: row
    required property int index
    required property var model
    property bool selected: false
    property real offset: 0                                  // current horizontal displacement of the content
    property bool wheelActive: false                         // true while a horizontal wheel/trackpad swipe is in flight
    readonly property real revealProgress: Math.min(1, Math.abs(offset) / Style.swipeThreshold())
    readonly property bool overshoot: Math.abs(offset) >= Style.swipeThreshold()
    readonly property alias contentX: content.x
    signal activated()
    signal readToggled()
    signal starToggled()
    signal menuRequested(real x, real y)                     // a right-click, at this point in the row

    height: Style.rowHeight
    clip: true

    // Resolve only during a gesture, not for each delegate while scrolling.
    readonly property var swipeActions: (drag.active || wheelActive) && model.accountId ? App.accountDetails(model.accountId) : ({})
    function swipeOffset(dx) {
        return Math.max(swipeActions.canStar ? -140 : 0, Math.min(swipeActions.canMarkRead ? 140 : 0, dx))
    }
    function actionFor(dx) {
        if (dx >= Style.swipeThreshold()) return "read"
        if (dx <= -Style.swipeThreshold()) return "star"
        return ""
    }
    function finishDrag(dx) {
        const action = actionFor(dx)
        if (action === "read") readToggled()
        else if (action === "star") starToggled()
        offset = 0
    }

    // Behind-row icons.
    Item {
        anchors.fill: parent
        Icon {
            anchors.verticalCenter: parent.verticalCenter; x: 20
            source: row.model.isRead ? Icons.circle : Icons.check
            color: Theme.accent; size: 20
            opacity: row.offset > 0 ? row.revealProgress : 0
            scale: row.offset > 0 ? (row.overshoot ? 1.15 : 0.6 + 0.4 * row.revealProgress) : 0.6
            Behavior on scale { NumberAnimation { duration: Style.d(40) } }
        }
        Icon {
            anchors.verticalCenter: parent.verticalCenter; anchors.right: parent.right; anchors.rightMargin: 20
            source: row.model.isStarred ? Icons.starOutline : Icons.star
            color: Theme.yellow; size: 20
            opacity: row.offset < 0 ? row.revealProgress : 0
            scale: row.offset < 0 ? (row.overshoot ? 1.15 : 0.6 + 0.4 * row.revealProgress) : 0.6
            Behavior on scale { NumberAnimation { duration: Style.d(40) } }
        }
    }

    Rectangle {
        id: content
        width: parent.width; height: parent.height
        x: row.offset
        color: Theme.background
        Behavior on x { enabled: !drag.active && !row.wheelActive && !Style.reduceMotion; SpringAnimation { spring: Style.spring; damping: Style.damping; epsilon: Style.epsilon } }

        Rectangle {
            anchors.fill: parent
            radius: Style.desktop.selectionRadius
            color: row.selected ? Style.desktop.selectionFill : Theme.withAlpha(Theme.foreground, hover.hovered ? Style.fillHover : 0)
            Behavior on color { ColorAnimation { duration: Style.d(Style.hover) } }
        }
        HoverHandler { id: hover }

        Rectangle {
            width: 8; height: 8; x: 12; y: 16
            color: Theme.accent
            opacity: row.model.isRead ? 0 : 1
            scale: row.model.isRead ? 0.4 : 1
            Behavior on opacity { NumberAnimation { duration: Style.d(Style.dot); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.almostLinear } }
            Behavior on scale { NumberAnimation { duration: Style.d(Style.dot); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.almostLinear } }
        }
        Column {
            x: 28; y: 10; width: parent.width - 40 - star.width; spacing: 3
            Row {
                width: parent.width; spacing: 6
                Text { text: row.model.feedTitle || ""; textFormat: Text.PlainText; color: Theme.darkForeground; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(11); elide: Text.ElideRight
                       width: Math.max(0, parent.width - stamp.width - 6 - (hiddenTag.visible ? hiddenTag.width + 6 : 0)) }
                // Shown only while Settings lists hidden articles.
                Text {
                    id: hiddenTag
                    objectName: "hiddenTag"
                    visible: row.model.hiddenByRule === true
                    text: "Hidden"; leftPadding: eye.width + 4
                    font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(11)
                    color: Theme.darkForeground
                    Icon { id: eye; anchors.verticalCenter: parent.verticalCenter; source: Icons.eyeSlash; size: 14; color: hiddenTag.color }
                }
                Text { id: stamp; text: Style.relativeTime(row.model.publishedAt); color: Theme.darkForeground; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(11) }
            }
            // highlightedTitle is escaped HTML with <b> around search matches; anything else is plain text.
            // `|| ""`: a removed row animating out (remove transition) has no role data left.
            Text { width: parent.width; text: row.model.highlightedTitle || row.model.title || ""; textFormat: row.model.highlightedTitle ? Text.StyledText : Text.PlainText
                   color: row.model.isRead ? Theme.foreground : Theme.brightForeground; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(13); wrapMode: Text.WordWrap; maximumLineCount: 2; elide: Text.ElideRight }
            Text { width: parent.width; text: row.model.summary || ""; textFormat: Text.PlainText; color: Theme.lightForeground; font.family: Style.desktop.uiFamily; font.pixelSize: Style.px(11); elide: Text.ElideRight }
        }
        Icon { id: star; anchors.right: parent.right; anchors.rightMargin: 10; y: 10; source: Icons.star; size: 14; color: Theme.yellow
               opacity: row.model.isStarred ? 1 : 0; Behavior on opacity { NumberAnimation { duration: Style.d(Style.dot) } } }
        Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.withAlpha(Theme.foreground, 0.08) }

        TapHandler { acceptedButtons: Qt.LeftButton; onTapped: row.activated() }
        TapHandler { acceptedButtons: Qt.RightButton; onTapped: eventPoint => row.menuRequested(eventPoint.position.x, eventPoint.position.y) }
        DragHandler {
            id: drag
            target: null
            xAxis.enabled: true; yAxis.enabled: false
            onTranslationChanged: if (active) row.offset = row.swipeOffset(translation.x)
            onActiveChanged: if (!active) row.finishDrag(row.offset)
        }
        WheelHandler {
            acceptedDevices: PointerDevice.TouchPad
            orientation: Qt.Horizontal
            blocking: false
            onWheel: function(event) {
                const dx = event.pixelDelta.x !== 0 ? event.pixelDelta.x : event.angleDelta.x / 4
                const dy = event.pixelDelta.y !== 0 ? event.pixelDelta.y : event.angleDelta.y / 4
                // Only a swipe with dominant horizontal intent reveals the action icons; a mostly
                // vertical scroll (the common case) passes through to the list undisturbed.
                if (Math.abs(dx) <= Math.abs(dy)) return
                row.wheelActive = true
                row.offset = row.swipeOffset(row.offset + dx)
                release.restart()
            }
        }
        Timer { id: release; interval: 150; onTriggered: { row.wheelActive = false; row.finishDrag(row.offset) } }
    }
}
