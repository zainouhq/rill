# Query the local library

Use an existing library created by the current Rill schema. Queries read one
committed SQLite snapshot, even with Rill open. They never start the GUI,
refresh feeds, forward requests, migrate the library or mark articles read.
Unsaved GUI changes become visible after commit. SQLite may use WAL shared
memory and temporary search tables. When nothing else has the library open,
the query removes empty WAL files beside a writable library. A library file
without write permission keeps them until Rill next opens it.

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
articles), `read-later`, `feed:ID` or `folder:ID` (includes descendants).
Combine with either `--unread` or `--starred`. A scope outside the requested
account returns no rows. Search uses the GUI's expanded matching by default.
Choose `--mode expanded` or `--mode exact` explicitly to override it.

Like the GUI, `status`, `articles` and `search` leave out articles that a
rule in Settings → Hidden articles hides. Starred and Read Later articles are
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
