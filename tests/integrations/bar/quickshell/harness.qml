import QtQuick
import Quickshell
import "plugin"

// Drives the bar plugin's client against fake-rill (tst_bar_plugin.sh links one per scenario) inside a
// headless Quickshell, as the Omarchy shell runs it. Prints PASS or FAIL per case, then exits.
ShellRoot {
  id: root

  readonly property string bin: Quickshell.env("FAKE_RILL_BIN")
  readonly property var documented: ["status", "articles", "accounts", "feeds", "star", "unstar", "read", "open", "refresh"]
  property var calls: []
  property int failures: 0
  property int index: 0
  property var client: null
  property int maxRunning: 0
  property int libraryChanges: 0

  Component { id: clientComponent; RillClient { debounceMs: 50 } }

  function command(scenario) { return scenario === "missing" ? "/nonexistent/rill" : root.bin + "/" + scenario + "/rill" }

  function make(scenario, extra) {
    if (root.client) root.client.destroy()
    root.calls = []
    root.maxRunning = 0
    root.libraryChanges = 0
    var settings = Object.assign({ command: command(scenario), pollSeconds: 0 }, extra || {})
    var c = clientComponent.createObject(root, { settings: settings })
    c.commandFinished.connect(function(run) { root.calls = root.calls.concat([run]) })
    c._runningChanged.connect(function() { root.maxRunning = Math.max(root.maxRunning, c._running) })
    c.libraryChanged.connect(function() { root.libraryChanges++ })
    root.client = c
    return c
  }

  function named(command) { return root.calls.filter(function(r) { return r.args[0] === command }) }
  function settled(c) { return c.loaded || c.problem !== "" }

  // Each case: function(next, fail). Calls next() when done or fail(message).
  readonly property var cases: [
    { name: "missing Rill", run: function(next, fail) {
      var c = make("missing")
      waitFor(function() { return settled(c) && !c.updating }, 5000, function() {
        if (c.problem !== "missing" || c.loaded) return fail("problem " + c.problem)
        c.requestUpdate()   // asking again neither hangs nor stacks commands
        waitFor(function() { return root.calls.length >= 2 && !c.updating }, 5000, function() {
          if (c.problem !== "missing" || root.maxRunning > 1) return fail("after retry: " + c.problem + " " + root.maxRunning)
          next()
        }, fail)
      }, fail)
    } },
    { name: "malformed JSON", run: function(next, fail) {
      var c = make("malformed")
      waitFor(function() { return settled(c) && !c.updating }, 5000, function() {
        c.problem === "malformed" && !c.loaded ? next() : fail("problem " + c.problem)
      }, fail)
    } },
    { name: "unsupported output version", run: function(next, fail) {
      var c = make("unsupported")
      waitFor(function() { return settled(c) && !c.updating }, 5000, function() {
        c.problem === "unsupported" ? next() : fail("problem " + c.problem)
      }, fail)
    } },
    { name: "Rill without the command line", run: function(next, fail) {
      var c = make("old")
      waitFor(function() { return settled(c) && !c.updating }, 5000, function() {
        c.problem === "unsupported" ? next() : fail("problem " + c.problem)
      }, fail)
    } },
    { name: "no library", run: function(next, fail) {
      var c = make("nolibrary")
      waitFor(function() { return settled(c) && !c.updating }, 5000, function() {
        if (c.problem !== "failed" || c.problemDetail.indexOf("Cannot open the library") !== 0) return fail(c.problem + ": " + c.problemDetail)
        next()
      }, fail)
    } },
    { name: "no unread items", run: function(next, fail) {
      var c = make("empty")
      waitFor(function() { return c.loaded && !c.updating }, 5000, function() {
        if (c.problem !== "" || c.unread !== 0 || c.stories.length !== 0) return fail(c.problem + " " + c.unread + " " + c.stories.length)
        next()
      }, fail)
    } },
    { name: "unread stories, documented JSON only", run: function(next, fail) {
      var c = make("normal")
      waitFor(function() { return c.loaded && !c.updating }, 5000, function() {
        if (c.unread !== 2 || c.stories.length !== 2) return fail("unread " + c.unread + " stories " + c.stories.length)
        if (c.stories[0].title !== "<b>Bold</b> <img src=\"https://example.invalid/t\">") return fail("title " + c.stories[0].title)
        if (c.feedTitles["3"] !== "Tech") return fail("feed titles")
        for (var i = 0; i < root.calls.length; i++) {
          var args = root.calls[i].args
          if (documented.indexOf(args[0]) < 0 || args.indexOf("--json") < 0) return fail("call " + args.join(" "))
        }
        next()
      }, fail)
    } },
    { name: "updates are debounced and never overlap", run: function(next, fail) {
      var c = make("slowquery")
      waitFor(function() { return c.loaded && !c.updating }, 8000, function() {
        root.calls = []
        for (var i = 0; i < 20; i++) c.requestUpdate()
        wait(600, function() {
          for (var j = 0; j < 5; j++) c.requestUpdate()   // while that update runs
          waitFor(function() { return named("status").length >= 2 && !c.updating }, 8000, function() {
            wait(500, function() {
              if (named("status").length !== 2) return fail(named("status").length + " status calls")
              if (root.maxRunning > 1) return fail("overlapping commands: " + root.maxRunning)
              next()
            })
          }, fail)
        })
      }, fail)
    } },
    { name: "polling stops when inactive and with the widget", run: function(next, fail) {
      var c = make("normal", { pollSeconds: 60 })
      c.pollMs = 200
      waitFor(function() { return named("status").length >= 3 }, 5000, function() {
        c.active = false
        wait(400, function() {
          var paused = named("status").length
          wait(800, function() {
            if (named("status").length !== paused) return fail("polled while inactive")
            c.active = true
            waitFor(function() { return named("status").length > paused }, 3000, function() {
              c.destroy()
              root.client = null
              wait(400, function() {
                var gone = named("status").length
                wait(800, function() { named("status").length === gone ? next() : fail("polled after destruction") })
              })
            }, fail)
          })
        })
      }, fail)
    } },
    { name: "filter by account and feed", run: function(next, fail) {
      var c = make("normal", { account: "5" })
      waitFor(function() { return c.loaded && !c.updating }, 5000, function() {
        var status = named("status")
        if (status.length !== 1 || status[0].args.join(" ") !== "status --json --account 5") return fail("account filter " + JSON.stringify(status))
        root.calls = []
        c.setFilter({ account: "1", feed: "3" })
        waitFor(function() { return c.loaded && !c.updating }, 5000, function() {
          if (named("status").length !== 0) return fail("a feed is counted from its list")
          var list = named("articles")
          if (list.length !== 1 || list[0].args.join(" ") !== "articles --unread --limit 1000 --scope feed:3 --json") return fail(JSON.stringify(list))
          if (c.unread !== 2 || c.unreadCapped) return fail("feed count " + c.unread)
          c.setFilter({ account: "1", feed: "99" })   // gone: back to everything
          waitFor(function() { return c.filter.feed === "" && c.loaded && !c.updating }, 5000, next, fail)
        }, fail)
      }, fail)
    } },
    { name: "commands get the environment of launched apps", run: function(next, fail) {
      var c = make("environment")
      waitFor(function() { return c.loaded && !c.updating }, 5000, function() {
        var seen = c.stories.length === 1 ? c.stories[0].title : ""
        seen === "malloc=unset portal=unset theme=qtengine saved=unset" ? next() : fail(seen)
      }, fail)
    } },
    { name: "a changed setting replaces the panel's filter", run: function(next, fail) {
      var c = make("normal")
      waitFor(function() { return c.loaded && !c.updating }, 5000, function() {
        c.setFilter({ account: "1", feed: "3" })
        c.settings = Object.assign({}, c.settings, { account: "5" })
        waitFor(function() { return c.filter.account === "5" && c.filter.feed === "" && c.loaded && !c.updating }, 5000, function() {
          var status = named("status")
          status[status.length - 1].args.join(" ") === "status --json --account 5" ? next() : fail(JSON.stringify(status))
        }, fail)
      }, fail)
    } },
    { name: "a Rill from before rill open says so, and keeps working", run: function(next, fail) {
      var c = make("noopen")
      waitFor(function() { return c.loaded && !c.updating }, 5000, function() {
        c.open("12")
        waitFor(function() { return named("open").length === 1 && c.notice && !c.updating }, 5000, function() {
          if (c.notice.code !== "openUnsupported") return fail(JSON.stringify(c.notice))
          if (c.problem !== "" || !c.loaded) return fail("listing broke: " + c.problem)
          if (named("hyprctl").length !== 0) return fail("a failed open asked for focus")
          next()
        }, fail)
      }, fail)
    } },
    { name: "an account that has gone resets the filter", run: function(next, fail) {
      var c = make("normal", { account: "9" })
      waitFor(function() { return c.filter.account === "" && c.loaded && !c.updating }, 5000, function() {
        if (c.problem !== "" || c.unread !== 2) return fail(c.problem + " " + c.unread)
        next()
      }, fail)
    } },
    { name: "an account removed while the bar runs resets the filter at the next check", run: function(next, fail) {
      var c = make("accountgone", { account: "5", pollSeconds: 60 })
      waitFor(function() { return c.loaded && !c.updating }, 5000, function() {
        Quickshell.execDetached(["touch", Quickshell.env("FAKE_RILL_DIR") + "/account5-gone"])
        c.pollMs = 200
        waitFor(function() { return c.filter.account === "" && c.loaded && !c.updating }, 5000, function() {
          Quickshell.execDetached(["rm", "-f", Quickshell.env("FAKE_RILL_DIR") + "/account5-gone"])
          c.problem === "" ? next() : fail("problem " + c.problem)
        }, fail)
      }, fail)
    } },
    { name: "star, read and open", run: function(next, fail) {
      var c = make("normal")
      waitFor(function() { return c.loaded && !c.updating }, 5000, function() {
        root.calls = []
        if (c.star("12; rm -rf ~", true) || c.open("0")) return fail("accepted a bad ID")
        if (!c.star("12", true) || !c.stories[0].starred) return fail("star not shown at once")
        if (!c.markRead("11") || c.stories.length !== 1 || c.unread !== 1) return fail("read not shown at once")
        if (!c.open("12")) return fail("open refused")
        waitFor(function() { return named("open").length === 1 && root.libraryChanges === 3 && !c.updating
                                    && named("hyprctl").length === 1 }, 5000, function() {
          var expected = ["star 12 --json --timeout 15", "read 11 --json --timeout 15", "open 12 --json --timeout 40"]
          var actions = root.calls.filter(function(r) { return ["star", "read", "open"].indexOf(r.args[0]) >= 0 })
          if (JSON.stringify(actions.map(function(r) { return r.args.join(" ") })) !== JSON.stringify(expected))
            return fail(JSON.stringify(actions))
          // Hyprland is asked once to focus the window that open named.
          wait(500, function() {
            var focus = named("hyprctl")
            if (focus.length !== 1 || focus[0].code !== 0
                || JSON.stringify(focus[0].args) !== JSON.stringify(["hyprctl", "dispatch", 'hl.dsp.focus({ window = "pid:4242" })']))
              return fail(JSON.stringify(focus))
            next()
          })
        }, fail)
      }, fail)
    } },
    { name: "open falls back to Hyprland's older dispatcher, and focuses only a window it is told of", run: function(next, fail) {
      var c = make("legacyhypr")
      waitFor(function() { return c.loaded && !c.updating }, 5000, function() {
        root.calls = []
        c.open("12")
        waitFor(function() { return named("hyprctl").length === 2 }, 5000, function() {
          var tried = named("hyprctl").map(function(r) { return r.args.slice(2).join(" ") })
          var expected = ['hl.dsp.focus({ window = "pid:4242" })', "focuswindow pid:4242"]   // refused with status 0
          if (JSON.stringify(tried) !== JSON.stringify(expected)) return fail(JSON.stringify(tried))
          if (c.notice) return fail("a focus failure showed " + JSON.stringify(c.notice))
          c.open("11")   // a window that names no process
          waitFor(function() { return named("open").length === 2 && !c.updating }, 5000, function() {
            wait(500, function() { named("hyprctl").length === 2 ? next() : fail("focused a window open did not name") })
          }, fail)
        }, fail)
      }, fail)
    } },
    { name: "an open that answers late leaves focus alone", run: function(next, fail) {
      var c = make("slowopen")
      c.focusWithinMs = 300   // the fixture's open takes a second
      waitFor(function() { return c.loaded && !c.updating }, 5000, function() {
        root.calls = []
        c.open("12")
        waitFor(function() { return named("open").length === 1 && !c.updating }, 5000, function() {
          wait(500, function() { named("hyprctl").length === 0 ? next() : fail("focused after a late answer") })
        }, fail)
      }, fail)
    } },
    { name: "a slow refresh reports Rill's timeout", run: function(next, fail) {
      var c = make("slow", { refreshTimeoutSec: 5 })
      waitFor(function() { return c.loaded && !c.updating }, 5000, function() {
        if (!c.refresh() || !c.refreshing || c.refresh()) return fail("refresh not single")
        root.calls = []
        c.requestUpdate()   // queries carry on during the refresh
        c.open("12")        // and so do the story actions
        waitFor(function() { return named("status").length === 1 && named("open").length === 1 }, 1800, function() {
          if (!c.refreshing) return fail("refresh ended early")
          waitFor(function() { return !c.refreshing && c.notice }, 8000, function() {
            if (c.notice.code !== "failed" || c.notice.detail !== "Timed out after 1 s.") return fail(JSON.stringify(c.notice))
            next()
          }, fail)
        }, fail)
      }, fail)
    } },
    { name: "a hung refresh is stopped by the watchdog", run: function(next, fail) {
      var c = make("hung", { refreshTimeoutSec: 5 })
      waitFor(function() { return c.loaded && !c.updating }, 5000, function() {
        c.refresh()
        waitFor(function() { return !c.refreshing }, 25000, function() {
          if (!c.notice || c.notice.code !== "timeout") return fail(JSON.stringify(c.notice))
          var r = named("refresh")
          if (r.length !== 1 || !r[0].timedOut) return fail(JSON.stringify(r))
          next()
        }, fail)
      }, fail)
    } },
    { name: "an offline account", run: function(next, fail) {
      var c = make("offline")
      waitFor(function() { return c.loaded && !c.updating }, 5000, function() {
        c.refresh()
        waitFor(function() { return !c.refreshing && c.notice }, 5000, function() {
          if (c.notice.code !== "refreshFailed" || JSON.stringify(c.notice.names) !== '["Remote"]') return fail(JSON.stringify(c.notice))
          if (root.libraryChanges !== 1) return fail("the other monitors were not told: " + root.libraryChanges)
          if (c.problem !== "") return fail("an offline account is not a broken plugin: " + c.problem)
          next()
        }, fail)
      }, fail)
    } }
  ]

  function wait(ms, then) {
    var t = Qt.createQmlObject('import QtQuick; Timer { }', root)
    t.interval = ms
    t.triggered.connect(function() { t.destroy(); then() })
    t.start()
  }

  function waitFor(condition, timeoutMs, then, fail) {
    var waited = 0
    var step = function() {
      if (condition()) return then()
      if (waited >= timeoutMs) return fail("timed out waiting")
      waited += 50
      wait(50, step)
    }
    step()
  }

  function runNext() {
    if (root.index >= root.cases.length) {
      if (root.client) root.client.destroy()
      console.log("DONE " + root.failures + " failed")
      Qt.exit(root.failures === 0 ? 0 : 1)
      return
    }
    var current = root.cases[root.index]
    var finished = false
    var conclude = function(message) {
      if (finished) return
      finished = true
      if (message === undefined) console.log("PASS " + current.name)
      else { root.failures++; console.log("FAIL " + current.name + ": " + message) }
      root.index++
      Qt.callLater(root.runNext)
    }
    try {
      current.run(function() { conclude() }, function(message) { conclude(message || "failed") })
    } catch (e) {
      conclude("exception " + e)
    }
  }

  Component.onCompleted: Qt.callLater(runNext)
}
