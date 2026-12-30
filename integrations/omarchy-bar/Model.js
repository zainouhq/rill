// Rill's command-line JSON (docs/cli.md, output version 1) as the bar plugin reads it. Pure functions: the
// plugin's QML and its tests share them. Everything the command prints is untrusted: IDs are checked,
// text is bounded and flattened to one line, and anything unexpected is reported rather than shown.

var OUTPUT_VERSION = 1
var MAX_OUTPUT = 4 * 1024 * 1024      // characters of one reply; 1000 articles stay far below it
var MAX_TITLE = 300
var MAX_NAME = 120
var MAX_DETAIL = 200
var FEED_LIMIT = 1000                 // a feed's count comes from its list, which stops here

var ACTION_TIMEOUT = { star: 15, unstar: 15, read: 15, unread: 15, open: 30 }

// Seconds an action may take. Without a window, a refresh from the bar holds the library and `open` waits for
// it, so open waits as long as that refresh may run, then leaves the window it starts 15 s to answer.
// Rill takes no timeout above 600 s.
function actionTimeout(cfg, verb) {
    return verb === "open" ? Math.min(600, Math.max(ACTION_TIMEOUT.open, cfg.refreshTimeoutSec + 15)) : ACTION_TIMEOUT[verb]
}

function isId(value) {
    return typeof value === "string" && /^[1-9][0-9]{0,18}$/.test(value)
}

function clampInt(value, fallback, min, max) {
    var n = typeof value === "string" && /^-?[0-9]+$/.test(value.trim()) ? parseInt(value, 10) : value
    if (typeof n !== "number" || !isFinite(n)) return fallback
    return Math.max(min, Math.min(max, Math.round(n)))
}

// One line of plain text: control, separator and direction characters become spaces, runs of spaces one.
function plainLine(text, max) {
    var s = String(text === undefined || text === null ? "" : text)
        .replace(/[\u0000-\u001f\u007f-\u009f\u2028\u2029\u200e\u200f\u202a-\u202e\u2066-\u2069]/g, " ")
        .replace(/\s+/g, " ").trim()
    if (s.length > max) s = s.substring(0, max - 1) + "…"
    return s
}

// An ID setting: a decimal string, or the positive whole number shell.json may hold instead.
function idSetting(value) {
    if (typeof value === "number" && value > 0 && Math.floor(value) === value && value <= Number.MAX_SAFE_INTEGER)
        return String(value)
    return isId(value) ? value : ""
}

// The widget's settings (manifest.json "defaults"), bounded. Unknown or unusable values fall back.
function config(settings) {
    var s = settings || {}
    var command = typeof s.command === "string" ? s.command.trim() : ""
    if (command === "" || /[\n\r\u0000]/.test(command)) command = "rill"
    var database = typeof s.database === "string" && !/[\n\r\u0000]/.test(s.database) ? s.database.trim() : ""
    var poll = clampInt(s.pollSeconds, 60, 0, 3600)
    if (poll > 0 && poll < 15) poll = 15
    return {
        command: command,
        database: database,
        account: idSetting(s.account),
        feed: idSetting(s.feed),
        limit: clampInt(s.limit, 10, 1, 50),
        pollSeconds: poll,
        refreshTimeoutSec: clampInt(s.refreshTimeoutSec, 25, 5, 600)
    }
}

function common(cfg) {
    return cfg.database ? ["--json", "--db", cfg.database] : ["--json"]
}

function statusArgs(cfg, filter) {
    var args = ["status"].concat(common(cfg))
    if (filter && isId(filter.account)) args.push("--account", filter.account)
    return args
}

// A feed's unread count is the length of its list: status counts whole accounts only.
function storiesArgs(cfg, filter) {
    var f = filter || {}
    var args = ["articles", "--unread", "--limit", String(isId(f.feed) ? FEED_LIMIT : cfg.limit)]
    if (isId(f.feed)) args.push("--scope", "feed:" + f.feed)
    else if (isId(f.account)) args.push("--account", f.account)
    return args.concat(["--json"]).concat(cfg.database ? ["--db", cfg.database] : [])
}

