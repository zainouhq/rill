# Query the local library

Use an existing library created by the current Rill schema. Queries also read
a version 4, 5 or 6 library, so they keep working while an older Rill window
that is still open holds the library at that version. Version 5 adds only an
index, version 6 only Read Later tags and version 7 only highlights, which
queries do not read. Without that
index, listing a large version 4 library is slower; quit the older window and
open Rill once to upgrade. An older schema needs that upgrade before queries work. Queries read one
committed SQLite snapshot, even with Rill open. They never start the GUI,
refresh feeds, forward requests, migrate the library or mark articles read.
Unsaved GUI changes become visible after commit. SQLite may use WAL shared
memory and temporary search tables. When nothing else has the library open,
SQLite normally removes empty WAL files beside a writable library. On macOS,
SQLite can keep the empty log and shared memory after close. For a clean copy
without these files, Rill lets SQLite initialize them before retrying the
read-only query. A library file without write permission can keep them until
Rill next opens it.

```sh
rill status --json
rill accounts
rill folders --account 1
rill feeds --account 1
rill articles --scope folder:5 --unread --since 1700000000 --limit 20
rill article 42 --account 1 --json
rill search "space telescope" --mode exact --scope feed:3 --starred
rill --db /tmp/example.db articles --limit 20 --after 1700000000:42
```

All commands accept `--json`, `--db PATH` (defaults to the GUI library) and
`--account ID` (defaults to all accounts). Options may precede or follow the
command. Spell options before the command exactly: Rill cannot tell a mistyped
one there from a Qt option that takes a value, so the launch parser reports it
("Unknown option") and exits 1. After the command it is a usage error (2). Use one quoted search argument. Use `--` before a search term
starting with a dash, after all options.

A bare word such as `help`, or a command combined with launch options such as
`--width`, is a usage error. It is no longer saved as `https://help`. Run
`rill -- help` to save such a host. URLs, dotted hosts, host and port pairs,
feed links and OPML files still open or forward as before.

For `articles` and `search`, choose `--scope all` (default, including saved
articles), `today`, `read-later`, `feed:ID` or `folder:ID` (includes descendants).
`today` lists what the GUI's Today row lists: articles published from local
midnight up to the next one, in this machine's time zone (set `TZ` to choose
another), including links saved to Read Later that day. Each invocation takes
the day at the moment it runs, so a cursor from `--scope today` belongs to its
day: after midnight, paging on with it returns no more rows.
Combine with either `--unread` or `--starred`. A scope outside the requested
account returns no rows. Search uses the GUI's expanded matching by default.
Choose `--mode expanded` or `--mode exact` explicitly to override it.

Like the GUI, `status`, `articles` and `search` leave out articles that a
rule in Settings → Rules hides. Starred and Read Later articles are
never hidden. Add `--show-hidden` to those commands to include hidden articles,
as the GUI's "Show hidden articles" setting does; the option does not follow
that setting. `article ID` returns an article whether or not it is hidden.
Rules run in the GUI, which stores each article's result when the article
arrives or a rule changes, so a query sees the result of the last committed
change.

Results sort newest first, breaking ties by descending article ID.
`--since SECONDS` includes the given Unix second (UTC). `--limit N` accepts
1–1000, default 200. Pass the returned cursor to `--after` with the same
filters and search to continue. Each invocation sees a fresh snapshot, so
changes including new vocabulary can affect later pages.

## Output version 1

Standard output is UTF-8. With `--json` it contains one object and a newline.
Every response has numeric `version` 1 and string `command`. Version 1 may
gain fields; a change to an existing field's meaning raises the version. IDs are positive
decimal strings for local SQLite rows, stable within this database. List
accounts, folders and feeds to find IDs for `--account` and `--scope`. Never
substitute remote provider IDs.

- `status` returns the numeric `unread` count. Text prints `Unread: N`.
- `accounts` returns `items` with `id`, `kind` (`local`, `readlater`,
  `freshrss` or `miniflux`) and `name`. Text columns are ID, kind and name.
- `folders` returns `items` with `id`, `accountId`, nullable `parentId` and
  `title`. Text columns are ID, account ID, parent ID (empty at the root) and
  title.
