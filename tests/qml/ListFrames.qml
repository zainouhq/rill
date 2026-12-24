import QtQuick
import QtTest
import Rill

// Records where the article list shows its rows in every rendered frame. A list that jumps and
// returns ends where it started, so checking it afterwards proves nothing.
QtObject {
    id: frames
    required property TestCase testCase
    property Item rows: null                 // the ListView
    property var recorded: []
    property Connections sampler: Connections {
        target: frames.rows ? frames.rows.Window.window : null
        // Rows are laid out and animations advanced. This is what the frame shows.
        function onAfterAnimating() {
            frames.recorded.push(frames.shown())
            frames.rows.Window.window.update()
        }
    }

    // {article id: distance from the top of the list}, and the selected row's id
    function shown() {
        const at = {}
        let selected = null
        for (const row of rows.contentItem.children) {
            if (!row.visible || !row.model || row.model.articleId === undefined) continue
            // While something animates, a row outside the view can take several frames to create. Until the list has it,
            // it waits at the top, undrawn.
            if (rows.itemAtIndex(row.model.index) !== row) continue
            const y = Math.round(row.mapToItem(rows, 0, 0).y)
            if (y + row.height <= 0 || y >= rows.height) continue
            at[row.model.articleId] = y
            if (row.selected) selected = row.model.articleId
        }
        return { at, selected }
    }
    // Returns the frame to compare later ones with. Asking the list itself between two frames can find a row it has
    // just created and not placed yet, which no frame shows.
    function start(list) {
        recorded = []
        rows = list
        rows.Window.window.update()
        waitForFrames(1)
        const frame = recorded[recorded.length - 1]
        // It has to show every row in view at its place, or a later frame could miss one unnoticed.
        const y = rows.contentY - rows.originY
        const end = Math.min(rows.count, Math.ceil((y + rows.height) / Style.rowHeight))
        for (let row = Math.floor(y / Style.rowHeight); row < end; ++row)
            testCase.compare(frame.at[App.articles.articleIdAt(row)], Math.round(row * Style.rowHeight - y), "row " + row + " in the first frame")
        return frame
    }
    // What the GUI thread does for a frame. On macOS the window's update can come before Qt.callLater runs.
    // Called right after a change, this gives every platform that order, every time.
    function nextFrameNow() {
        rows.forceLayout()
        rows.Window.window.afterAnimating()
    }
    // A shifted row shows in the first frames of a change, however slowly they come.
    function waitForFrames(count) {
        const target = recorded.length + count
        testCase.tryVerify(() => recorded.length >= target)
    }
    function stop() { rows = null }
    // Every row of `before` that is not in `except` is at its place in every recorded frame.
    function verifyStill(before, except = []) {
        testCase.verify(recorded.length > 1)
        recorded.forEach((frame, i) => {
            for (const id in before.at) {
                if (except.some(other => String(other) === id)) continue
                testCase.compare(frame.at[id], before.at[id], "row " + id + " in frame " + i + " of " + recorded.length)
            }
            testCase.compare(String(frame.selected), String(before.selected), "selection in frame " + i)
        })
    }
}