function listArgs(cfg, command) {
    return [command].concat(common(cfg))
}

function actionArgs(cfg, verb, id) {
    if (!ACTION_TIMEOUT.hasOwnProperty(verb) || !isId(id)) return null
    return [verb, id].concat(common(cfg)).concat(["--timeout", String(actionTimeout(cfg, verb))])
}

// Refresh what the filter shows. Read Later has no feeds of its own: refreshing its account or its one feed
// refreshes everything.
function refreshArgs(cfg, filter, accounts, feeds) {
    var f = filter || {}
    var args = ["refresh"].concat(common(cfg)).concat(["--timeout", String(cfg.refreshTimeoutSec)])
    var account = f.account
    if (isId(f.feed)) {
        for (var j = 0; j < (feeds || []).length; j++) if (feeds[j].id === f.feed) account = feeds[j].accountId
    }
    if (isId(account)) {
        for (var i = 0; i < (accounts || []).length; i++)
            if (accounts[i].id === account && accounts[i].kind === "readlater") return args
    }
    if (isId(f.feed)) return args.concat(["--feed", f.feed])
    if (isId(f.account)) return args.concat(["--account", f.account])
    return args
}

// One reply: a JSON object for the expected command, in output version 1. A later version may change
// what fields mean, so it is reported as unsupported rather than guessed at.
function parse(text, command) {
    if (typeof text !== "string" || text.length === 0 || text.length > MAX_OUTPUT) return { ok: false, problem: "malformed" }
    var value
    try {
        value = JSON.parse(text)
    } catch (e) {
        return { ok: false, problem: "malformed" }
    }
    if (value === null || typeof value !== "object" || Array.isArray(value) || typeof value.version !== "number")
        return { ok: false, problem: "malformed" }
    if (value.version !== OUTPUT_VERSION) return { ok: false, problem: "unsupported" }
    if (value.command !== command) return { ok: false, problem: "malformed" }
    return { ok: true, value: value }
}

function parseStatus(text) {
    var r = parse(text, "status")
    if (!r.ok) return r
    var n = r.value.unread
    if (typeof n !== "number" || n < 0 || Math.floor(n) !== n) return { ok: false, problem: "malformed" }
    return { ok: true, unread: n }
}

// Unread articles, newest first. Rows that are malformed, or already read, are left out.
function parseStories(text) {
    var r = parse(text, "articles")
    if (!r.ok) return r
    if (!Array.isArray(r.value.items)) return { ok: false, problem: "malformed" }
    var items = []
    for (var i = 0; i < r.value.items.length && items.length < FEED_LIMIT; i++) {
        var a = r.value.items[i]
        if (!a || !isId(a.id) || !isId(a.feedId) || typeof a.title !== "string" || typeof a.publishedAt !== "number"
            || a.read === true) continue
        items.push({ id: a.id, feedId: a.feedId, title: plainLine(a.title, MAX_TITLE), publishedAt: a.publishedAt,
                     starred: a.starred === true })
    }
    return { ok: true, items: items, more: typeof r.value.next === "string" }
}

function parseItems(text, command, convert) {
    var r = parse(text, command)
    if (!r.ok) return r
    if (!Array.isArray(r.value.items)) return { ok: false, problem: "malformed" }
    var items = []
    for (var i = 0; i < r.value.items.length; i++) {
        var item = r.value.items[i] ? convert(r.value.items[i]) : null
        if (item) items.push(item)
    }
    return { ok: true, items: items }
}

function parseFeeds(text) {
    return parseItems(text, "feeds", function(f) {
        if (!isId(f.id) || !isId(f.accountId) || typeof f.title !== "string") return null
        return { id: f.id, accountId: f.accountId, title: plainLine(f.title, MAX_NAME) }
    })
}

