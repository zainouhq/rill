import QtQuick
import QtQuick.Controls.Basic as Controls
import Rill

Rectangle {
    id: pane
    color: Style.desktop.sidebarSurface
    property bool paneFocused: false
    property bool showLine: false            // Main.paneLine
    property Item refreshHost
    // Not the ListView's currentIndex: the view would scroll to that row whenever rows change.
    property int currentRow: -1
    property Item currentItem
    signal refreshRequested()
    signal subscribeRequested()
    signal settingsRequested()
    readonly property bool menuOpen: feedMenu.opened             // the context menu keeps the arrow keys
    signal viewSelected(int viewKind, var itemId, bool another)   // another: than was open
    signal manageRequested(int kind, var itemId, bool removing, var parentId)
    signal tagManageRequested(var tagId, bool removing)

    // Keep the source identity across hover expansion and delegate recycling.
    // A structural change cancels the gesture rather than reusing a stale target.
    property int sourceKind: -1
    property var sourceId: 0
    property int targetRow: -1
    property string placement: ""
    property bool pointerTarget: false
    readonly property bool pendingDrag: drag.pressedKind >= 0 && !reordering
    property bool validDrop: false
    readonly property bool reordering: sourceKind >= 0
    // DragHandler deactivates before the final release position is processed.
    // Only a keyboard/menu move should make room for the destination picker.
    property bool picking: false
    signal reorderStarted()

    function syncSelection() { currentRow = App.sidebar.rowForView(App.viewKind, App.viewId) }   // -1 when hidden in a collapsed folder
    function sourceRow() { return App.sidebar.rowForView(sourceKind, sourceId) }
    function startMove(row) {
        if (drag.cancelled || !App.sidebar.canDrag(row)) return
        sourceId = roleAt(row, Qt.UserRole + 5)
        sourceKind = roleAt(row, Qt.UserRole + 6)
        picking = !drag.active
        targetRow = row
        reorderStarted()
        forceActiveFocus()
        if (picking) show(row)
    }
    function cancelMove() {
        // Escape and model resets cancel the whole press, including a pending tap.
        if (drag.pressed) drag.cancelled = true
        pointerTarget = false
        drag.pressedKind = -1
        picking = false
        expand.stop()
        sourceKind = -1
        targetRow = -1
        placement = ""
        validDrop = false
    }
    function refreshDrop() {
        validDrop = reordering && targetRow >= 0 && list.model.canDrop(sourceRow(), targetRow, placement)
        return validDrop
    }
    function finishMove(keepInvalid = false) {
        const from = sourceRow(), to = targetRow, where = placement, valid = refreshDrop()
        if (!valid && keepInvalid) return
        const kind = sourceKind, id = sourceId
        cancelMove()
        if (!valid) return
        if (!App.sidebar.reorder(from, to, where)) { App.toast("Could not save subscription order."); return }
        Qt.callLater(function() {
            pane.syncSelection()
            const moved = App.sidebar.rowForView(kind, id)
            if (moved >= 0) show(moved)
        })
    }
    function aim(row, where, pointer) {
        pointerTarget = !!pointer
        if (row === targetRow && placement === where) return
        expand.stop()
        targetRow = row
        placement = where
        refreshDrop()
        if (where === "inside" && list.model.canExpandDuringMove(sourceRow(), row)) {
            if (pointer) expand.start()
            else list.model.toggleFolder(roleAt(row, Qt.UserRole + 5))
        }
    }
    function pointAt(x, y) {
        const item = x >= 0 && x < list.width && y >= 0 && y < list.height
                   ? list.itemAt(x, y + list.contentY) as SidebarRow : null
        if (!item) { aim(-1, "", true); return }
        const fraction = (y + list.contentY - item.y) / item.height
        const inside = item.isFolder && fraction >= 0.25 && fraction <= 0.75
        aim(item.index, item.isAccount ? "root" : inside ? "inside" : fraction < 0.5 ? "before" : "after", true)
    }
    function moveKey(key) {
        if (key === Qt.Key_Escape) { cancelMove(); return }
        if (!picking) return
        if (key === Qt.Key_Return || key === Qt.Key_Enter) { finishMove(true); return }
        let row = targetRow < 0 ? sourceRow() : targetRow
        if (key === Qt.Key_Left || key === Qt.Key_Right) {
            if (placement === "root") return
            const choices = roleAt(row, Qt.UserRole + 1) === "folder" ? ["before", "inside", "after"] : ["before", "after"]
            const step = key === Qt.Key_Right ? 1 : -1
            aim(row, choices[(choices.indexOf(placement) + step + choices.length) % choices.length], false)
            return
        }
        if (key !== Qt.Key_Home && key !== Qt.Key_Up && key !== Qt.Key_Down) return
        row = App.sidebar.nextDropRow(sourceRow(), row, key === Qt.Key_Home ? 0 : key === Qt.Key_Up ? -1 : 1)
        if (row < 0) return
        aim(row, roleAt(row, Qt.UserRole + 1) === "account" ? "root" : key === Qt.Key_Down ? "after" : "before", false)
        show(row)
    }
    Shortcut { autoRepeat: false; sequence: "Escape"; enabled: pane.pendingDrag; onActivated: pane.cancelMove() }
    Keys.onShortcutOverride: event => { if (reordering || (pendingDrag && event.key === Qt.Key_Escape)) event.accepted = true }
    Keys.onPressed: event => {
        if (pendingDrag && event.key === Qt.Key_Escape) { cancelMove(); event.accepted = true; return }
        if (!reordering && !pendingDrag && Style.isMenuKey(event)) {
            event.accepted = openMenu(currentRow, true)
            return
        }
        if (!reordering) return
        if (!event.isAutoRepeat || (event.key !== Qt.Key_Return && event.key !== Qt.Key_Enter))
            moveKey(event.key)
        event.accepted = true
    }
    onActiveFocusChanged: if (!activeFocus && reordering) cancelMove()

    Timer {
        id: expand
        interval: 550
        onTriggered: {
            if (!list.model.canExpandDuringMove(pane.sourceRow(), pane.targetRow)) return
            const id = pane.roleAt(pane.targetRow, Qt.UserRole + 5)
            list.model.toggleFolder(id)
        }
    }

    function manageCurrent(removing) {
        if (currentRow >= 0 && (App.viewKind === 4 || App.viewKind === 5))
            manageRequested(App.viewKind, App.viewId, removing, 0)
        else if (currentRow >= 0 && App.viewKind === 7)
            tagManageRequested(App.viewId, removing)
    }
    function revealSelection() {
        syncSelection()
        const hidden = hiddenParentRow()
        if (hidden >= 0) App.selectView(4, roleAt(hidden, Qt.UserRole + 5))
        if (currentRow >= 0 && App.viewKind !== 3) show(currentRow)   // All: what was open has just been removed
    }

    function show(row) { glide.complete(); list.positionViewAtIndex(row, ListView.Contain) }
    function roleAt(row, role) { return App.sidebar.data(App.sidebar.index(row, 0), role) }
    function selectRow(row) {
        if (row < 0 || row >= list.count) return
        currentRow = row
        const kind = roleAt(row, Qt.UserRole + 6), id = roleAt(row, Qt.UserRole + 5)
        if (kind < 0) return
        const another = kind !== App.viewKind || String(id) !== String(App.viewId)
        App.selectView(kind, id)
        if (another) reveal()
        viewSelected(kind, id, another)
    }
    // N continues after the collapsed ancestor hiding a feed or folder. P lands on it.
    function hiddenParentRow() {
        return currentRow < 0 ? App.sidebar.hiddenParentRow(App.viewKind, App.viewId) : -1
    }
    function next() { const h = hiddenParentRow(), r = App.sidebar.nextSelectableRow(h >= 0 ? h : currentRow, 1); if (r >= 0) selectRow(r) }
    function previous() { const h = hiddenParentRow(), r = h >= 0 ? h : App.sidebar.nextSelectableRow(currentRow, -1); if (r >= 0) selectRow(r) }
    function toggleFolder() { if (roleAt(currentRow, Qt.UserRole + 1) === "folder") App.sidebar.toggleFolder(roleAt(currentRow, Qt.UserRole + 5)) }
    property bool still: false                  // another mode or account replaces the list: nothing slides
    property bool following: false              // the slide leads to the open view's row
    function openView() { return App.viewKind + ":" + App.viewId }   // rows can change before viewChanged, so no binding
    property string shownView
    property var places: new Map()              // where each row was drawn before a change
    property var inView: []                     // the rows in view then, from the top, with their y
    // Without those not placed yet.
    function rows() { return Array.from(list.contentItem.children).filter(c => c instanceof SidebarRow && c.index >= 0 && list.itemAtIndex(c.index) === c) }
    function leavingRows() { return Array.from(list.contentItem.children).filter(c => c instanceof SidebarRow && c.index < 0) }   // fading out
    function remember() {
        const all = rows()
        all.concat(leavingRows()).forEach(row => places.set(row, row.y + row.lag))
        inView = all.filter(row => row.y + row.height > list.contentY && row.y < list.contentY + list.height)
                    .sort((a, b) => a.y - b.y).map(row => ({ row, y: row.y }))
    }
    // At once: deferred, one frame could show the list at another position or the wrong row selected.
    function settle() {
        const was = list.contentY, aimed = glide.running ? glide.to : was, hidden = currentRow < 0
        const anchor = inView.find(at => at.row.index >= 0), anchorAt = anchor ? anchor.row.index : -1
        // When rows change above the ones it has, the view (Qt 6.12) moves its first one by a guess and may leave
        // the others there: a gap. So have it lay out them all, and keep the first row still in view where it was.
        list.spacing = 1; list.spacing = 0
        list.forceLayout()
        if (anchor && !list.itemAtIndex(anchorAt)) list.positionViewAtIndex(anchorAt, ListView.Beginning)   // moved too far to be kept
        const moved = anchor ? list.itemAtIndex(anchorAt).y - anchor.y : 0, y = was + moved, aim = aimed + moved
        // Changes can come faster than rows slide, as when J reads feeds down. Starting slowly each time, the rows
        // would fall behind, so only the first slide of a run starts so.
        const all = rows(), curve = glide.running || all.some(row => row.sliding) ? Style.easeOutQuint : Style.easeInOutCubic
        all.forEach(row => row.settle(Style.reduceMotion || still ? row.y : places.has(row) ? places.get(row) + moved : undefined, curve))
        leavingRows().forEach(row => { if (places.has(row)) row.hold(places.get(row) + moved) })   // fade where they were
        places.clear()
        inView = []
        syncSelection()
        const leading = glide.running && following
        const end = list.originY + list.contentHeight - list.height
        const to = Math.max(list.originY, Math.min(aim, end)), duration = still ? 0 : Style.folder
        // Rows gone from a list scrolled to its end: move with the rows closing the gap, not ahead of them.
        // They have just started anew, so a slide under way does too.
        if (to !== aim || glide.running) slide(y, to, duration, curve)
        else if (list.contentY !== y) list.contentY = y    // the layout keeps it inside the list, a slide may not be there yet
        still = false
        if (leading || hidden && openView() === shownView) reveal(duration, curve)   // hidden: its folder unfolds
    }
    function slide(from, to, duration, curve) {
        glide.stop()
        following = false
        list.contentY = Style.reduceMotion || !duration ? to : from
        if (list.contentY === to) return
        glide.from = from; glide.to = to; glide.duration = duration; glide.easing.bezierCurve = curve
        glide.start()
    }
    // The view only has the rows near it and guesses where the others are, so count from its nearest one.
    function rowTop(row) {
        const near = rows().reduce((a, b) => !a || Math.abs(b.index - row) < Math.abs(a.index - row) ? b : a, null)
        if (!near) return NaN
        let y = near.y
        for (let i = Math.min(near.index, row); i < Math.max(near.index, row); ++i)
            y += (row > near.index ? 1 : -1) * Style.subscriptionRowHeight(roleAt(i, Qt.UserRole + 1))
        return y
    }
    // A held key turns the slide to the next row before it ends.
    function reveal(duration = Style.selectionMove, curve = glide.running && following ? Style.easeOutQuint : Style.easeInOutCubic) {
        if (currentRow < 0) return
        const y = list.contentY, aim = glide.running ? glide.to : y, top = rowTop(currentRow)
        const bottom = top + Style.subscriptionRowHeight(roleAt(currentRow, Qt.UserRole + 1))
        const to = top < aim ? top : bottom > aim + list.height ? bottom - list.height : aim
        if (to === aim) { following = glide.running; return }
        // Too far to slide past every row: the view would guess on the way.
        if (Style.reduceMotion || !duration || !(Math.abs(to - y) <= 3 * list.height)) { glide.stop(); show(currentRow); return }
        slide(y, to, duration, curve)
        following = true
    }
    NumberAnimation {
        id: glide
        target: list; property: "contentY"
        easing.type: Easing.BezierSpline
        onFinished: pane.following = false
    }

    Connections {
        target: App
        function onViewChanged() {
            const another = pane.openView() !== pane.shownView
            pane.shownView = pane.openView()
            pane.syncSelection()
            // All, or Read Later after a tag, also opens by itself when the open view is gone. The list stays where it is then.
            if (another && App.viewKind !== 3 && !App.viewReplaced()) pane.reveal()
        }
    }
    Connections {
        target: App.sidebar
        function onStructureAboutToChange(otherList, folding) {
            if (!folding) pane.cancelMove()          // a move unfolds folders on its way
            pane.still = otherList
            pane.remember()
        }
        function onStructureChanged() { pane.settle() }
    }

    FocusInset { active: pane.showLine && pane.paneFocused && pane.activeFocus && !Style.focusedRowVisible(list, currentItem) }
    // Keep a cancelled row tap from reaching the overlay scrim underneath.
    TapHandler { gesturePolicy: TapHandler.ReleaseWithinBounds }
    Item {
        id: header
        readonly property bool tight: Style.desktop.windows && width < Style.fit(Style.sidebarMin)
        anchors {
            left: parent.left; right: pane.refreshHost ? settings.left : parent.right
            top: pane.refreshHost ? undefined : parent.top
            bottom: pane.refreshHost ? parent.bottom : undefined
        }
        visible: !pane.refreshHost || !pane.picking
        height: pane.refreshHost ? Style.navigationFooterHeight : Style.toolbarHeight
        Icon {
            id: brand
            visible: !pane.refreshHost
            x: header.tight ? 6 : 16
            anchors.verticalCenter: parent.verticalCenter
            source: Icons.rss
            size: 18
            color: Theme.accent
        }
        Text {
            visible: !pane.refreshHost
            anchors { left: brand.right; leftMargin: header.tight ? 4 : 9; right: refreshSlot.left; rightMargin: 4; verticalCenter: parent.verticalCenter }
            text: Style.desktop.windows ? "Library" : "Rill"
            color: Theme.brightForeground
            font.family: Style.desktop.uiFamily
            font.pixelSize: Style.px(16)
            fontSizeMode: Text.HorizontalFit
            minimumPixelSize: Style.px(12)
            font.weight: Font.DemiBold
            elide: Text.ElideRight
        }
        Item {
            id: refreshSlot
            anchors { right: subscribe.left; rightMargin: header.tight ? 2 : 5; verticalCenter: parent.verticalCenter }
            width: 28; height: 28
        }
        ToolButton {
            id: refresh
            objectName: "refreshAll"
            parent: pane.refreshHost || refreshSlot
            anchors.centerIn: parent
            iconSource: Icons.refresh
            label: "Refresh all (R)"
            active: App.syncing
            onClicked: pane.refreshRequested()
        }
        ToolButton {
            id: subscribe
            objectName: "addSubscription"
            anchors { right: parent.right; rightMargin: pane.refreshHost ? 0 : header.tight ? 6 : 11; verticalCenter: parent.verticalCenter }
            width: pane.refreshHost ? parent.width : 28
            height: pane.refreshHost ? parent.height : 28
            iconSource: pane.refreshHost ? "" : Icons.plus
            label: "Add subscription (" + KeyMap.label("Ctrl+N") + ")"
            onClicked: pane.subscribeRequested()
            Icon {
                id: addIcon
                visible: !!pane.refreshHost
                anchors.verticalCenter: parent.verticalCenter
                x: 16; size: 16; source: Icons.plus; color: Theme.lightForeground
            }
            Text {
                id: addFeedLabel
                visible: !!pane.refreshHost
                anchors { left: addIcon.right; leftMargin: 6; right: parent.right; rightMargin: 4; verticalCenter: parent.verticalCenter }
                text: "Add Feed"
                font: Style.desktop.label.font
                color: Theme.lightForeground
                elide: Text.ElideRight
                Accessible.ignored: true
            }
        }
    }
    ListView {
        id: list
        // Change the footer reservation atomically. Even a momentary expansion while
        // releasing a drag scrolls a list at its end and changes the drop target.
        anchors {
            left: parent.left; right: parent.right
            top: pane.refreshHost ? parent.top : header.bottom; topMargin: 9
            bottom: pane.picking ? hint.top : settings.top
        }
        acceptedButtons: Qt.NoButton // keep touch flicks and wheel scrolling, reserve mouse drags for moves
        onMovementStarted: glide.stop()
        onHeightChanged: if (glide.running) {        // its target may now be past the end, so the slide is over, for the rows too
            glide.complete()
            pane.rows().forEach(row => row.hold(row.y))
            returnToBounds()
        }
        onContentYChanged: {
            if (drag.active && pane.reordering)
                pane.pointAt(drag.centroid.position.x, drag.centroid.position.y - list.y)
            else if (pane.picking && pane.pointerTarget && hover.hovered)
                pane.pointAt(hover.point.position.x, hover.point.position.y - list.y)
        }
        model: App.sidebar
        clip: true
        cacheBuffer: 1500                            // rows that an unfolding folder pushes out of view slide there
        currentIndex: -1
        // A zero-duration ListView transition can leave a removed feed covering the next folder.
        // Skip new transitions in reduced motion and let any in flight finish normally.
        remove: Transition {
            enabled: !Style.reduceMotion && !pane.still
            NumberAnimation { properties: "opacity"; to: 0; duration: Style.fade }
        }
        delegate: SidebarRow {
            width: ListView.view.width
            enabled: index >= 0                  // a removed row still fading out must not take the click of the row under it
            selected: index >= 0 && index === pane.currentRow
            onSelectedChanged: mark()
            Component.onCompleted: mark()
            function mark() { if (selected) pane.currentItem = this; else if (pane.currentItem === this) pane.currentItem = null }
            paneFocused: pane.paneFocused && pane.activeFocus
            moving: pane.reordering && pane.sourceKind === model.viewKind && pane.sourceId === model.itemId
            invalidTarget: pane.picking && !pane.validDrop && pane.placement !== "" && index === pane.targetRow
            dropPosition: pane.validDrop && index === pane.targetRow ? pane.placement : ""
            // Not the view's add and displaced transitions: it stops them when more rows change, and scrolling during
            // one leaves rows invisible or in the wrong place. So y is right at once, the row is only drawn off it.
            property real lag: 0
            transform: Translate { y: lag }
            property bool added: false
            readonly property bool sliding: catchUp.running
            NumberAnimation on lag { id: catchUp; running: false; to: 0; duration: Style.folder; easing.type: Easing.BezierSpline }
            NumberAnimation on opacity { id: appear; running: false; from: 0; to: 1; duration: Style.folder; easing.type: Easing.BezierSpline; easing.bezierCurve: Style.almostLinear }
            ListView.onAdd: added = true
            ListView.onRemove: appear.stop()
            function settle(from, curve) {           // where it was drawn, undefined: nowhere, out of view or new
                catchUp.stop()
                catchUp.easing.bezierCurve = curve
                lag = (from ?? y) - y
                if (lag) catchUp.start()
                if (from === undefined && added) appear.start()
                added = false
            }
            function hold(from) { catchUp.stop(); lag = from - y }
            onActivated: if (!drag.cancelled) pane.selectRow(index)
            onToggled: if (!drag.cancelled) App.sidebar.toggleFolder(model.itemId)
            onMenuRequested: function(x, y) { pane.openMenu(index, false) }
        }
    }
    // The context menu of a row: at the pointer for a right-click, under the row for Shift+F10 or the Menu key.
    // Feeds, folders, tags and the All row have one.
    function openMenu(row, fromKeyboard) {
        if (row < 0 || row >= list.count) return false
        const kind = roleAt(row, Qt.UserRole + 1), itemId = roleAt(row, Qt.UserRole + 5)
        if (kind !== "feed" && kind !== "folder" && kind !== "tag" && roleAt(row, Qt.UserRole + 6) !== 3) return false
        feedMenu.isTag = kind === "tag"
        if (feedMenu.isTag) {
            feedMenu.feedId = itemId; feedMenu.isFeed = false; feedMenu.isFolder = false; feedMenu.error = ""
            feedMenu.editable = false; feedMenu.remoteEdit = false; feedMenu.remoteRemove = false
        } else {
            const isFeed = kind === "feed", d = isFeed ? App.feedDetails(itemId) : App.folderDetails(itemId)
            feedMenu.isFolder = kind === "folder"
            feedMenu.canRefresh = !feedMenu.isFolder || App.canRefreshFolder(itemId)
            feedMenu.feedId = itemId; feedMenu.isFeed = isFeed; feedMenu.readingMode = d.readingMode ?? "feed"; feedMenu.error = d.lastError ?? ""
            const r = isFeed ? d : feedMenu.isFolder ? App.remoteFolderDetails(itemId) : ({})
            feedMenu.remoteEdit = !!(isFeed ? r.canRename || r.canMove : r.canRename)
            feedMenu.remoteRemove = !!(isFeed ? r.canUnsubscribe : r.canRemove)
            feedMenu.editable = isFeed ? d.editable === true : !!d.id
            feedMenu.announced = App.announces(feedMenu.scope)
        }
        if (!fromKeyboard) { feedMenu.popup(); return true }
        show(row)
        const item = list.itemAtIndex(row)
        const at = item ? item.mapToItem(pane, 24, item.height) : Qt.point(24, 0)
        feedMenu.popup(pane, at.x, at.y)
        return true
    }
    // Keep the grab on the viewport, not a row that can scroll out of existence.
    DragHandler {
        id: drag
        target: null
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
        property bool pressed: false
        property bool cancelled: false
        property int pressedKind: -1
        property var pressedId: 0
        onActiveChanged: if (active) {
            pane.picking = false
            if (!pane.reordering && pressedKind >= 0)
                pane.startMove(list.model.rowForView(pressedKind, pressedId))
            if (pane.reordering) pane.pointAt(centroid.position.x, centroid.position.y - list.y)
        }
        onCentroidChanged: if (active && pane.reordering) pane.pointAt(centroid.position.x, centroid.position.y - list.y)
        onGrabChanged: function(transition, point) {
            if (transition === PointerDevice.GrabPassive) {
                // Capture identity before the drag threshold. In picking mode
                // the press chooses a destination for an existing move.
                pressed = true
                cancelled = false
                pressedKind = -1
                if (pane.reordering) return
                const p = list.mapFromItem(null, point.scenePosition)
                // A passive grab can see the same press as an adjacent divider.
                if (p.x < Style.splitterMargin || p.x >= list.width - Style.splitterMargin ||
                        p.y < 0 || p.y >= list.height) return
                const y = p.y + list.contentY                    // where rows are drawn: they may be sliding
                const row = pane.rows().find(c => y >= c.y + c.lag && y < c.y + c.lag + c.height)?.index ?? -1
                if (list.model.canDrag(row)) {
                    pressedKind = pane.roleAt(row, Qt.UserRole + 6)
                    pressedId = pane.roleAt(row, Qt.UserRole + 5)
                }
                return
            }
            if (transition === PointerDevice.UngrabPassive || transition === PointerDevice.CancelGrabPassive) {
                pressed = false
                pressedKind = -1
                cancelled = false
            }
            if (!pane.reordering) return
            if (transition === PointerDevice.UngrabExclusive) {
                // A release can arrive without a final move event.
                const p = list.mapFromItem(null, point.scenePosition)
                pane.pointAt(p.x, p.y)
                pane.finishMove()
            } else if (transition === PointerDevice.CancelGrabExclusive) pane.cancelMove()
        }
    }
    Timer {
        interval: 32
        repeat: true
        running: drag.active && pane.reordering
        onTriggered: {
            const p = Qt.point(drag.centroid.position.x, drag.centroid.position.y - list.y)
            if (p.x < 0 || p.x >= list.width || p.y < 0 || p.y >= list.height) return
            const edge = Math.min(24, list.height / 4)
            const step = p.y < edge ? -1 : p.y > list.height - edge ? 1 : 0
            if (!step) return
            list.contentY = Math.max(list.originY, Math.min(list.originY + list.contentHeight - list.height,
                                                           list.contentY + step * 8))
        }
    }
    // Keep tracking hover when idle. Enabling hover on Ctrl+M synthesizes
    // a position event that replaces the keyboard target under a parked mouse.
    HoverHandler {
        id: hover
        property point previous: Qt.point(-1, -1)
        onPointChanged: {
            if (previous.x === point.scenePosition.x && previous.y === point.scenePosition.y) return
            previous = point.scenePosition
            if (pane.picking) pane.pointAt(point.position.x, point.position.y - list.y)
        }
    }
    MouseArea {
        anchors.fill: list
        enabled: pane.picking
        onClicked: mouse => {
            pane.pointAt(mouse.x, mouse.y)
            pane.finishMove(true)
        }
    }
    Text {
        id: hint
        anchors { left: parent.left; right: parent.right; bottom: parent.bottom }
        visible: pane.picking
        padding: 6
        font.family: Style.desktop.uiFamily
        font.pixelSize: Style.px(11)
        color: Style.readable(Theme.foreground, pane.color)
        wrapMode: Text.Wrap
        text: "↑↓ Target   ←→ Position\nHome Root   Esc Cancel"
              + (pane.validDrop ? "\nEnter Move" : pane.placement ? "\nCannot move here" : "\nChoose a target")
    }

    // Measure the full label independently. Its elided width already
    // depends on the space left by Settings in the Mac footer.
    TextMetrics { id: addFeedMetrics; font: addFeedLabel.font; text: addFeedLabel.text }
    ToolButton {
        id: settings
        objectName: "openSettings"
        anchors { right: parent.right; bottom: parent.bottom }
        width: pane.refreshHost
            ? Math.max(32, Math.min(48, parent.width - addIcon.x - addIcon.width - addFeedLabel.anchors.leftMargin
                                    - Math.ceil(addFeedMetrics.advanceWidth) - addFeedLabel.anchors.rightMargin))
            : parent.width
        visible: !pane.picking
        height: Style.navigationFooterHeight
        label: "Settings (" + shortcut.text + ")"
        onClicked: { forceActiveFocus(); pane.settingsRequested() }
        Icon {
            id: gear
            anchors.verticalCenter: parent.verticalCenter
            x: pane.refreshHost ? Math.round((parent.width - width) / 2) : 16
            source: Icons.settings
            size: 15
            color: caption.color
        }
        Text {
            id: caption
            visible: !pane.refreshHost
            anchors { left: gear.right; leftMargin: 9; verticalCenter: parent.verticalCenter }
            text: "Settings"
            font: Style.desktop.label.font
            color: Style.readable(Theme.lightForeground, pane.color)
            Accessible.ignored: true
        }
        Text {
            id: shortcut
            anchors { right: parent.right; rightMargin: 16; verticalCenter: parent.verticalCenter }
            visible: !pane.refreshHost && x > caption.x + caption.width + 8
            text: KeyMap.label("Ctrl+,")
            font: Style.desktop.metadata.font
            color: caption.color
            Accessible.ignored: true
        }
    }

    component StyledItem: MenuEntry {}
    Controls.Menu {
        id: feedMenu
        property var feedId: 0
        property bool isFeed: false
        property bool isFolder: false
        property bool isTag: false
        property string readingMode: "feed"
        property bool remoteEdit: false
        property bool remoteRemove: false
        property bool editable: false
        property bool canRefresh: true
        property bool announced: false
        readonly property string scope: isFeed ? "feed:" + feedId : isFolder ? "folder:" + feedId : ""
        property string error: ""
        background: Rectangle { implicitWidth: Style.fit(220); color: Theme.darkBackground; border.width: 1; border.color: Theme.withAlpha(Theme.foreground, Style.borderAlpha) }
        StyledItem { icon.source: Icons.warning; text: feedMenu.error; visible: feedMenu.isFeed && feedMenu.error !== ""; enabled: false; implicitWidth: Style.fit(220); textColor: Theme.red }
        StyledItem {
            icon.source: Icons.refresh
            text: feedMenu.isFolder ? "Refresh folder" : feedMenu.error !== "" ? "Retry now" : "Refresh"
            visible: feedMenu.isFeed || feedMenu.isFolder
            enabled: !feedMenu.isFolder || feedMenu.canRefresh
            onTriggered: {
                if (feedMenu.isFolder) App.refreshFolder(feedMenu.feedId)       // every feed under it, once
                else App.openFeedMenuAction(feedMenu.feedId, "refresh")
            }
        }
        component ReadingChoice: StyledItem {
            required property string mode
            required property string label
            visible: feedMenu.isFeed
            text: "Default: " + label
            checkable: true
            autoExclusive: true
            // Reset the native check state between popups, even if the next feed has the same default.
            checked: feedMenu.visible && feedMenu.readingMode === mode
            indicator: null
            icon.source: checked ? Icons.check : ""
            onTriggered: App.openFeedMenuAction(feedMenu.feedId, "reading:" + mode)
        }
        ReadingChoice { mode: "feed"; label: "Feed" }
        ReadingChoice { mode: "reader"; label: "Reader" }
        ReadingChoice { mode: "website"; label: "Website" }
        StyledItem {
            text: "Notify about new articles"
            visible: feedMenu.scope !== "" && App.notifications !== ""
            checkable: true
            checked: feedMenu.visible && feedMenu.announced
            indicator: null
            icon.source: checked ? Icons.check : ""
            onTriggered: {
                const on = !feedMenu.announced
                const error = App.setAnnounces(feedMenu.scope, on)
                if (error) App.toast(error)
                else if (on && App.notifications === "refused") App.toast("macOS blocks Rill's notifications. Settings, Rules shows how to allow them.")
                else if (on && App.notifications === "unavailable") App.toast("Notifications are unavailable on this desktop.")
                else if (on && !App.settings.notifications) App.toast("Notifications are paused in Settings, Rules.")
            }
        }
        StyledItem {
            icon.source: Icons.pencil
            text: feedMenu.isFeed ? "Edit subscription…" : "Edit folder…"
            visible: feedMenu.editable || feedMenu.remoteEdit
            onTriggered: pane.manageRequested(feedMenu.isFeed ? 5 : 4, feedMenu.feedId, false, 0)
        }
        StyledItem {
            icon.source: Icons.list
            text: "Reorder…"
            visible: feedMenu.editable
            onTriggered: {
                // Let the menu return focus before starting keyboard navigation.
                const kind = feedMenu.isFeed ? 5 : 4, id = feedMenu.feedId
                Qt.callLater(() => pane.startMove(App.sidebar.rowForView(kind, id)))
            }
        }
        StyledItem {
            icon.source: Icons.folder
            text: feedMenu.isFolder ? "New subfolder…" : "New folder…"
            visible: feedMenu.editable || (!feedMenu.isFeed && !feedMenu.isFolder && !feedMenu.isTag)
            onTriggered: pane.manageRequested(4, 0, false, feedMenu.isFolder ? feedMenu.feedId : 0)
        }
        StyledItem {
            icon.source: Icons.trash
            text: feedMenu.isFeed ? "Remove subscription…" : "Remove folder…"
            visible: feedMenu.editable || feedMenu.remoteRemove
            onTriggered: {
                if (feedMenu.isFeed) App.openFeedMenuAction(feedMenu.feedId, "remove")
                else pane.manageRequested(4, feedMenu.feedId, true, 0)
            }
        }
        StyledItem { icon.source: Icons.folderOpen; text: "Collapse / expand"; visible: feedMenu.isFolder; onTriggered: App.sidebar.toggleFolder(feedMenu.feedId) }
        StyledItem { icon.source: Icons.pencil; text: "Rename tag…"; visible: feedMenu.isTag; onTriggered: pane.tagManageRequested(feedMenu.feedId, false) }
        StyledItem { icon.source: Icons.trash; text: "Delete tag…"; visible: feedMenu.isTag; onTriggered: pane.tagManageRequested(feedMenu.feedId, true) }
    }
}
