import QtQuick
import Quickshell
import "plugin"

// The bar plugin's client against the real rill and a running Rill window (tst_bar_window.sh): it stars one
// story, marks one read, opens one and refreshes, then waits until its own count shows the result.
ShellRoot {
  id: root
  property int changes: 0
  property int focusRequests: 0
  property var acted: ({})

  RillClient {
    id: rill
    debounceMs: 50
    focusWithinMs: 600000   // a loaded test machine may be slow: the focus request is what is tested
    settings: ({ command: Quickshell.env("RILL_BIN"), database: Quickshell.env("RILL_DB"), pollSeconds: 0 })
    onLibraryChanged: root.changes++
    onCommandFinished: function(run) { if (run.args[0] === "hyprctl") root.focusRequests++ }
  }

  function finish(message) {
    if (message) console.log("FAIL " + message)
    else console.log("ACTED star=" + root.acted.star + " read=" + root.acted.read + " open=" + root.acted.open)
    console.log("DONE " + (message ? 1 : 0) + " failed")
    Qt.exit(message ? 1 : 0)
  }

  Timer { interval: 90000; running: true; onTriggered: root.finish("timed out: unread " + rill.unread + " problem " + rill.problem) }

  property int step: 0
  Timer {
    interval: 100
    repeat: true
    running: true
    onTriggered: {
      if (rill.problem !== "") return root.finish("problem " + rill.problem + " " + rill.problemDetail)
      if (root.step === 0 && rill.loaded && !rill.updating) {
        if (rill.unread !== 3 || rill.stories.length !== 3) return root.finish("expected 3 unread, saw " + rill.unread)
        root.acted = { star: rill.stories[0].id, read: rill.stories[1].id, open: rill.stories[2].id }
        rill.star(root.acted.star, true)
        rill.markRead(root.acted.read)
        rill.open(root.acted.open)
        root.step = 1
      } else if (root.step === 1 && root.changes === 3) {
        rill.refresh()
        root.step = 2
      } else if (root.step === 2 && !rill.refreshing && rill.notice) {
        if (rill.notice.code !== "refreshed") return root.finish("refresh " + JSON.stringify(rill.notice))
        rill.requestUpdate()
        root.step = 3
      } else if (root.step === 3 && !rill.updating && rill.unread === 1 && rill.stories.length === 1
                 && root.focusRequests > 0) {
        if (rill.stories[0].id !== root.acted.star || !rill.stories[0].starred) return root.finish("left " + JSON.stringify(rill.stories))
        root.finish("")
      }
    }
  }
}