function parseAccounts(text) {
    return parseItems(text, "accounts", function(a) {
        if (!isId(a.id) || typeof a.kind !== "string" || typeof a.name !== "string") return null
        return { id: a.id, kind: plainLine(a.kind, 20), name: plainLine(a.name, MAX_NAME) }
    })
}

// refresh exits 1 when an account failed, and still prints every account it ran.
function parseRefresh(text) {
    var r = parse(text, "refresh")
    if (!r.ok) return r
    if (!Array.isArray(r.value.accounts)) return { ok: false, problem: "malformed" }
    var failed = []
    for (var i = 0; i < r.value.accounts.length; i++) {
        var a = r.value.accounts[i]
        if (a && isId(a.id) && a.ok === false) failed.push(a.id)
    }
    return { ok: true, failed: failed }
}

// Linux process IDs stay below 2^22; anything else is not one. 1 is init, never Rill.
function isPid(value) {
    return typeof value === "number" && Math.floor(value) === value && value > 1 && value <= 4194304
}

// The process of the window that `open` showed the story in, or 0 when the reply names none (a window from
// before RILL-48's focus step).
function parseOpenedPid(text) {
    var r = parse(text, "open")
    if (!r.ok || !r.value.window || typeof r.value.window !== "object") return 0
    return isPid(r.value.window.pid) ? r.value.window.pid : 0
}

// Hyprland's commands to focus a process's window: its Lua dispatcher first (0.57 has it), then the
// dispatcher before it, as omarchy-hyprland-focus-app does. Argument lists, never a shell string.
function focusCommands(pid) {
    if (!isPid(pid)) return []
    return [["hyprctl", "dispatch", 'hl.dsp.focus({ window = "pid:' + pid + '" })'],
            ["hyprctl", "dispatch", "focuswindow", "pid:" + pid]]
}

// hyprctl answers "ok" when it ran the dispatch. Otherwise it says why, on some versions with exit status 0.
function focusDone(run) {
    return run.started && !run.timedOut && run.code === 0 && String(run.stdout || "").trim() === "ok"
}

// Why a command produced no usable reply. run: { started, timedOut, code, stderr }.
function failure(run) {
    if (!run || run.started !== true || run.code === 127) return { problem: "missing", detail: "" }
    if (run.timedOut === true) return { problem: "timeout", detail: "" }
    var err = typeof run.stderr === "string" ? run.stderr : ""
    // A Rill without the command-line interface reads --json as an unknown launch option, and one from
    // before `rill open` does not know that command.
    if (/Unknown option|Unknown command/.test(err)) return { problem: "unsupported", detail: "" }
    var lines = err.split("\n")
    for (var i = 0; i < lines.length; i++) {
        var line = plainLine(lines[i], MAX_DETAIL)
        if (line !== "") return { problem: "failed", detail: line }
    }
    return { problem: "failed", detail: "" }
}

// The panel's cursor after the list changed: the same story if it is still there, otherwise the one now at its
// place, on the story itself rather than a button of another story.
function keepSelection(stories, selectedId, lastIndex, stop) {
    var list = stories || []
    for (var i = 0; i < list.length; i++) if (list[i].id === selectedId) return { id: selectedId, stop: stop }
    if (list.length === 0) return { id: "", stop: 0 }
    return { id: list[Math.max(0, Math.min(lastIndex, list.length - 1))].id, stop: 0 }
}

// The environment for Rill's commands: Omarchy's shell runs with overrides of its own (no Qt platform theme,
// no desktop portal, its allocator settings) that its launched apps must not inherit, as Util.childEnvPrefix()
// undoes them. A window that `rill open` starts inherits this. null unsets a variable.
function childEnvironment(savedTheme) {
    return { MALLOC_CONF: null, QT_NO_XDG_DESKTOP_PORTAL: null, OMARCHY_CHILD_QT_QPA_PLATFORMTHEME: null,
             OMARCHY_STARTUP_BACKGROUND: null, OMARCHY_STARTUP_COVER_IMAGE: null,
             QT_QPA_PLATFORMTHEME: typeof savedTheme === "string" && savedTheme !== "" ? savedTheme : null }
}

