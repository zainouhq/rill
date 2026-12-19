import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Quickshell
import qs.Commons
import qs.Commons as Commons
import qs.Ui
import "Model.js" as Model

// Rill's unread stories in the Omarchy bar: the count beside an RSS glyph, and a keyboard panel listing the
// newest unread stories of all accounts, one account or one feed. Everything comes from Rill's documented
// command line (RillClient.qml). Text from feeds is shown as plain text only.
Panel {
  id: root
  moduleName: "zainou.rill"
  ipcTarget: "zainou.rill"
  manageIpc: false

  implicitWidth: button.implicitWidth
  implicitHeight: button.implicitHeight

  readonly property color foreground: bar ? bar.foreground : Commons.Color.foreground
  readonly property color urgent: bar ? bar.urgent : Commons.Color.urgent
  // Secondary text by transparency, so it recedes on light and dark themes alike.
  readonly property color dim: Qt.rgba(foreground.r, foreground.g, foreground.b, 0.62)
  readonly property string fontFamily: bar ? bar.fontFamily : Style.font.family
  readonly property bool showCount: setting("showCount", true) !== false

  readonly property string glyphRss: "\u{F046B}"
  readonly property string glyphStar: "\u{F04CE}"
  readonly property string glyphStarOutline: "\u{F04D2}"
  readonly property string glyphRead: "\u{F012C}"
  readonly property string glyphRefresh: "\u{F0450}"
  readonly property string glyphOpen: "\u{F03CC}"
  readonly property string glyphAlert: "\u{F05D6}"

  // The keyboard cursor: the header's controls, or a story and one of its buttons. A story is followed by
  // its ID, since reading one removes its row.
  property bool cursorActive: false
  property string focusSection: "stories"
  property int headerIndex: 0
  property string selectedId: ""
  property int storyStop: 0          // 0 the story, 1 star, 2 mark read
  readonly property int storyIndex: indexOf(selectedId)
  property int lastStoryIndex: -1    // where the selected story was, for when a poll removes it
  readonly property var headerStops: ["filter", "refresh", "rill"]

  readonly property bool unavailable: rill.problem !== ""
  readonly property string countText: rill.problem === "" ? Model.countLabel(rill.unread, rill.unreadCapped) : ""
  readonly property string filterLabel: {
    var f = rill.filter
    if (f.feed !== "") return rill.feedTitles[f.feed] || strings.t("filter.feed")
    for (var i = 0; i < rill.accounts.length; i++) if (rill.accounts[i].id === f.account) return rill.accounts[i].name
    return strings.t("filter.all")
  }

  Commons.Translations { id: strings; directory: Qt.resolvedUrl("i18n") }

  RillClient {
    id: rill
    settings: root.settings || ({})
    // The bar hidden or the session locked: nothing to show, so nothing to ask.
    active: !root.bar || (!root.bar.barHidden && !root.bar.sessionLocked)
    onLibraryChanged: root.tellOtherCopies()
  }

  // The bar keeps one copy of this widget per monitor. After an action here, the others update too.
  function tellOtherCopies() {
    var copies = root.bar && typeof root.bar.moduleWidgets === "function" ? root.bar.moduleWidgets(root.moduleName) : []
    for (var i = 0; i < copies.length; i++)
      if (copies[i] !== root && typeof copies[i].libraryChangedElsewhere === "function") copies[i].libraryChangedElsewhere()
  }
  function libraryChangedElsewhere() { rill.requestUpdate() }

  function indexOf(id) {
    for (var i = 0; i < rill.stories.length; i++) if (rill.stories[i].id === id) return i
    return -1
  }
  function selectedStory() { return storyIndex >= 0 ? rill.stories[storyIndex] : null }
  function problemText() {
    switch (rill.problem) {
    case "missing": return Model.fill(strings.t("problem.missing"), [rill.cfg.command])
    case "unsupported": return strings.t("problem.unsupported")
    case "malformed": return strings.t("problem.malformed")
    case "timeout": return strings.t("problem.timeout")
    case "failed": return rill.problemDetail !== "" ? rill.problemDetail : strings.t("problem.failed")
    }
    return ""
  }
  function noticeText() {
    var n = rill.notice
    if (!n) return ""
    if (n.code === "refreshed") return strings.t("notice.refreshed")
    if (n.code === "refreshFailed") return Model.fill(strings.tn("notice.refreshFailed", n.names.length), [n.names.join(", ")])
    if (n.code === "timeout") return strings.t("problem.timeout")
    if (n.code === "missing") return Model.fill(strings.t("problem.missing"), [rill.cfg.command])
    if (n.code === "unsupported") return strings.t("problem.unsupported")
    if (n.code === "openUnsupported") return strings.t("notice.openUnsupported")
    return n.detail ? n.detail : strings.t("notice.failed")
  }
  function ageText(publishedAt) {
    var a = Model.age(publishedAt, Math.floor(Date.now() / 1000))
    if (a.unit === "now") return strings.t("age.now")
    return strings.tn("age." + a.unit, a.value).arg(Commons.I18n.formatNumber(a.value))
  }
  // The bar's tooltip names the filter; the panel's dropdown shows it already.
  function tooltip(withFilter) {
    if (root.unavailable) return root.problemText()
    if (!rill.loaded) return strings.t("loading")
    var count = rill.unreadCapped ? root.countText : Commons.I18n.formatNumber(rill.unread)
    if (withFilter === false) return Model.fill(strings.tn("panel.unread", rill.unread), [count])
    return Model.fill(strings.tn("tooltip.unread", rill.unread), [count, root.filterLabel])
  }

  // The shell's own notifications show the body as plain text. Without them, the command reads markup unless
  // told the body is plain.
  function notify(text) {
    if (typeof IpcRegistry !== "undefined" && IpcRegistry.call("notifications", "notify", ["Rill", text, "normal"]).ran) return
    Util.execArgv(["omarchy-notification-send", "-u", "normal", "--body-text", text, "Rill"])
  }

  // Bare `rill` starts the window, or brings an open one forward.
  function openRill() {
    var argv = [rill.cfg.command]
    if (rill.cfg.database !== "") argv.push("--db", rill.cfg.database)
    Util.execArgv(argv)
    root.close()
  }
  function openStory(story) {
    if (!story) return
    if (rill.open(story.id)) root.close()
  }
  function toggleStar(story) { if (story) rill.star(story.id, !story.starred) }
  // The cursor moves to the next story on the same button, so pressing Enter on "mark read" again reads that
  // one too, as holding m does. Removing the row resets the button, as a poll does: put it back.
  function markRead(story) {
    if (!story) return
    var next = rill.stories[storyIndex + 1] || rill.stories[storyIndex - 1] || null
    var stop = root.storyStop
    if (!rill.markRead(story.id)) return
    root.selectedId = next ? next.id : ""
    root.storyStop = next ? stop : 0
  }

  function moveCursor(dx, dy) {
    if (!root.cursorActive) { root.cursorActive = true; ensureCursor(); return }
    if (root.focusSection === "header") {
      if (dx !== 0) root.headerIndex = Math.max(0, Math.min(root.headerStops.length - 1, root.headerIndex + dx))
      else if (dy > 0 && rill.stories.length > 0) { root.focusSection = "stories"; root.selectedId = rill.stories[0].id; root.storyStop = 0 }
      return
    }
    if (dx !== 0) { root.storyStop = Math.max(0, Math.min(2, root.storyStop + dx)); return }
    var i = root.storyIndex + dy
    if (i < 0) { root.focusSection = "header"; return }
    if (i < rill.stories.length) root.selectedId = rill.stories[i].id
  }
  function ensureCursor() {
    if (root.focusSection !== "stories") return
    var keep = Model.keepSelection(rill.stories, root.selectedId, root.lastStoryIndex, root.storyStop)
    root.selectedId = keep.id
    root.storyStop = keep.stop
    if (keep.id === "") root.focusSection = "header"
  }
  function activateCursor() {
    if (!root.cursorActive) return
    if (root.focusSection === "header") {
      var stop = root.headerStops[root.headerIndex]
      if (stop === "filter") { if (root.filterDropdown) root.filterDropdown.open() }
      else if (stop === "refresh") rill.refresh()
      else root.openRill()
      return
    }
    var story = root.selectedStory()
    if (root.storyStop === 1) root.toggleStar(story)
    else if (root.storyStop === 2) root.markRead(story)
    else root.openStory(story)
  }
  function hasStop(section, index, stop) {
    if (!root.cursorActive || root.focusSection !== section) return false
    return section === "header" ? root.headerIndex === index : root.storyIndex === index && root.storyStop === stop
  }

  readonly property Item filterDropdown: panel.loadedContent ? panel.loadedContent.filterDropdown : null
  readonly property Item storyList: panel.loadedContent ? panel.loadedContent.storyList : null

  onOpenedChanged: {
    if (!opened) return
    root.cursorActive = false
    root.focusSection = "stories"
    root.storyStop = 0
    root.selectedId = rill.stories.length > 0 ? rill.stories[0].id : ""
    rill.reloadLists()
    Qt.callLater(function() { if (panel.loadedContent) panel.loadedContent.forceActiveFocus() })
  }
  Connections {
    target: rill
    function onStoriesChanged() { if (root.opened) root.ensureCursor() }
    // Opening a story closes the panel, and a refresh can start from the bar: say what went wrong anyway.
    function onNoticeChanged() {
      if (!rill.notice || rill.notice.code === "refreshed" || root.opened) return
      root.notify(root.noticeText())
    }
  }
  onStoryIndexChanged: {
    if (root.storyIndex < 0) return
    root.lastStoryIndex = root.storyIndex
    if (root.storyList) root.storyList.positionViewAtIndex(root.storyIndex, ListView.Contain)
  }

  ShellIpc {
    target: root.ipcTarget
    function open(): void { root.open() }
    function close(): void { root.close() }
    function show(): void { root.open() }
    function hide(): void { root.close() }
    function toggle(): void { root.toggle() }
    function refresh(): string { return rill.refresh() ? "ok" : "busy" }
    function unread(): string { return String(rill.unread) }
  }

  BarIconButton {
    id: button
    anchors.fill: parent
    bar: root.bar
    text: root.unavailable ? root.glyphAlert : root.glyphRss
    labelText: root.showCount && !(root.bar && root.bar.vertical) ? root.countText : ""
    dimmed: root.unavailable || (rill.loaded && rill.unread === 0)
    tooltipText: root.tooltip()
    onPressed: function(buttonCode) {
      if (buttonCode === Qt.RightButton) rill.refresh()
      else if (buttonCode === Qt.MiddleButton) root.openRill()
      else root.toggle()
    }
  }

  KeyboardPanel {
    id: panel
    anchorItem: button
    owner: root
    bar: root.bar
    open: root.opened
    focusTarget: panel.loadedContent
    contentWidth: panel.fittedContentWidth(Style.space(420))
    contentHeight: panel.fittedContentHeight(panel.loadedContentHeight)

    content: PanelKeyCatcher {
      id: keys
      property alias filterDropdown: filter
      property alias storyList: list
      implicitHeight: column.implicitHeight
      anchors.fill: parent
      blocked: filter.popupOpen
      onMoveRequested: function(dx, dy) { root.moveCursor(dx, dy) }
      onActivateRequested: root.activateCursor()
      onDeleteRequested: {
        if (!root.cursorActive) root.moveCursor(0, 0)
        else if (root.focusSection === "stories") root.markRead(root.selectedStory())
      }
      onCloseRequested: root.close()
      onTabRequested: function(direction) { root.switchPanel(direction) }
      onTextKey: function(t) {
        var k = t.toLowerCase()
        // A story's keys act only on a story the cursor shows: the first press shows it, as a move does, and
        // they do nothing while the cursor is on the header.
        if ((k === "s" || k === "m" || k === "o") && !root.cursorActive) { root.moveCursor(0, 0); return }
        if ((k === "s" || k === "m" || k === "o") && root.focusSection !== "stories") return
        if (k === "s") root.toggleStar(root.selectedStory())
        else if (k === "m") root.markRead(root.selectedStory())
        else if (k === "o") root.openStory(root.selectedStory())
        else if (k === "r") rill.refresh()
        else if (k === "f") filter.open()
        else if (k === "w") root.openRill()
      }

      ColumnLayout {
        id: column
        anchors.fill: parent
        spacing: Style.space(10)

        RowLayout {
          Layout.fillWidth: true
          spacing: Style.space(8)

          ColumnLayout {
            Layout.fillWidth: true
            spacing: Style.space(2)
            Text {
              textFormat: Text.PlainText
              text: "Rill"
              color: root.foreground
              font.family: root.fontFamily
              font.pixelSize: Style.font.subtitle
              font.bold: true
            }
            Text {
              Layout.fillWidth: true
              textFormat: Text.PlainText
              text: rill.refreshing ? strings.t("refreshing") : root.tooltip(false)
              color: root.unavailable ? root.urgent : root.dim
              font.family: root.fontFamily
              font.pixelSize: Style.font.bodySmall
              elide: Text.ElideRight
            }
          }

          SearchableDropdown {
            id: filter
            Layout.preferredWidth: Style.space(150)
            showLabel: false
            label: strings.t("filter.label")
            fontFamily: root.fontFamily
            foreground: root.foreground
            placeholderText: strings.t("filter.search")
            emptyText: strings.t("filter.none")
            options: Model.filterOptions(rill.accounts, rill.feeds, function(key, fallback) { return strings.t(key) || fallback })
            value: Model.filterValue(rill.filter)
            hasCursor: root.hasStop("header", 0)
            onHovered: function(on) { if (on) { root.cursorActive = true; root.focusSection = "header"; root.headerIndex = 0 } }
            onChanged: function(v) { rill.setFilter(Model.filterFrom(v, rill.feeds)) }
          }

          PanelActionButton {
            iconText: root.glyphRefresh
            tooltipText: strings.t("action.refresh")
            foreground: root.foreground
            fontFamily: root.fontFamily
            enabled: !rill.refreshing
            hasCursor: root.hasStop("header", 1)
            onHovered: function(on) { if (on) { root.cursorActive = true; root.focusSection = "header"; root.headerIndex = 1 } }
            onClicked: rill.refresh()
          }

          PanelActionButton {
            iconText: root.glyphOpen
            tooltipText: strings.t("action.openRill")
            foreground: root.foreground
            fontFamily: root.fontFamily
            hasCursor: root.hasStop("header", 2)
            onHovered: function(on) { if (on) { root.cursorActive = true; root.focusSection = "header"; root.headerIndex = 2 } }
            onClicked: root.openRill()
          }
        }

        Text {
          Layout.fillWidth: true
          visible: text !== ""
          textFormat: Text.PlainText
          text: root.noticeText()
          color: rill.notice && rill.notice.code !== "refreshed" ? root.urgent : root.dim
          font.family: root.fontFamily
          font.pixelSize: Style.font.bodySmall
          wrapMode: Text.WordWrap
        }

        Text {
          Layout.fillWidth: true
          visible: root.unavailable || (rill.loaded && rill.stories.length === 0) || (!rill.loaded && !root.unavailable)
          textFormat: Text.PlainText
          text: root.unavailable ? root.problemText() : rill.loaded ? strings.t("empty") : strings.t("loading")
          color: root.unavailable ? root.urgent : root.dim
          font.family: root.fontFamily
          font.pixelSize: Style.font.body
          wrapMode: Text.WordWrap
          horizontalAlignment: root.unavailable ? Text.AlignLeft : Text.AlignHCenter
          topPadding: Style.space(6)
          bottomPadding: Style.space(6)
        }

        ListView {
          id: list
          visible: !root.unavailable && rill.stories.length > 0
          Layout.fillWidth: true
          Layout.preferredHeight: Math.min(contentHeight, Style.space(420))
          Layout.maximumHeight: Math.min(contentHeight, Style.space(420))
          clip: true
          spacing: Style.space(4)
          model: rill.stories
          reuseItems: true
          boundsBehavior: Flickable.StopAtBounds
          interactive: contentHeight > height
          // A new list from a poll must not scroll it back to the top under the user.
          property real rememberedY: 0
          onContentYChanged: if (moving || dragging) rememberedY = contentY
          onModelChanged: contentY = Math.max(0, Math.min(rememberedY, Math.max(0, contentHeight - height)))
          ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

          delegate: StoryRow {
            required property var modelData
            required property int index
            width: list.width
            story: modelData
            rowIndex: index
          }
        }
      }
    }
  }

  component StoryRow: CursorSurface {
    id: row
    property var story: null
    property int rowIndex: 0
    foreground: root.foreground
    hasCursor: root.hasStop("stories", rowIndex, 0)
    implicitHeight: Math.max(texts.implicitHeight, starButton.implicitHeight) + Style.spacing.rowPaddingX

    MouseArea {
      anchors.fill: parent
      hoverEnabled: true
      cursorShape: Qt.PointingHandCursor
      onContainsMouseChanged: if (containsMouse) { root.cursorActive = true; root.focusSection = "stories"; root.selectedId = row.story.id; root.storyStop = 0 }
      onClicked: root.openStory(row.story)
    }

    RowLayout {
      anchors.left: parent.left
      anchors.right: parent.right
      anchors.verticalCenter: parent.verticalCenter
      anchors.leftMargin: Style.space(10)
      anchors.rightMargin: Style.space(6)
      spacing: Style.space(8)

      ColumnLayout {
        id: texts
        Layout.fillWidth: true
        spacing: Style.space(1)
        Text {
          Layout.fillWidth: true
          textFormat: Text.PlainText
          text: row.story && row.story.title !== "" ? row.story.title : strings.t("story.untitled")
          color: root.foreground
          font.family: root.fontFamily
          font.pixelSize: Style.font.body
          elide: Text.ElideRight
          maximumLineCount: 2
          wrapMode: Text.Wrap
        }
        Text {
          Layout.fillWidth: true
          textFormat: Text.PlainText
          text: row.story ? Model.fill(strings.t("story.meta"), [rill.feedTitles[row.story.feedId] || strings.t("story.unknownFeed"),
                                                                 root.ageText(row.story.publishedAt)]) : ""
          color: root.dim
          font.family: root.fontFamily
          font.pixelSize: Style.font.caption
          elide: Text.ElideRight
        }
      }

      PanelActionButton {
        id: starButton
        iconText: row.story && row.story.starred ? root.glyphStar : root.glyphStarOutline
        tooltipText: row.story && row.story.starred ? strings.t("action.unstar") : strings.t("action.star")
        foreground: root.foreground
        fontFamily: root.fontFamily
        hasCursor: root.hasStop("stories", row.rowIndex, 1)
        onHovered: function(on) { if (on) { root.cursorActive = true; root.focusSection = "stories"; root.selectedId = row.story.id; root.storyStop = 1 } }
        onClicked: root.toggleStar(row.story)
      }

      PanelActionButton {
        iconText: root.glyphRead
        tooltipText: strings.t("action.read")
        foreground: root.foreground
        fontFamily: root.fontFamily
        hasCursor: root.hasStop("stories", row.rowIndex, 2)
        onHovered: function(on) { if (on) { root.cursorActive = true; root.focusSection = "stories"; root.selectedId = row.story.id; root.storyStop = 2 } }
        onClicked: { root.selectedId = row.story.id; root.markRead(row.story) }
      }
    }
  }
}