- `feeds` returns `items` with `id`, `accountId`, nullable `folderId` and
  `title`. Text columns are ID, account ID, folder ID (empty at the root) and
  title. As in the sidebar, an untitled feed shows its host.
- `articles` and `search` return `items` with `id`, `feedId`, `title`,
  numeric `publishedAt` (Unix seconds), and boolean `read`, `starred` and
  `hidden` (a rule hides it; true only with `--show-hidden`).
  `next` is a cursor string or null. Text columns are ID, feed ID, publication
  time and title. A final row beginning with `next` gives the cursor if present.
- `article ID` returns one `item` with the same fields, including `hidden`, plus `accountId`,
  `author` and plain-text `body`. Text prints the title and body on separate
  lines.

Text columns use tabs and replace control, line-separator and bidirectional
override characters with spaces. JSON keeps the original text. Empty lists
print nothing in text mode and use an empty JSON array. Credentials, server
addresses, user names, service errors and URL fields are omitted. A title that
is a web address appears as `[untitled]`. A Read Later link awaiting
extraction has an empty body. Treat account names, titles, authors and article
content as private, untrusted data.

Success exits 0. An inaccessible, locked or incompatible database, missing
account or unavailable article exits 1. Invalid query syntax exits 2.
Diagnostics go to standard error and name the cause. Open a library from an
older Rill once in the GUI before querying it.

A library copied into a read-only directory also needs its `-wal` and `-shm`
files, because SQLite cannot create them there. Query a writable copy instead.

# Change the library

Write commands change the library or reach the network. If Rill is open on
the same library, the command runs there: the window updates but is never
raised or focused, except by `open`. Otherwise the command opens the library itself, without a
window or display, and answers other commands that arrive while it runs.
Opening the window meanwhile waits for it, up to 30 seconds. Only one process
writes a library. Windows uses a named mutex for the volume and file ID and
a named pipe for the current user. Closing or terminating the writer releases
its handles. Under `%LOCALAPPDATA%\rill\library-paths`, Rill records which
name SQLite uses while a connection or a pending journal needs it. Queries
and recovery through a hard link use that same journal. If the recorded
name has been replaced, Rill refuses to open a different file through it.
Keep the database and its journal together during recovery.

On Linux and macOS the process holding `<database>.rill.lock` records its
socket in `<database>.rill.socket`, or keeps both in `/tmp/rill-<uid>` when
others can write to the library's folder. Commands reach it even if it was
started with `--socket` or another `XDG_RUNTIME_DIR`. A lock left by
another machine, in a synced home, is taken over. A Rill started before this
version does not take that lock, so restart a window started with `--socket`
after upgrading.

```sh
rill star 42 43 --json
rill read 42 --account 1
rill save https://example.org/post
rill save --stdin < address.txt
rill article 42 --full
rill discover https://example.org
rill subscribe https://example.org/feed.xml --title Example
rill subscribe https://example.org/feed.xml --account 3
rill unsubscribe 7 --yes
rill import subscriptions.opml
rill export > subscriptions.opml
rill export subscriptions.opml --yes
rill export --account 3 work.opml
rill export --read-later read-later.json
rill refresh --feed 7
rill sync --account 3 --json
rill open 42
```

All write commands accept `--json`, `--db PATH` and `--timeout SECONDS`
(1–600). The default timeout is 30 seconds for `read`, `unread`, `star`,
`unstar`, `import` and `open`, and 120 seconds for commands that reach the network.
Write commands never create a library: open Rill once, or create one with
`rill --import FILE`. They upgrade an older library as the window does.

- `read`, `unread`, `star` and `unstar` take 1–1000 article IDs and optional
  `--account ID`. If any ID is unknown, belongs to another account or cannot
  take the change in its account, the command exits 1 and changes nothing.
  Remote accounts queue one change per article for the next sync. Repeating
  a command adds nothing, and an unsent opposite change cancels it.