// A translated string with its %1, %2... placeholders filled in one pass, so a value that itself contains
// "%2" (a feed title, an account name) is never filled again.
function fill(template, values) {
    return String(template).replace(/%([1-9])/g, function(match, n) {
        var v = values[Number(n) - 1]
        return v === undefined ? match : String(v)
    })
}

function countLabel(count, capped) {
    if (!(count > 0)) return ""
    if (count > 999) return "999+"
    return capped ? count + "+" : String(count)
}

function age(publishedAt, now) {
    var seconds = Math.max(0, now - publishedAt)
    if (seconds < 60) return { unit: "now", value: 0 }
    if (seconds < 3600) return { unit: "minutes", value: Math.floor(seconds / 60) }
    if (seconds < 86400) return { unit: "hours", value: Math.floor(seconds / 3600) }
    return { unit: "days", value: Math.floor(seconds / 86400) }
}

function feedTitles(feeds) {
    var map = {}
    for (var i = 0; i < (feeds || []).length; i++) map[feeds[i].id] = feeds[i].title
    return map
}

// The filter menu: everything, each account, then each feed under its account's name. tr(key, fallback)
// translates the plugin's own labels.
function filterOptions(accounts, feeds, tr) {
    var t = tr || function(key, fallback) { return fallback }
    var names = {}
    var options = [{ value: "", label: t("filter.all", "All accounts") }]
    for (var i = 0; i < (accounts || []).length; i++) {
        names[accounts[i].id] = accounts[i].name
        options.push({ value: "account:" + accounts[i].id, label: accounts[i].name, description: t("filter.account", "Account") })
    }
    for (var j = 0; j < (feeds || []).length; j++)
        options.push({ value: "feed:" + feeds[j].id, label: feeds[j].title || t("story.untitled", "Untitled"),
                       description: names[feeds[j].accountId] || "" })
    return options
}

// A menu value back to { account, feed }. A feed that has gone falls back to everything.
function filterFrom(value, feeds) {
    var none = { account: "", feed: "" }
    var m = /^(account|feed):([1-9][0-9]{0,18})$/.exec(typeof value === "string" ? value : "")
    if (!m) return none
    if (m[1] === "account") return { account: m[2], feed: "" }
    for (var i = 0; i < (feeds || []).length; i++)
        if (feeds[i].id === m[2]) return { account: feeds[i].accountId, feed: m[2] }
    return none
}

function filterValue(filter) {
    if (filter && isId(filter.feed)) return "feed:" + filter.feed
    if (filter && isId(filter.account)) return "account:" + filter.account
    return ""
}

if (typeof module !== "undefined") {
    module.exports = {
        OUTPUT_VERSION: OUTPUT_VERSION, MAX_OUTPUT: MAX_OUTPUT, MAX_TITLE: MAX_TITLE, FEED_LIMIT: FEED_LIMIT,
        isId: isId, plainLine: plainLine, actionTimeout: actionTimeout, config: config, statusArgs: statusArgs, storiesArgs: storiesArgs,
        listArgs: listArgs, actionArgs: actionArgs, refreshArgs: refreshArgs, parse: parse, parseStatus: parseStatus,
        parseStories: parseStories, parseFeeds: parseFeeds, parseAccounts: parseAccounts, parseRefresh: parseRefresh,
        parseOpenedPid: parseOpenedPid, focusCommands: focusCommands, focusDone: focusDone,
        failure: failure, childEnvironment: childEnvironment, keepSelection: keepSelection, fill: fill, countLabel: countLabel, age: age, feedTitles: feedTitles, filterOptions: filterOptions,
        filterFrom: filterFrom, filterValue: filterValue
    }
}
