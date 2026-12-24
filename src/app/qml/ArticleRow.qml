import QtQuick
import Rill

// One article row. Horizontal drag or two-finger swipe reveals an action icon behind the row:
// right → toggle read, left → toggle star. Release past the threshold fires the action; the row springs back.
Item {
    id: row
    required property int index
    required property var model
    property bool selected: false
    property bool paneFocused: false
    readonly property bool focused: selected && paneFocused
    readonly property color surface: Qt.tint(Theme.background, fill.color)
    readonly property bool solid: focused && Style.desktop.macOS
    readonly property color secondary: solid ? "white" : Style.readable(Theme.lightForeground, surface)
    readonly property color accent: solid ? "white" : Style.readable(Theme.accent, surface, 3)
    // Read stories recede: every line of text fades to the same gray, and the pictures dim with it.
    property real readness: model.isRead ? 1 : 0
    Behavior on readness { NumberAnimation { duration: Style.d(Style.markRead); easing.type: Easing.BezierSpline; easing.bezierCurve: Style.almostLinear } }
    readonly property color readInk: Style.faded(solid ? "white" : Theme.foreground, surface)
    readonly property real pictureOpacity: 1 - 0.45 * readness
    function ink(color: color): color { return readness > 0 ? Style.mix(color, readInk, readness) : color }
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
            color: Style.readable(Theme.yellow, Theme.background, 3); size: 20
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
            id: fill
            anchors.fill: parent
            anchors.leftMargin: Style.desktop.macOS ? 7 : Style.desktop.windows ? 6 : 0
            anchors.rightMargin: anchors.leftMargin
            radius: Style.desktop.selectionRadius
            color: row.focused ? Style.desktop.storySelection : Style.rowFill(row.selected, false, hover.hovered)
            // White type and its solid Mac selection must switch together.
            Behavior on color {
                enabled: !Style.desktop.macOS
                ColorAnimation { duration: Style.d(Style.hover) }
            }
        }
        HoverHandler { id: hover }
        FocusInset {
            objectName: "storyEdge"
            rowEdge: true
            active: row.focused
            color: row.accent
            anchors.leftMargin: Style.desktop.windows ? fill.x : 0
            height: Style.desktop.windows ? Math.round(parent.height * 0.44) : parent.height
            anchors.topMargin: Math.floor((parent.height - height) / 2)
            radius: Style.desktop.windows ? width / 2 : 0
        }

        FeedIcon {
            id: feedIcon
            objectName: "storyFeedIcon"
            x: 16
            opacity: row.pictureOpacity
            y: Style.compactList ? Math.round((row.height - height) / 2) : details.y + 2
            path: row.model.iconPath || ""
            surface: row.surface
            symbolColor: row.secondary
        }
        StoryThumbnail {
            id: thumbnail
            objectName: "storyThumbnail"
            anchors { right: parent.right; rightMargin: 18; verticalCenter: parent.verticalCenter }
            width: 64; height: width
            opacity: row.pictureOpacity
            visible: ready
            readonly property bool allowed: Style.desktop.macOS && !Style.compactList && row.visible && row.width >= Style.fit(300)
                                             && App.settings.storyThumbnails && App.settings.remoteImages
            source: allowed && row.model.articleId ? App.storyThumbnail(row.model.articleId) : ""
        }
        Item {
            id: details
            x: feedIcon.x + feedIcon.width + 10
            y: Math.max(0, Math.floor((row.height - (Style.compactList ? height : Math.max(height, Style.desktop.rowTextHeight + (Style.desktop.macOS ? 4 : 0)))) / 2))
            width: Math.max(0, parent.width - x - 16 - (thumbnail.visible ? thumbnail.width + 14 : 0))
            height: metadata.height + spacing + title.height + (summary.visible ? spacing + summary.height : 0)
            readonly property int spacing: Style.compactList ? 2 : Style.desktop.macOS ? 6 : 4
            // Fallback fonts can exceed the measured UI font. Keep the common
            // height and at least two pixels of padding above and below the text.
            readonly property real bodyHeight: Math.max(1, Style.rowHeight - metadata.height - spacing - 4)
            Item {
                id: metadata
                y: Style.compactList ? title.height + details.spacing : 0
                width: parent.width
                height: Math.max(Style.desktop.metadataHeight, sourceText.implicitHeight, stamp.implicitHeight)
                component MetadataText: Text {
                    anchors.verticalCenter: parent.verticalCenter
                    font: Style.desktop.metadata.font
                    textFormat: Text.PlainText
                    maximumLineCount: 1
                    // Some fallback fonts reserve more than half the compact row
                    // for one metadata line. Trim their leading evenly on both sides.
                    readonly property real extraLeading: Style.compactList
                        ? Math.max(0, Style.desktop.metadata.boundingRect(text.slice(0, 64)).height - Style.fit(18)) : 0
                    lineHeightMode: extraLeading > 0 ? Text.FixedHeight : Text.ProportionalHeight
                    lineHeight: extraLeading > 0 ? Style.fit(18) : 1
                    topPadding: -Math.round(extraLeading / 2)
                    bottomPadding: -topPadding
                }
                MetadataText {
                    id: sourceText
                    objectName: "storySource"
                    width: Math.max(0, (hiddenTag.visible ? hiddenTag.x : star.x) - 6)
                    text: row.model.feedTitle || ""
                    color: row.ink(row.focused && !row.solid ? Style.readable(Theme.accent, row.surface) : row.secondary)
                    elide: Text.ElideRight
                }
                // Shown only while Settings lists hidden articles.
                Text {
                    id: hiddenTag
                    objectName: "hiddenTag"
                    anchors { right: star.left; rightMargin: 6; verticalCenter: parent.verticalCenter }
                    visible: row.model.hiddenByRule === true
                    // Preserve a recognizable source beside a long date at large type.
                    readonly property bool compact: visible && star.x < Style.px(36) + 12 + eye.width + 4 +
                                                                     Style.desktop.metadata.advanceWidth("Hidden")
                    text: compact ? "" : "Hidden"
                    Accessible.name: "Hidden"
                    leftPadding: eye.width + (compact ? 0 : 4)
                    width: compact ? eye.width : implicitWidth
                    font: Style.desktop.metadata.font
                    color: row.ink(row.secondary)
                    Icon { id: eye; anchors.verticalCenter: parent.verticalCenter; source: Icons.eyeSlash; size: 14; color: hiddenTag.color }
                }
                Icon {
                    id: star
                    objectName: "storyStar"
                    anchors { right: stamp.left; rightMargin: 8; verticalCenter: parent.verticalCenter }
                    source: Icons.star
                    size: Math.min(20, Style.fit(14))
                    color: row.solid ? "white" : Style.readable(Theme.yellow, row.surface, 3)
                    opacity: row.model.isStarred ? 1 : 0
                    Behavior on opacity { NumberAnimation { duration: Style.d(Style.markRead) } }
                }
                MetadataText {
                    id: stamp
                    objectName: "storyTime"
                    anchors.right: parent.right
                    text: Style.relativeTime(row.model.publishedAt)
                    color: row.ink(row.secondary)
                }
            }
            // Only the escaped search result can carry markup. Keep matched words
            // distinct even in fonts which map semibold and bold to the same face.
            Text {
                id: title
                objectName: "storyTitle"
                y: Style.compactList ? 0 : metadata.height + details.spacing
                width: parent.width
                text: row.model.highlightedTitle || row.model.title || ""
                textFormat: row.model.highlightedTitle ? Text.StyledText : Text.PlainText
                color: row.ink(row.solid ? "white" : Style.readable(Theme.brightForeground, row.surface))
                font.family: Style.desktop.uiFamily
                font.pixelSize: Style.desktop.title.font.pixelSize
                font.weight: row.model.highlightedTitle && text.includes("<b>") ? Font.Normal
                           : Style.desktop.macOS && row.model.isRead ? Font.Medium : Font.DemiBold
                wrapMode: Style.compactList ? Text.NoWrap : Text.Wrap
                maximumLineCount: Style.compactList ? 1 : 2
                // Allow a tall fallback face to use the available leading, but
                // keep room for both lines. Bound the sample even for huge titles.
                readonly property real naturalLineHeight: Math.max(Style.desktop.title.height,
                    Style.desktop.title.boundingRect((row.model.title || "").slice(0, 64)).height)
                lineHeight: Math.min(1, details.bodyHeight / (maximumLineCount * naturalLineHeight))
                height: Math.min(implicitHeight, details.bodyHeight)
                fontSizeMode: Text.VerticalFit
                minimumPixelSize: Style.px(10)
                elide: Text.ElideRight
            }
            Text {
                id: summary
                objectName: "storySummary"
                y: title.y + title.height + details.spacing
                width: parent.width
                visible: !Style.compactList && text.length > 0 && title.lineCount === 1
                         && title.height + details.spacing + implicitHeight <= details.bodyHeight
                text: row.model.summary || ""
                textFormat: Text.PlainText
                color: row.ink(row.secondary)
                font: Style.desktop.label.font
                elide: Text.ElideRight
                maximumLineCount: 1
            }
        }
        Rectangle {
            anchors { bottom: parent.bottom; left: parent.left; right: parent.right }
            anchors.leftMargin: Style.desktop.macOS ? details.x : 0
            anchors.rightMargin: Style.desktop.macOS ? 16 : 0
            visible: !row.solid
            height: 1; color: Theme.withAlpha(Theme.foreground, 0.10)
        }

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