- `save URL` stores the link in Read Later first, then extracts the page.
  `extracted` says whether the saved article has its page text. A failed
  extraction still exits 0, keeps the link and any copy extracted earlier,
  and gives the reason on standard error. The link is stored without its
  `#section`, so saving another section of a page finds the same article.
  A part after `#` that starts with `!` or contains `/`, as in
  `#/posts/1`, may load a page of its own and is kept. `#!`, `#/` or `#!/`
  alone and a link's text highlight (`#:~:text=…`) are dropped. A link saved
  with its section by an earlier version stays as it is: saving that same
  address finds it, while the page's other addresses share an article of
  their own. A `user:password@` in the address is used to fetch the page and
  is not stored. An earlier version stored it. Saving the page again finds
  that article and leaves its link as it is.
- `save --stdin` reads that one address, in UTF-8, from standard input up to
  its end; `--timeout` counts from there. Other users can read a command's
  arguments in the process list, but not its input.
- `article ID --full` extracts the article's page if Rill has not stored it
  yet and prints the article as `article ID` does, with the page's text as
  `body`. If extraction fails, it exits 1 and the stored article is unchanged.
- `discover URL` lists the feeds a page advertises, or the URL itself if it is
  a feed. The address of a YouTube channel or playlist gives its feed. It reads
  nothing from the library.
- `subscribe URL` needs a direct feed URL, or the address of a YouTube channel
  or playlist. Run `discover` for another website first.
  It subscribes Local unless `--account` names a remote account that can
  subscribe. `--title` names the feed. An existing subscription exits 1.
  When the server subscribes but does something differently, such as keeping
  its own title, the command still exits 0 and says so on standard error.
- `unsubscribe FEED_ID --yes` removes a subscription with its articles,
  including starred ones. Without `--yes` it exits 2. Remote subscriptions are
  removed on the server.
- `import FILE` adds an OPML file's feeds to Local without fetching them.
  Run `refresh` afterwards.
- `export` writes Local's subscriptions, or those of `--account ID`, as OPML
  to standard output, or to `FILE`. Replacing an existing file needs `--yes`.
  As in Settings, a remote account's export leaves out the server address,
  username and token, and any `user:password@` in titles, feed addresses and
  site addresses. A key elsewhere in an address, such as `?token=…`, stays.
  If Rill can't tell where the login details in an address end, that feed is
  skipped, the command still exits 0 and names the feed ID on standard error.
  A site address or part of a title with that problem is left out instead.
  Local's addresses are exported as you entered them. An unknown account, Read
  Later, which has no subscriptions, or a library that cannot be read exits 1
  and writes nothing.
  Export reads one snapshot, like the queries.
- `export --read-later` writes Read Later as JSON instead, to standard output
  or to `FILE`: every saved link with its title, saved time, tags, read and
  star state, highlights and notes, and the notes that sync recovered. It
  works whether or not [sync](read-later-sync.md) is on. Page texts and images
  are not in it. `--account` cannot be combined with it. If part of the stored
  sync data cannot be read, the command still exits 0, exports the links and
  says on standard error that recovered notes may be missing. A library that
  an older Rill used last exits 1: open it in Rill once.
- `refresh` fetches every account now, or only `--account ID` or `--feed ID`,
  and waits until it finishes. `sync` sends queued changes to remote accounts
  and fetches from them, all or `--account ID`.
- `open ID` shows the article in the Rill window and asks for the window to
  come forward. A compositor may keep focus where it is (Hyprland does at
  times): `--json` names the window's process, for asking the compositor.
  It selects the article's feed (Read Later for a saved link) and opens any
  folder that hides it. An account filter that hides the article
  is lifted, and Starred gives way to Unread for an unstarred article, or
  Unread to All for a read one, in this window only: Rill still opens in the
  mode you chose. The article is marked read, as choosing it in the list
  does. It closes Settings and the web page view to
  show it, but leaves an open dialog alone. `--account ID` limits it to one
  account. Without a window on the library it starts Rill (the AppImage
  itself when run from one), which needs a display, and the started window
  keeps none of the command's input or output. A command-line Rill holding
  the library is waited for, as a launch of the window does. An unknown
  article starts nothing and exits 1. `open` reads the article first, so a
  library from an older Rill must be opened in Rill once, as for the
  queries. A window from before `open` makes it exit 1 until restarted.
  An AppImage run with `APPIMAGE_EXTRACT_AND_RUN` removes its files when the
  command exits: open the window first.

