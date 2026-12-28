import QtQuick
import QtTest
import "../../../../integrations/omarchy-bar/Model.js" as Model

// The Omarchy bar plugin's reading of docs/cli.md, output version 1.
TestCase {
    name: "BarModel"

    function test_config() {
        const c = Model.config({})
        compare(c.command, "rill")
        compare(c.database, "")
        compare(c.limit, 10)
        compare(c.pollSeconds, 60)
        compare(c.refreshTimeoutSec, 25)
        const odd = Model.config({ command: "  ", database: "/tmp/x.db", account: "3", feed: "abc", limit: 500,
                                   pollSeconds: 2, refreshTimeoutSec: 9999 })
        compare(odd.command, "rill")
        compare(odd.database, "/tmp/x.db")
        compare(odd.account, "3")
        compare(odd.feed, "")                                   // not an ID
        compare(odd.limit, 50)
        compare(odd.pollSeconds, 15)                            // 0 turns polling off; anything else is at least 15
        compare(odd.refreshTimeoutSec, 600)
        compare(Model.config({ pollSeconds: 0 }).pollSeconds, 0)
        compare(Model.config({ command: "/opt/rill\nrm" }).command, "rill")
        compare(Model.config({ limit: "7" }).limit, 7)
        // shell.json keeps JSON types: an ID may arrive as a number.
        compare(Model.config({ account: 3, feed: 12 }).account, "3")
        compare(Model.config({ account: 3, feed: 12 }).feed, "12")
        compare(Model.config({ account: 0, feed: 1.5 }).account, "")
        compare(Model.config({ account: -2, feed: 1.5 }).feed, "")
    }

    function test_arguments() {
        const c = Model.config({ database: "/tmp/lib.db" })
        compare(Model.statusArgs(c, {}), ["status", "--json", "--db", "/tmp/lib.db"])
        compare(Model.statusArgs(Model.config({}), { account: "2" }), ["status", "--json", "--account", "2"])
        compare(Model.storiesArgs(Model.config({}), {}), ["articles", "--unread", "--limit", "10", "--json"])
        // A feed's count comes from its list: status counts accounts only.
        compare(Model.storiesArgs(Model.config({}), { account: "2", feed: "7" }),
                ["articles", "--unread", "--limit", "1000", "--scope", "feed:7", "--json"])
        compare(Model.storiesArgs(Model.config({}), { account: "2" }),
                ["articles", "--unread", "--limit", "10", "--account", "2", "--json"])
        compare(Model.listArgs(c, "feeds"), ["feeds", "--json", "--db", "/tmp/lib.db"])
        compare(Model.actionArgs(c, "star", "42"), ["star", "42", "--json", "--db", "/tmp/lib.db", "--timeout", "15"])
        compare(Model.actionArgs(c, "open", "42"), ["open", "42", "--json", "--db", "/tmp/lib.db", "--timeout", "40"])
        // Without a window, a refresh from the bar holds the library: open waits as long as that refresh may run.
        compare(Model.actionArgs(Model.config({ refreshTimeoutSec: 60 }), "open", "42"), ["open", "42", "--json", "--timeout", "75"])
        // Even after a full default refresh, a window the open starts has time to answer.
        compare(Model.actionTimeout(Model.config({}), "open"), 40)
        compare(Model.actionTimeout(Model.config({ refreshTimeoutSec: 600 }), "open"), 600)
        compare(Model.actionArgs(Model.config({ refreshTimeoutSec: 60 }), "star", "42"), ["star", "42", "--json", "--timeout", "15"])
        compare(Model.actionArgs(c, "unsubscribe", "42"), null)  // only the plugin's own actions
        compare(Model.actionArgs(c, "read", "42; rm -rf ~"), null)
        compare(Model.actionArgs(c, "read", "0"), null)
        compare(Model.actionArgs(c, "read", 42), null)
        compare(Model.refreshArgs(Model.config({}), {}, []), ["refresh", "--json", "--timeout", "25"])
        compare(Model.refreshArgs(Model.config({}), { account: "3", feed: "9" }, []),
                ["refresh", "--json", "--timeout", "25", "--feed", "9"])
        const accounts = [{ id: "1", kind: "local", name: "Local" }, { id: "2", kind: "readlater", name: "Read Later" }]
        compare(Model.refreshArgs(Model.config({}), { account: "1" }, accounts), ["refresh", "--json", "--timeout", "25", "--account", "1"])
        // Read Later has no feeds to refresh: refresh everything instead, for its account or its one feed.
        compare(Model.refreshArgs(Model.config({}), { account: "2" }, accounts), ["refresh", "--json", "--timeout", "25"])
        const feeds = [{ id: "1", accountId: "2", title: "Read Later" }, { id: "3", accountId: "1", title: "Tech" }]
        compare(Model.refreshArgs(Model.config({}), { account: "2", feed: "1" }, accounts, feeds), ["refresh", "--json", "--timeout", "25"])
        compare(Model.refreshArgs(Model.config({}), { account: "", feed: "1" }, accounts, feeds), ["refresh", "--json", "--timeout", "25"])
        compare(Model.refreshArgs(Model.config({}), { account: "", feed: "3" }, accounts, feeds),
                ["refresh", "--json", "--timeout", "25", "--feed", "3"])
    }

    function test_envelope() {
        compare(Model.parse('{"command":"status","unread":3,"version":1}\n', "status").ok, true)
        compare(Model.parse("", "status").problem, "malformed")
        compare(Model.parse("{not json", "status").problem, "malformed")
        compare(Model.parse("[1,2]", "status").problem, "malformed")
        compare(Model.parse("null", "status").problem, "malformed")
        compare(Model.parse('{"command":"feeds","version":1}', "status").problem, "malformed")
        compare(Model.parse('{"command":"status","version":"1"}', "status").problem, "malformed")
        compare(Model.parse('{"command":"status","version":2,"unread":1}', "status").problem, "unsupported")
        let big = '{"command":"status","version":1,"pad":"'
        while (big.length < Model.MAX_OUTPUT) big += big
        compare(Model.parse(big + '"}', "status").problem, "malformed")
    }

    function test_status() {
        compare(Model.parseStatus('{"command":"status","unread":0,"version":1}').unread, 0)
        compare(Model.parseStatus('{"command":"status","unread":12,"version":1}').unread, 12)
        compare(Model.parseStatus('{"command":"status","unread":-1,"version":1}').problem, "malformed")
        compare(Model.parseStatus('{"command":"status","unread":1.5,"version":1}').problem, "malformed")
        compare(Model.parseStatus('{"command":"status","version":1}').problem, "malformed")
    }

    function test_stories() {
        const text = JSON.stringify({ command: "articles", version: 1, next: "1700000000:3", items: [
            { id: "11", feedId: "3", title: "<img src=\"https://example.invalid/t\">Hi\u202e\n there", publishedAt: 1700000100,
              read: false, starred: true, hidden: false },
            { id: "x", feedId: "3", title: "bad id", publishedAt: 1, read: false, starred: false },
            { id: "12", feedId: "3", title: 42, publishedAt: 1, read: false, starred: false },
            { id: "13", feedId: "4", title: "", publishedAt: 1700000000, read: false, starred: false },
            { id: "14", feedId: "4", title: "Read meanwhile", publishedAt: 1700000000, read: true, starred: false }
        ] })
        const r = Model.parseStories(text)
        verify(r.ok)
        compare(r.more, true)
        compare(r.items.length, 2)                              // malformed rows and read ones are left out
        compare(r.items[0].id, "11")
        compare(r.items[0].starred, true)
        // Markup stays text, and control and direction characters cannot reorder or break the row.
        compare(r.items[0].title, "<img src=\"https://example.invalid/t\">Hi there")
        compare(r.items[1].title, "")
        const longTitle = Model.parseStories(JSON.stringify({ command: "articles", version: 1, next: null,
            items: [{ id: "1", feedId: "1", title: "x".repeat(1000), publishedAt: 1, read: false, starred: false }] }))
        compare(longTitle.more, false)
        compare(longTitle.items[0].title.length, Model.MAX_TITLE)
        verify(longTitle.items[0].title.endsWith("…"))
        compare(Model.parseStories('{"command":"articles","version":1,"items":{},"next":null}').problem, "malformed")
        compare(Model.parseStories('{"command":"articles","version":1,"items":[],"next":null}').items.length, 0)
    }

    function test_lists() {
        const feeds = Model.parseFeeds(JSON.stringify({ command: "feeds", version: 1, items: [
            { id: "1", accountId: "2", folderId: null, title: "Read Later" },
            { id: "3", accountId: "1", folderId: "1", title: "Tech" },
            { id: "x", accountId: "1", title: "Bad" }] }))
        compare(feeds.items.length, 2)
        compare(feeds.items[1].title, "Tech")
        const accounts = Model.parseAccounts(JSON.stringify({ command: "accounts", version: 1, items: [
            { id: "1", kind: "local", name: "Local" }, { id: "2", kind: "readlater", name: "Read Later" },
            { id: "5", kind: "freshrss", name: "Home\nserver" }, { id: "6", kind: "mystery", name: "Future" }] }))
        compare(accounts.items.length, 4)                       // a later kind is still an account
        compare(accounts.items[2].name, "Home server")
        const options = Model.filterOptions(accounts.items, feeds.items, function(key, fallback) { return fallback })
        compare(options[0].value, "")
        compare(options[1].value, "account:1")
        compare(options[options.length - 1].value, "feed:3")
        compare(options[options.length - 1].description, "Local")
        compare(Model.filterFrom("feed:3", feeds.items), { account: "1", feed: "3" })
        compare(Model.filterFrom("account:5", feeds.items), { account: "5", feed: "" })
        compare(Model.filterFrom("feed:99", feeds.items), { account: "", feed: "" })   // gone: back to everything
        compare(Model.filterFrom("bogus", feeds.items), { account: "", feed: "" })
        compare(Model.filterValue({ account: "1", feed: "3" }), "feed:3")
        compare(Model.filterValue({ account: "5", feed: "" }), "account:5")
        compare(Model.feedTitles(feeds.items)["3"], "Tech")
    }

    function test_refresh() {
        const ok = Model.parseRefresh('{"accounts":[{"id":"1","ok":true}],"command":"refresh","version":1}')
        compare(ok.failed, [])
        const offline = Model.parseRefresh('{"accounts":[{"id":"1","ok":true},{"id":"5","ok":false}],"command":"refresh","version":1}')
        compare(offline.failed, ["5"])
        compare(Model.parseRefresh('{"command":"refresh","version":1}').problem, "malformed")
    }

    function test_open() {
        const reply = '{"command":"open","item":{"id":"12"},"window":{"pid":4242},"version":1}'
        compare(Model.parseOpenedPid(reply), 4242)
        compare(Model.parseOpenedPid('{"command":"open","item":{"id":"12"},"version":1}'), 0)   // a window from before
        compare(Model.parseOpenedPid('{"command":"open","window":{"pid":"4242"},"version":1}'), 0)
        compare(Model.parseOpenedPid('{"command":"open","window":{"pid":1},"version":1}'), 0)   // init is never Rill
        compare(Model.parseOpenedPid('{"command":"open","window":{"pid":42.5},"version":1}'), 0)
        compare(Model.parseOpenedPid('{"command":"open","window":{"pid":99999999},"version":1}'), 0)
        compare(Model.parseOpenedPid('{"command":"star","window":{"pid":4242},"version":1}'), 0)
        compare(Model.parseOpenedPid('{"command":"open","window":{"pid":4242},"version":2}'), 0)
        compare(Model.focusCommands(4242), [["hyprctl", "dispatch", 'hl.dsp.focus({ window = "pid:4242" })'],
                                            ["hyprctl", "dispatch", "focuswindow", "pid:4242"]])
        compare(Model.focusCommands(0), [])
        compare(Model.focusCommands("4242; rm"), [])
        compare(Model.focusCommands(1e21), [])
        compare(Model.focusCommands(4194305), [])
        verify(Model.focusDone({ started: true, timedOut: false, code: 0, stdout: "ok\n" }))
        verify(!Model.focusDone({ started: true, timedOut: false, code: 0, stdout: "Invalid dispatcher\n" }))
        verify(!Model.focusDone({ started: true, timedOut: false, code: 7, stdout: "" }))
        verify(!Model.focusDone({ started: true, timedOut: true, code: -1, stdout: "" }))
        verify(!Model.focusDone({ started: false, timedOut: false, code: -1, stdout: "" }))
    }

    function test_failure() {
        compare(Model.failure({ started: false }).problem, "missing")
        compare(Model.failure({ started: true, code: 127, stderr: "" }).problem, "missing")
        compare(Model.failure({ started: true, timedOut: true, code: 15 }).problem, "timeout")
        // The packaged Rill before the command-line interface: the plugin always passes --json.
        compare(Model.failure({ started: true, code: 1, stderr: "rill: Unknown option 'json'.\n" }).problem, "unsupported")
        // A Rill from before `rill open` (RILL-47) does not know the command.
        compare(Model.failure({ started: true, code: 2, stderr: "Unknown command: open. Run 'rill -- open' to save it as a web address.\nUsage: rill ...\n" }).problem, "unsupported")
        const f = Model.failure({ started: true, code: 1, stderr: "\nCannot open the library read-only: unable\u0007 to open\n" })
        compare(f.problem, "failed")
        compare(f.detail, "Cannot open the library read-only: unable to open")
        compare(Model.failure({ started: true, code: 2, stderr: "" }).detail, "")
    }

    // The panel follows the selected story by ID. When a poll removes it, the cursor goes to the story that took
    // its place, on the story itself: never onto another story's star or read button.
    function test_keepSelection() {
        const list = [{ id: "5" }, { id: "6" }, { id: "7" }]
        compare(Model.keepSelection(list, "6", 1, 2), { id: "6", stop: 2 })
        compare(Model.keepSelection([{ id: "5" }, { id: "7" }], "6", 1, 2), { id: "7", stop: 0 })
        compare(Model.keepSelection([{ id: "5" }], "6", 1, 1), { id: "5", stop: 0 })
        compare(Model.keepSelection([], "6", 1, 1), { id: "", stop: 0 })
        compare(Model.keepSelection(list, "", -1, 0), { id: "5", stop: 0 })
    }

    // Commands, and the window `rill open` may start, get the environment Omarchy gives the apps it launches,
    // not the shell's own overrides.
    function test_childEnvironment() {
        compare(Model.childEnvironment("qtengine"), { MALLOC_CONF: null, QT_NO_XDG_DESKTOP_PORTAL: null,
            OMARCHY_CHILD_QT_QPA_PLATFORMTHEME: null, OMARCHY_STARTUP_BACKGROUND: null,
            OMARCHY_STARTUP_COVER_IMAGE: null, QT_QPA_PLATFORMTHEME: "qtengine" })
        compare(Model.childEnvironment("").QT_QPA_PLATFORMTHEME, null)
        compare(Model.childEnvironment(undefined).QT_QPA_PLATFORMTHEME, null)
    }

    // Placeholders filled in one pass: a feed title with %2 in it keeps it, and never takes the next value.
    function test_fill() {
        compare(Model.fill("%1 · %2", ["100%2F off", "5 min"]), "100%2F off · 5 min")
        compare(Model.fill("%1 · %2", ["%1", "x"]), "%1 · x")
        compare(Model.fill("%2 then %1", ["a", "b"]), "b then a")
        compare(Model.fill("%1 and %3", ["a"]), "a and %3")
    }

    function test_labels() {
        compare(Model.countLabel(0, false), "")
        compare(Model.countLabel(7, false), "7")
        compare(Model.countLabel(1000, true), "999+")
        compare(Model.countLabel(1000, false), "999+")
        compare(Model.countLabel(12, true), "12+")
        compare(Model.age(1000, 1030), { unit: "now", value: 0 })
        compare(Model.age(1000, 1000 + 5 * 60), { unit: "minutes", value: 5 })
        compare(Model.age(1000, 1000 + 3 * 3600 + 5), { unit: "hours", value: 3 })
        compare(Model.age(1000, 1000 + 2 * 86400), { unit: "days", value: 2 })
        compare(Model.age(5000, 1000), { unit: "now", value: 0 })   // a clock behind the feed's
    }
}
