# Query the local library

Use an existing library created by the current Rill schema. Queries read one
committed SQLite snapshot, even with Rill open. They never start the GUI,
refresh feeds, forward requests, migrate the library or mark articles read.
Unsaved GUI changes become visible after commit. SQLite may use WAL shared
memory and temporary search tables.

```sh
rill status --json
rill feeds --account 1
rill articles --scope folder:5 --unread --since 1700000000 --limit 20
rill article 42 --account 1 --json
rill search "space telescope" --mode exact --scope feed:3 --starred
rill --db /tmp/example.db articles --limit 20 --after 1700000000:42
```

All commands accept `--json`, `--db PATH` (defaults to the GUI library) and
`--account ID` (defaults to all accounts). Options may precede or follow the
command. Use one quoted search argument. Use `--` before a search term
starting with a dash, after all options.

The five command words are no longer saved as web addresses. Run
`rill -- status` to save a host with one of these names. Any other bare word
still opens or forwards a Read Later save, as before.

For `articles` and `search`, choose `--scope all` (default, including saved
articles), `read-later`, `feed:ID` or `folder:ID` (includes descendants).
Combine with either `--unread` or `--starred`. A scope outside the requested
account returns no rows. Search uses the GUI's expanded matching by default.
Choose `--mode expanded` or `--mode exact` explicitly to override it.

Results sort newest first, breaking ties by descending article ID.
`--since SECONDS` includes the given Unix second (UTC). `--limit N` accepts
1–1000, default 200. Pass the returned cursor to `--after` with the same
filters and search to continue. Each invocation sees a fresh snapshot, so
changes including new vocabulary can affect later pages.

## Output version 1

Standard output is UTF-8. With `--json` it contains one object and a newline.
Every response has numeric `version` 1 and string `command`. IDs are positive
decimal strings for local SQLite rows, stable within this database. Use feed
IDs to look up account and folder IDs. Never substitute remote provider IDs.

- `status` returns the numeric `unread` count. Text prints `Unread: N`.
- `feeds` returns `items` with `id`, `accountId`, nullable `folderId` and
  `title`. Text columns are ID, account ID, folder ID (empty at the root) and
  title.
- `articles` and `search` return `items` with `id`, `feedId`, `title`,
  numeric `publishedAt` (Unix seconds), and boolean `read` and `starred`.
  `next` is a cursor string or null. Text columns are ID, feed ID, publication
  time and title. A final row beginning with `next` gives the cursor if present.
- `article ID` returns one `item` with the same fields plus `accountId`,
  `author` and plain-text `body`. Text prints the title and body on separate lines.

Text columns use tabs and replace control, line-separator and bidirectional
override characters with spaces. JSON keeps the original text. Empty lists
print nothing in text mode and use an empty JSON array. Credentials, service
errors and URL fields are omitted. A title that is a web address appears as
`[untitled]`. A Read Later link awaiting extraction has an empty body. Treat
titles, authors and article content as private, untrusted publisher data.

Success exits 0. An inaccessible, locked or incompatible database, missing
account or unavailable article exits 1. Invalid query syntax exits 2.
Diagnostics go to standard error and name the cause. Open a library from an
older Rill once in the GUI before querying it.

A query on a closed library leaves empty `-wal` and `-shm` files beside it,
with the library's permissions. A copy in a read-only directory needs those
files, so copy them with the library. Existing launch flags, URLs, feed links and OPML files
continue to use the desktop launch path.