## Read Later export version 1

`export --read-later` writes one JSON object: `format` is
`rill-readlater-export`, `version` is 1, and

- `items` lists the saved links by address. Each has `url`, `title` (the
  address when there is no title), `saved_at` in milliseconds since 1970,
  boolean `read` and `starred`, `tags`, `highlights`, and `uid`, an ID that
  is the same on every synced device. `uids` has every ID the link was given
  when it was saved on several devices.
- a highlight has an `id`, the `quote`, the `note` or null, and `conflicts`:
  other texts of the note, written at the same time on another device.
- `recovered_notes` lists `url` and `notes`, in the form of highlights, for
  notes whose saved page or highlight is gone.

## Write output version 1

With `--json`, standard output contains one object and a newline, with
numeric `version` 1 and string `command`. IDs are decimal strings as in the
queries.

- `read`, `unread`, `star` and `unstar` return the number of articles whose
  state `changed`. Text prints `Changed: N`.
- `save` returns `item` with `id` and boolean `extracted`. Text columns are
  ID and `extracted` or `link`.
- `discover` returns `items` with `url`, `title` and boolean `feed`, which is
  false for a feed a page advertises without Rill having fetched it. Text
  columns are `feed` or `link`, URL and title.
- `subscribe` returns `item` with `id` and `accountId`. A remote feed's `id`
  is null until the account lists it. Text columns are feed ID and account ID.
- `unsubscribe` returns `item` with `id` and the numbers of `articles` and
  `starred` articles removed. Text columns are ID, articles and starred.
- `import` returns numeric `imported`, `folders` and `skipped`. Text prints
  `Imported N feeds in N folders (N skipped)`.
- `export FILE` returns numeric `exported` and `skipped`. Text prints
  `Exported N feeds`.
  Without `FILE`, standard output is the OPML document and `--json` is a
  usage error.
- `export --read-later FILE` returns numeric `exported`, `recovered_notes` and
  `unreadable`, the number of links whose sync data could not be read. Text
  prints `Exported 2 saved links and 1 recovered note`. Without `FILE`,
  standard output is the document described above and `--json` is a usage
  error.
- `open` returns `item` with the article's `id`, and `window` with the `pid`
  (a number) of the Rill process that shows it. Text prints the ID.
- `refresh` and `sync` return `accounts` with `id` and boolean `ok` for each
  account that ran. `sync` also returns the number of changes still
  `pending`. Text columns are ID and `ok` or `failed`, then `pending` and the
  count for `sync`. Feeds that fail inside a working account leave it `ok`,
  except the feed `--feed` names.

Success exits 0. An unknown ID, a failed save, a refused change, a failed
account or a timeout exits 1. `refresh` and `sync` still print their result
then. Invalid syntax, including a destructive command without `--yes`, exits
2. Diagnostics go to standard error.

A timed-out command may still complete in the open window. A request the
window has not started yet is dropped, and a subscription is never sent
twice, so it is safe to retry. A request the window reads only after its
command gave up waiting for the acknowledgement is not applied. Without the
window, a timed-out command stops at once, and a subscription already sent
to a server appears with the account's next sync. A command that opened the
library itself exits when its own work ends. A command it was serving then
takes over the library and finishes its own work. `export` accepts
`--timeout` but reads its snapshot without waiting. A Rill too old to answer these commands makes
them exit 1 until it is restarted.

## Omarchy bar

`integrations/omarchy-bar` is an optional Omarchy shell plugin that shows unread stories in the bar
and offers open, star, read and refresh. It uses only the commands and JSON documented here: `status`,
`accounts`, `feeds`, `articles`, `read`, `star`, `unstar`, `open` and `refresh`, always with `--json`.
After `open` it asks Hyprland, through `hyprctl`, to focus the window that `open` names.
It supports output version 1, and reports any other version, or a Rill without these commands, as
unsupported instead of guessing. See its README for installing and removing it.

## Browser extension

`integrations/browser` saves the current browser tab to Read Later. Its host runs `save --stdin`
with `--json` and passes the `extracted` acknowledgement to the extension's popup. See `docs/browser.md`.
