import QtQuick
import Quickshell
import Quickshell.Io
import "Model.js" as Model

// Runs Rill's documented commands (docs/cli.md) for the bar widget and keeps what they report. It never reads
// Rill's database: every value comes from the command's JSON. Commands run with an argument list, never
// through a shell. At most one query, one story action and one refresh run at a time, each under a watchdog.
// After opening a story it asks Hyprland (hyprctl) to focus the Rill window.
// Requests for an update are debounced, and polling stops while `active` is false or the client is destroyed
// with the widget.
Scope {
  id: client

  property var settings: ({})
  readonly property var cfg: Model.config(settings)
  property bool active: true
  // { account, feed }: decimal ID strings, "" for all. Starts from the settings; setFilter changes it.
  property var filter: ({ account: client.cfg.account, feed: client.cfg.feed })
  property int debounceMs: 250
  // An open that answers later than this leaves focus alone: the user has likely moved on.
  property int focusWithinMs: 10000
  property int pollMs: Math.max(15, client.cfg.pollSeconds) * 1000
  readonly property var childEnvironment: Model.childEnvironment(Quickshell.env("OMARCHY_CHILD_QT_QPA_PLATFORMTHEME"))

  // What the last update found. `problem` is "", "missing", "unsupported", "malformed", "timeout" or "failed".
  property bool loaded: false
  property string problem: ""
  property string problemDetail: ""
  property int unread: 0
  property bool unreadCapped: false
  property var stories: []
  property var accounts: []
  property var feeds: []
  readonly property var feedTitles: Model.feedTitles(client.feeds)
  property bool updating: false
  property bool refreshing: false
  // The outcome of the last action, for a short while: { code, detail, names }. Codes: "refreshed",
  // "refreshFailed" (names of failed accounts), "timeout", "failed", "missing", "unsupported" and
  // "openUnsupported" (a Rill that lists and changes stories but predates `rill open`).
  property var notice: null

  // An action changed the library: copies of the widget on other monitors should update too.
  signal libraryChanged()
  // Every finished command, for tests: { args, started, timedOut, code }.
  signal commandFinished(var run)

  property int _generation: 0
  property bool _again: false
  property bool _listsWanted: true
  property var _actions: []
  property bool _acting: false
  property int _running: 0

  function requestUpdate() { debounce.restart() }
  function reloadLists() { client._listsWanted = true; requestUpdate() }

  function setFilter(next) {
    var f = { account: Model.isId(next && next.account) ? next.account : "", feed: Model.isId(next && next.feed) ? next.feed : "" }
    if (f.account === client.filter.account && f.feed === client.filter.feed) return
    client.filter = f
    client._generation++
    client.stories = []
    client.loaded = false
    debounce.stop()
    update()
  }

  function star(id, on) { return act(on ? "star" : "unstar", id) }
  function markRead(id) { return act("read", id) }
  function open(id) { return act("open", id) }

  // A refresh runs beside the story actions, not ahead of them: Rill serves both at once, and opening a story
  // must not wait for every feed to answer. At most one refresh runs.
  function refresh() {
    if (client.refreshing) return false
    client.refreshing = true
    var action = { kind: "refresh", args: Model.refreshArgs(client.cfg, client.filter, client.accounts, client.feeds),
                   timeoutMs: (client.cfg.refreshTimeoutSec + 10) * 1000 }   // Rill stops at its own --timeout first
    run(action.args, action.timeoutMs, function(r) { finishAction(action, r) })
    return true
  }

  function act(verb, id) {
    var args = Model.actionArgs(client.cfg, verb, id)
    if (!args) return false
    // Show the change at once; the next update confirms or corrects it.
    var list = client.stories.slice()
    for (var i = 0; i < list.length; i++) {
      if (list[i].id !== id) continue
      if (verb === "star" || verb === "unstar") list[i] = Object.assign({}, list[i], { starred: verb === "star" })
      else if (verb === "read" || verb === "open") {
        list.splice(i, 1)
        if (client.unread > 0) client.unread--
      }
      break
    }
    client.stories = list
    enqueue({ kind: verb, id: id, args: args, timeoutMs: (Model.actionTimeout(client.cfg, verb) + 10) * 1000,
              at: Date.now() })
    return true
  }

  function enqueue(action) {
    client._actions = client._actions.concat([action])
    nextAction()
  }

  function nextAction() {
    if (client._acting || client._actions.length === 0) return
    var action = client._actions[0]
    client._actions = client._actions.slice(1)
    client._acting = true
    run(action.args, action.timeoutMs, function(r) {
      client._acting = false
      finishAction(action, r)
      nextAction()
    })
  }

  function finishAction(action, r) {
    if (action.kind === "refresh") {
      client.refreshing = false
      var parsed = r.started && !r.timedOut ? Model.parseRefresh(r.stdout) : { ok: false }
      // A failed account still exits 1 and lists every account that ran.
      if (parsed.ok && (r.code === 0 || (r.code === 1 && parsed.failed.length > 0))) {
        showNotice(parsed.failed.length === 0 ? { code: "refreshed" } : { code: "refreshFailed", names: accountNames(parsed.failed) })
        client.libraryChanged()   // new stories for the other monitors' copies too
      } else if (r.started && !r.timedOut && r.code === 0) {
        showNotice({ code: "failed", detail: "" })
      } else {
        noteFailure(Model.failure(r))
      }
    } else if (r.code === 0 && r.started && !r.timedOut && Model.parse(r.stdout, action.kind).ok) {
      if (action.kind === "open" && Date.now() - action.at <= client.focusWithinMs) focusWindow(Model.parseOpenedPid(r.stdout))
      client.libraryChanged()
    } else {
      var f = r.started && !r.timedOut && r.code === 0 ? { problem: "malformed", detail: "" } : Model.failure(r)
      if (action.kind === "open" && f.problem === "unsupported") showNotice({ code: "openUnsupported" })
      else noteFailure(f)
    }
    update(true)
  }

  function noteFailure(f) {
    showNotice({ code: f.problem === "malformed" ? "failed" : f.problem, detail: f.detail })
    if (f.problem === "missing" || f.problem === "unsupported") { client.problem = f.problem; client.problemDetail = "" }
  }

  function accountNames(ids) {
    var names = []
    for (var i = 0; i < ids.length; i++) {
      var name = ids[i]
      for (var j = 0; j < client.accounts.length; j++) if (client.accounts[j].id === ids[i]) name = client.accounts[j].name
      names.push(name)
    }
    return names
  }

  function showNotice(n) {
    client.notice = n
    noticeTimer.restart()
  }

  // One update: the lists of accounts and feeds when wanted, then the count and the newest stories. A request
  // while one runs is remembered and runs once it ends. `soon` skips the debounce, after an action.
  function update(soon) {
    if (soon === true) { debounce.stop() }
    if (client.updating) { client._again = true; return }
    client.updating = true
    client._again = false
    var generation = client._generation
    var steps = []
    if (client._listsWanted) {
      client._listsWanted = false
      steps.push({ args: Model.listArgs(client.cfg, "accounts"), apply: function(t) {
        var r = Model.parseAccounts(t); if (r.ok) client.accounts = r.items; return r } })
      steps.push({ args: Model.listArgs(client.cfg, "feeds"), apply: function(t) {
        var r = Model.parseFeeds(t); if (r.ok) client.feeds = r.items; return r } })
    }
    var counted = Model.isId(client.filter.feed)
    var result = { unread: 0, capped: false, stories: [] }
    if (!counted) steps.push({ args: Model.statusArgs(client.cfg, client.filter), apply: function(t) {
      var r = Model.parseStatus(t); if (r.ok) result.unread = r.unread; return r } })
    steps.push({ args: Model.storiesArgs(client.cfg, client.filter), apply: function(t) {
      var r = Model.parseStories(t)
      if (r.ok) {
        result.stories = r.items.slice(0, client.cfg.limit)
        if (counted) { result.unread = r.items.length; result.capped = r.more }
      }
      return r
    } })
    runSteps(steps, 0, generation, result)
  }

  function runSteps(steps, index, generation, result) {
    if (index === steps.length) return finishUpdate(generation, { problem: "", detail: "" }, result)
    run(steps[index].args, 15000, function(r) {
      if (generation !== client._generation) return finishUpdate(generation, null, null)
      var failed = r.started && !r.timedOut && r.code === 0 ? null : Model.failure(r)
      if (!failed) {
        var parsed = steps[index].apply(r.stdout)
        if (!parsed.ok) failed = { problem: parsed.problem, detail: "" }
      }
      if (failed) return finishUpdate(generation, failed, null)
      runSteps(steps, index + 1, generation, result)
    })
  }

  function finishUpdate(generation, outcome, result) {
    client.updating = false
    if (generation === client._generation && outcome) {
      if (outcome.problem === "") {
        // Keep the list object when nothing changed, so the panel keeps its selection and scroll.
        if (JSON.stringify(result.stories) !== JSON.stringify(client.stories)) client.stories = result.stories
        client.unread = result.unread
        client.unreadCapped = result.capped
        client.loaded = true
        // A feed that has gone takes the filter back to everything.
        if (Model.isId(client.filter.feed) && client.feeds.length > 0 && !client.feedTitles.hasOwnProperty(client.filter.feed))
          Qt.callLater(function() { client.setFilter({}) })
      } else {
        // The lists may not have arrived, or may name an account or feed that has gone since: ask again next time.
        client._listsWanted = client._listsWanted || client.accounts.length === 0
                              || Model.isId(client.filter.account) || Model.isId(client.filter.feed)
      }
      // An account that has gone (status --account fails for it) takes the filter back to everything too.
      if (Model.isId(client.filter.account) && client.accounts.length > 0
          && !client.accounts.some(function(a) { return a.id === client.filter.account }))
        Qt.callLater(function() { client.setFilter({}) })
      client.problem = outcome.problem
      client.problemDetail = outcome.detail
    } else if (generation !== client._generation) {
      client._again = true
    }
    if (client._again) Qt.callLater(function() { client.update(true) })
  }

  // Hyprland may leave focus where it is when Rill asks for it, so ask Hyprland to focus the window that
  // showed the story. Its older dispatcher only when hyprctl ran and refused the newer one: a missing or hung
  // hyprctl is not asked again. Neither failing is worth a notice.
  function focusWindow(pid) {
    var commands = Model.focusCommands(pid)
    var attempt = function(i) {
      if (i >= commands.length) return
      runArgv(commands[i], commands[i], 5000, function(r) {
        if (r.started && !r.timedOut && !Model.focusDone(r)) attempt(i + 1)
      })
    }
    attempt(0)
  }

  // Run one Rill command. done({ started, timedOut, code, stdout, stderr }) runs exactly once.
  function run(args, timeoutMs, done) { runArgv([client.cfg.command].concat(args), args, timeoutMs, done) }

  // Run argv; commandFinished reports it as args.
  function runArgv(argv, args, timeoutMs, done) {
    var proc = jobComponent.createObject(client, { command: argv, timeoutMs: timeoutMs,
                                                   environment: client.childEnvironment })
    if (!proc) {
      done({ started: false, timedOut: false, code: -1, stdout: "", stderr: "" })
      return
    }
    client._running++
    proc.finished.connect(function(r) {
      client._running--
      client.commandFinished({ args: args, started: r.started, timedOut: r.timedOut, code: r.code })
      done(r)
      proc.destroy()
    })
    proc.running = true
  }

  Component {
    id: jobComponent

    // One command: its process, a watchdog and a grace period for output that never closes.
    Scope {
      id: job
      property alias command: proc.command
      property alias running: proc.running
      property alias environment: proc.environment
      property int timeoutMs: 15000
      property bool sawStart: false
      property bool timedOut: false
      property bool exitSeen: false
      property bool outDone: false
      property bool errDone: false
      property int exitCode: -1
      property bool done: false
      signal finished(var result)

      function settle(force) {
        if (job.done || (!force && !(job.exitSeen && job.outDone && job.errDone))) return
        job.done = true
        watchdog.stop()
        grace.stop()
        job.finished({ started: job.sawStart, timedOut: job.timedOut, code: job.exitCode,
                       stdout: String(out.text || ""), stderr: String(err.text || "") })
      }

      Process {
        id: proc
        stdout: StdioCollector { id: out; waitForEnd: true; onStreamFinished: { job.outDone = true; job.settle(false) } }
        stderr: StdioCollector { id: err; waitForEnd: true; onStreamFinished: { job.errDone = true; job.settle(false) } }
        onStarted: job.sawStart = true
        onExited: function(exitCode) {
          job.exitCode = exitCode
          job.exitSeen = true
          grace.start()   // output that never closes must not hold the queue
          job.settle(false)
        }
        // A command that cannot start (not installed, not executable) never starts or exits.
        onRunningChanged: if (!proc.running && !job.sawStart) Qt.callLater(function() { job.settle(true) })
      }

      Timer {
        id: watchdog
        interval: job.timeoutMs
        running: proc.running
        onTriggered: { job.timedOut = true; proc.running = false; grace.start() }
      }
      Timer { id: grace; interval: 2000; onTriggered: job.settle(true) }
    }
  }

  Timer {
    id: debounce
    interval: client.debounceMs
    onTriggered: client.update()
  }

  Timer {
    id: poll
    interval: client.pollMs
    repeat: true
    running: client.active && client.cfg.pollSeconds > 0
    onTriggered: client.requestUpdate()
  }

  Timer { id: noticeTimer; interval: 6000; onTriggered: client.notice = null }

  onActiveChanged: active ? requestUpdate() : debounce.stop()
  // A changed account or feed setting applies even after the panel chose another filter.
  property string _settingsFilter: client.cfg.account + ":" + client.cfg.feed
  on_SettingsFilterChanged: client.setFilter({ account: client.cfg.account, feed: client.cfg.feed })
  onCfgChanged: { client._listsWanted = true; requestUpdate() }
  Component.onCompleted: if (active) requestUpdate()
}
