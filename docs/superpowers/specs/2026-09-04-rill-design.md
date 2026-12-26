# Rill — design spec

Date: 2026-09-04
Status: approved for implementation planning

## 1. Overview

Rill is a native Linux RSS reader for Omarchy, modelled on macOS Reeder Classic.
It reproduces Reeder's three-pane layout, keyboard-first workflow and, above all,
its motion: sliding panes, swipeable rows, spring snap-backs, cross-fading article
views. Visually it wears Omarchy's chrome (sharp corners, 1 px borders, flat
surfaces, the current Omarchy palette and monospace font) rather than Reeder's
rounded macOS look.

### Goals

- Feel like Reeder Classic in layout, keyboard map and animation.
- Look like a first-party Omarchy app and follow theme changes live.
- Support three sources: local feed fetching, OPML import/export, and FreshRSS
  sync through its Google Reader compatible API.
- Ship the full v1 feature set: Reader View, starred + read-later, mark as read
  on scroll, full-text search, Bionic Reading.
- Be a daily driver: fast start, offline-safe, never lose a state change.

### Non-goals (v1)

- Any sync service other than FreshRSS (no Feedbin, Feedly, Inoreader, ...).
- Per-article tagging, sharing to third-party services, widgets, notifications.
- Thumbnails in the article list, inline video controls, podcast playback.
- Windows/macOS builds. Linux/Wayland on Omarchy is the target; other Linux
  desktops get a built-in fallback palette.

## 2. Target environment

- Arch Linux, Omarchy 4.x, Hyprland, Wayland. Verified on this machine:
  Qt 6.11.2 (base, declarative, webengine, svg), CMake, Ninja, GCC 15, Clang.
- Omarchy exposes the active theme at
  `~/.local/state/omarchy/current/theme/colors.toml` and its name at
  `~/.local/state/omarchy/current/theme.name`. Omarchy's own tools resolve the
  UI font with `fc-match monospace`.
- Omarchy sets `QT_QPA_PLATFORMTHEME=gtk3`. Rill uses its own QML styling
  (Qt Quick Controls "Basic" style with custom delegates) and ignores the
  platform style so the look is deterministic.

## 3. Architecture

One CMake project, two layers:

```
rill/
├── CMakeLists.txt
├── PKGBUILD
├── src/
│   ├── core/            # librillcore (static): no QML, no widgets
│   │   ├── store/       # SQLite schema, migrations, queries, FTS
│   │   ├── parse/       # FeedParser (RSS 2.0 / Atom / JSON Feed), Opml
│   │   ├── sources/     # Source interface, LocalSource, FreshRssSource
│   │   ├── sync/        # SyncEngine, ActionQueue, RefreshScheduler
│   │   ├── theme/       # ThemeProvider (Omarchy colors.toml watcher)
│   │   ├── models/      # QAbstractListModel adapters exposed to QML
│   │   └── Settings.*
│   └── app/
│       ├── main.cpp     # single-instance guard, CLI (--add URL, --import file)
│       ├── reader/      # ReaderPage (QWebEnginePage), script + CSS generation
│       └── qml/         # Rill QML module: Main.qml, panes, delegates, Theme
├── third_party/readability/Readability.js   # Mozilla, Apache-2.0, vendored
├── tests/
│   ├── core/            # Qt Test: parsers, opml, store, sync, freshrss client
│   ├── fixtures/        # feed samples, opml samples, greader json samples
│   └── qml/             # Qt Quick Test: Theme singleton, ArticleRow behaviour
├── data/                # rill.desktop, icons, rill.metainfo.xml
└── docs/superpowers/specs/
```

Rules:

- `core` depends only on QtCore, QtNetwork, QtSql. It is unit-tested headlessly.
- `app` binds QML to core models and invokes core actions. No business logic in
  QML beyond view state.
- Every user state change (read, starred, read-later add) is written to SQLite
  first, then enqueued for the source. UI reacts to the store, never waits on
  the network.

## 4. Data model (SQLite)

```sql
CREATE TABLE accounts (
  id INTEGER PRIMARY KEY,
  kind TEXT NOT NULL,            -- 'local' | 'freshrss' | 'readlater'
  name TEXT NOT NULL,
  endpoint TEXT,                 -- FreshRSS base URL
  username TEXT,
  auth_token TEXT,               -- GReader Auth token; stored 0600, see §16
  mark_read_on_scroll INTEGER NOT NULL DEFAULT 0,
  last_sync_at INTEGER,          -- unix seconds
  last_error TEXT
);

CREATE TABLE folders (
  id INTEGER PRIMARY KEY,
  account_id INTEGER NOT NULL REFERENCES accounts(id) ON DELETE CASCADE,
  remote_id TEXT,                -- GReader label id, NULL for local
  title TEXT NOT NULL,
  sort_order INTEGER NOT NULL DEFAULT 0,
  UNIQUE(account_id, remote_id)
);

CREATE TABLE feeds (
  id INTEGER PRIMARY KEY,
  account_id INTEGER NOT NULL REFERENCES accounts(id) ON DELETE CASCADE,
  folder_id INTEGER REFERENCES folders(id) ON DELETE SET NULL,
  remote_id TEXT,                -- GReader "feed/<url>", NULL for local
  url TEXT NOT NULL,             -- feed URL
  site_url TEXT,
  title TEXT NOT NULL,
  icon_path TEXT,                -- cached favicon file
  etag TEXT, last_modified TEXT, -- local conditional GET
  always_reader_view INTEGER NOT NULL DEFAULT 0,
  fail_count INTEGER NOT NULL DEFAULT 0,
  last_error TEXT,
  next_refresh_at INTEGER,
  sort_order INTEGER NOT NULL DEFAULT 0,
  UNIQUE(account_id, url)
);

CREATE TABLE articles (
  id INTEGER PRIMARY KEY,
  feed_id INTEGER NOT NULL REFERENCES feeds(id) ON DELETE CASCADE,
  remote_id TEXT,                -- GReader item id (long form) or GUID
  guid TEXT NOT NULL,            -- dedupe key: guid, else link, else hash(title+published)
  url TEXT,
  title TEXT NOT NULL,
  author TEXT,
  published_at INTEGER NOT NULL,
  summary TEXT,                  -- plain text, first ~300 chars, for list rows
  content_html TEXT,             -- as delivered by the feed
  body_text TEXT,                -- HTML-stripped content, indexed by FTS
  reader_html TEXT,              -- Readability output, cached lazily
  is_read INTEGER NOT NULL DEFAULT 0,
  is_starred INTEGER NOT NULL DEFAULT 0,
  fetched_at INTEGER NOT NULL,
  UNIQUE(feed_id, guid)
);
CREATE INDEX articles_feed_pub ON articles(feed_id, published_at DESC);
CREATE INDEX articles_unread ON articles(is_read, published_at DESC);
CREATE INDEX articles_starred ON articles(is_starred, published_at DESC);

CREATE VIRTUAL TABLE articles_fts USING fts5(
  title, author, body_text, content='articles', content_rowid='id',
  tokenize='unicode61'
);                               -- external-content table kept in sync by
                                 -- AFTER INSERT/UPDATE/DELETE triggers on articles

CREATE TABLE pending_actions (
  id INTEGER PRIMARY KEY,
  account_id INTEGER NOT NULL REFERENCES accounts(id) ON DELETE CASCADE,
  article_id INTEGER REFERENCES articles(id) ON DELETE CASCADE,
  action TEXT NOT NULL,          -- 'read' | 'unread' | 'star' | 'unstar' | 'mark_all_read'
  scope TEXT,                    -- for mark_all_read: 'feed:<id>' | 'folder:<id>' | 'all', plus cutoff ts
  created_at INTEGER NOT NULL,
  attempts INTEGER NOT NULL DEFAULT 0
);

CREATE TABLE schema_version (version INTEGER NOT NULL);
```

- Read-later is an account of kind `readlater` containing exactly one feed
  ("Read Later"). Saved URLs become articles with `reader_html` filled by
  Readability. This keeps every view and action uniform.
- The database lives at `~/.local/share/rill/rill.db` (XDG data dir).
- Migrations are numbered SQL scripts applied in order at startup.

## 5. Source interface

```cpp
class Source : public QObject {
public:
  virtual void fetchSubscriptions(Callback<SubscriptionSnapshot>) = 0;   // folders + feeds
  virtual void fetchItems(const SyncCursor&, Callback<ItemBatch>) = 0;   // new/changed items since cursor
  virtual void fetchStateIds(Callback<StateSnapshot>) = 0;               // unread ids, starred ids (FreshRSS only; Local returns empty)
  virtual void pushAction(const PendingAction&, Callback<void>) = 0;
  virtual bool supportsMarkAllRead() const = 0;
};
```

`LocalSource` treats its feed list as the subscription snapshot and fetches
each feed URL. `FreshRssSource` maps the calls to GReader endpoints. The
`SyncEngine` drives both identically.

## 6. LocalSource

- One `QNetworkAccessManager`, at most 6 concurrent feed requests, 20 s timeout,
  redirects followed, User-Agent `Rill/<version> (+https://…)`.
- Sends `If-None-Match` / `If-Modified-Since` from the feed row; on 304 marks the
  feed refreshed without parsing.
- `FeedParser` detects format by root element (`rss`, `feed`, `rdf:RDF`) or by
  JSON (`version` starting with `https://jsonfeed.org/`). Extracts: title, link,
  guid/id, author, published/updated, summary, content (prefers
  `content:encoded` / Atom `content` over `description`/`summary`). Dates parsed
  RFC 822, RFC 3339, and lenient fallbacks; missing dates use fetch time.
- Dedupe key order: guid → link → sha1(title + published).
- Favicon: fetched from `<site_url>/favicon.ico` or `<link rel=icon>` of the
  site page, cached under `~/.cache/rill/icons/`, refreshed weekly.
- Failure policy: on error `fail_count++`, `next_refresh_at = now + min(24h, interval * 2^fail_count)`, `last_error` shown in sidebar. Success (including 304) resets both and sets `next_refresh_at = now`, so the feed is due again at the next scheduler tick; `next_refresh_at` only ever pushes a feed into the future after failures.

## 7. FreshRssSource (Google Reader API)

Base: `<endpoint>/api/greader.php`.

| Purpose | Request |
|---|---|
| Login | `POST /accounts/ClientLogin` with `Email`, `Passwd` → `Auth=<token>`; stored in `accounts.auth_token`. Password is never stored. |
| Auth header | `Authorization: GoogleLogin auth=<token>` on every call |
| Write token | `GET /reader/api/0/token` → `T` param for edit calls; refreshed on 401 |
| Subscriptions | `GET /reader/api/0/subscription/list?output=json` (feeds + categories → folders) |
| Unread ids | `GET /reader/api/0/stream/items/ids?s=user/-/state/com.google/reading-list&xt=user/-/state/com.google/read&n=10000` |
| Starred ids | `GET /reader/api/0/stream/items/ids?s=user/-/state/com.google/starred&n=10000` |
| Item contents | `POST /reader/api/0/stream/items/contents?output=json` with repeated `i=<id>` (batches of 100) |
| Incremental items | `GET /reader/api/0/stream/contents/user/-/state/com.google/reading-list?ot=<last_sync>&n=500&c=<continuation>&output=json` |
| Read / star | `POST /reader/api/0/edit-tag` with `i=<id>` and `a=` or `r=` `user/-/state/com.google/read` / `.../starred` |
| Mark all read | `POST /reader/api/0/mark-all-as-read` with `s=<stream>&ts=<cutoff microseconds>` |

Sync algorithm:

1. First sync: subscriptions → unread ids → starred ids → contents for the union
   of (unread ∪ starred ∪ last 30 days by `stream/contents`). Items outside
   those sets are not pulled (mirrors Reeder).
2. Incremental sync: subscriptions (cheap), then `stream/contents` with
   `ot=last_sync_at - 5 min`, then unread ids and starred ids to reconcile
   local flags to the server (server wins after our queue has drained).
3. Queue drain happens before step 2 so local actions reach the server before
   reconciliation. Drain retries with backoff; 401 triggers a token refresh, then
   a re-login prompt if it fails again.
4. Retention: articles that are read, unstarred and older than 30 days are
   pruned nightly (setting), except in the read-later account.

**Implementation notes (2026-09-05):** First sync fetches subscriptions and pulls article contents for the union of unread articles, starred articles, and those from the last 30 days. Incremental syncs use a window of `last_sync_at − 5 min` and allow up to 10 pages of 500 items each to avoid unbounded accumulation. The mark-all-read operation maps a `folder:<id>` scope to the folder's `user/-/label/<name>` stream, a `feed:<id>` scope to the feed's `feed/<url>` stream, and `all` to the reading-list stream; unknown scopes fail without calling the server. Remote state (unread and starred id lists) is applied after every item fetch, so the server wins once the queue has drained. Actions that fail 10 or more times are dropped with a warning to prevent queue blockage. A drain terminates at the first `auth:` error, and the engine finishes the account with that error, raises the "Sign in again" banner, and skips further fetching for that account until re-login succeeds.

**Implementation notes (2026-10-15):** Failures carry a prefix the sync layer keys on: `auth:` (401/403), `network:` (no response, timeout, 5xx, 429, a redirect that was not followed) or `http <code>:` / `bad response:` (permanent). A drain stops at the first `auth:` or `network:` error without counting an attempt, so an offline queue keeps growing instead of hitting the poison cap; only permanent failures count toward the 10 attempts, and dropped actions raise a toast. Redirects are followed only within the endpoint's origin, plus an http → https upgrade on the same host, so neither the token nor the password reaches another host. Every request has a 60 s hard deadline and a 50 MB body cap on top of the 20 s inactivity timeout. Unread and starred id lists are paged with `c` and applied only when every page arrived; a partial list never becomes the remote state. Edit-tag and mark-all-as-read succeed only on an `OK` body. A server-side mark-all-read cuts at the account's last sync (`ts`), so items the server crawled since were never shown and stay unread. Feeds are matched by remote id before URL, so a server-side URL change keeps the feed's articles.

## 8. SyncEngine and ActionQueue

- One engine, one timer. Default interval 15 min (setting: 5/15/30/60/manual).
  Manual refresh via pull-to-refresh, `Ctrl+R`, or the sidebar button.
- Runs accounts sequentially, feeds within a local account concurrently.
- Actions are queued only for accounts that sync remotely (FreshRSS); local
  and read-later accounts write to the store and nothing else.
- Retention runs from the engine: when a refresh run ends, at most once per
  24 h, articles older than the retention setting (default 30 days, 0
  disables) are pruned per §7.4.
- `ActionQueue` drains per account, oldest first; coalesces opposite actions on
  the same article (read then unread → nothing). Failed actions stay in the
  queue; the UI shows a subtle "N changes pending" indicator in the sidebar
  footer when the queue is non-empty for more than one sync cycle.
- Emits `progress(account, done, total)`, `finished(account, error)`. The UI
  drives the refresh indicator from these.

## 9. OPML

- Import: parses `<outline>` recursively; outlines with `xmlUrl` become feeds,
  outlines without become folders (one level; deeper nesting flattens into the
  top-level folder with a "Parent / Child" title). Duplicated URLs are skipped
  with a count in the summary dialog. Imports into the local account only;
  FreshRSS subscriptions are managed on the server.
- Export: writes the local account (and, if selected, FreshRSS) as OPML 2.0
  with `text`, `title`, `type="rss"`, `xmlUrl`, `htmlUrl`.
- Entry points: File menu, `rill --import file.opml`, drag-and-drop onto the
  sidebar.

## 10. Article rendering, Reader View, Bionic Reading

- One `QWebEngineView` in the article pane, off-the-record profile, JavaScript
  enabled, no plugins, no local storage, `setHtml` with the article's base URL.
- `ReaderPage` injects at `DocumentCreation`:
  1. A style sheet generated from theme tokens (§15): background, text colours,
     link = accent, code blocks = `dark_background`, blockquote border = `muted`,
     body font = reading font (default `fc-match sans-serif`, user-selectable
     sans/serif/mono/custom), base size 17 px, line-height 1.6, max measure
     680 px, images `max-width: 100%`, sharp corners everywhere.
  2. `Readability.js` and a small controller script exposing
     `rill.toggleReader()`, `rill.setBionic(bool)`, `rill.scrollBy(page)`.
- Reader View: when toggled (or forced by `always_reader_view`), the app fetches
  the article URL, runs Readability on the fetched document in a hidden
  `QWebEnginePage`, caches the result in `reader_html`, and cross-fades the
  visible view to it. If Readability fails, a toast says so and the original
  stays. Read-later entries always use the cached `reader_html`.
- Bionic Reading: DOM walk over text nodes in the article body; for each word
  of length ≥ 3, wrap the first `ceil(len * 0.4)` letters in `<b class="rb">`.
  Toggle is global, persisted.
- Links: navigation requests other than the initial `setHtml` are cancelled and
  opened with `QDesktopServices::openUrl`. Middle click copies the link.
- Scrolling: `space` scrolls one page; at the bottom, `space` advances to the
  next unread article (Reeder behaviour).

**Implementation notes (2026-10-15):** The article document carries a `script-src 'none'` CSP, so feed
HTML's scripts and `on*` handlers never run while JavaScript stays on for embedded players; page
scrolling runs as one-off ApplicationWorld scripts rather than an injected controller script; the
base URL (and `<base>`) is set only for http(s) articles, and file URLs are blocked. Reader View
parses the fetched page with `DOMParser` in the isolated world, so the page's own scripts, frames and
subresources never run or load; only http(s) HTML up to 5 MB is accepted, two extractions run at once.
Bionic Reading is a tag-aware C++ pass that skips `svg`, `math`, `script`, `style`, `textarea`,
`title`, `code` and `pre`. Clicked links open only for http(s) and mailto.

## 11. Search

- `/` or `Ctrl+F` opens local search above the article list. `Escape` clears
  the query and returns focus to the list. Search covers the title, author
  and body. Rill highlights the matching words in the title.
- The selected view determines which words are present and how often they
  occur. This includes the account, feed or folder and the Unread or Starred
  filter. A spelling in an unrelated feed cannot suppress a correction.
- Expanded search includes regular English plurals and treats the final
  nonnumeric word as a prefix. A matching prefix takes precedence over
  spelling suggestions. For example, typing `agenti` finds `agentic` without
  adding `agent` as a correction. For missing words of at least five letters,
  Rill also tries a single insertion, deletion or substitution.
- `Ctrl+E` or the **Exact** button toggles whole-word matching while typing.
  Exact mode disables prefixes, plurals and spelling corrections. Both modes
  use SQLite's case and accent rules. Whitespace separates required terms.
  Punctuation keeps words together in order, so `gpt-4` excludes `4 before gpt`.
  Numbers never receive a prefix, inflection or spelling correction.
- Paging and mark-read actions use the displayed query until a successful
  refresh. A failed refresh retains the last results. Confirming a read
  action uses the articles selected when the confirmation opened.

See [search verification](../../search-verification.md) for expansion limits
and timings.

## 12. Smart views and read-later

- Sidebar top section: **Unread**, **Starred**, **Read Later**, **All**.
  Then one section per account with folders and feeds. Each row shows an unread
  count badge (hidden when 0).
- Read-later add: `Ctrl+L` opens a URL field; `rill --add <url>` and the
  `.desktop` `%u` handler route into the running instance over a `QLocalServer`
  socket (`$XDG_RUNTIME_DIR/rill.sock`). The URL is fetched, run through
  Readability, and stored as an unread article in the Read Later feed.

## 13. UI layout and behaviour

Four panes, left to right, with resizable splitters (widths persisted):

| Pane | Default | Range |
|---|---|---|
| Accounts | 180 px | 140–260 px, hidden by default, toggled with `U` |
| Sidebar (subscriptions) | 240 px | 180–360 px, collapsible |
| Article list | 320 px | 260–480 px |
| Article view | remainder | ≥ 400 px |

The Accounts pane lists every account (Local, Read Later, each FreshRSS
account) with its total unread count; selecting one scopes the sidebar to
that account, and a top "All accounts" row restores the merged view. It slides
in and out with the same motion as the sidebar collapse (§14).

Exactly one pane has keyboard focus at a time, shown by a 1 px accent inset
on its top edge. `Left`/`Right` move focus to the neighbouring visible pane;
`Escape` in stack mode pops instead.

Responsive modes (window width):

- ≥ 1100 px: three panes, four when the Accounts pane is shown.
- 700–1099 px: list + article; sidebar becomes an overlay that slides in from
  the left over a 30 % scrim.
- < 700 px: navigation stack (accounts → sidebar → list → article) with push/pop.

Sidebar rows: icon (favicon or Nerd Font glyph), title, unread badge; folders
collapse with a rotating chevron. Error state: a red dot glyph with the error in
the tooltip.

Article list rows: feed icon, feed title + relative time and summary line in
`light_foreground`, article title (two lines max, `bright_foreground`), star
glyph when starred. When read, all text fades to the quietest gray that stays
readable, and the icon and thumbnail dim. Row height fixed at 84 px for smooth virtual scrolling.

Article view: header with title (link), feed, author, date; toolbar with
Reader View, Bionic, star, read, open in browser, copy link, share (menu:
browser, copy); the web view below.

Keyboard map (letters are case-insensitive single keys; the list below is
the binding source of truth and is exposed read-only in Settings › Shortcuts):

| Key | Action |
|---|---|
| `Left` / `Right` | focus the previous / next visible pane |
| `U` | show / hide the Accounts pane |
| `J` / `K` | next / previous item |
| `N` / `P` | next / previous subscription in the sidebar (folders count as entries) |
| `X` | expand / collapse the selected folder |
| `M` | toggle read |
| `S` | toggle starred |
| `C` | clear: hide read items from the current list until it is reloaded |
| `R` | refresh / sync all accounts |
| `B` | open the item in the browser in the background (window does not take focus) |
| `V` | open the item in the browser (foreground) |
| `Ctrl+N` | add subscription (`Super+N` is also accepted on Hyprland) |
| `Space` / `Shift+Space` | page down, then next unread / page up |
| `A` | mark all read in the current view (confirm if > 50) |
| `T` | toggle Reader View (text view) |
| `Shift+B` | toggle Bionic Reading |
| `L` | add the current item to Read Later |
| `Shift+C` | copy link |
| `/`, `Ctrl+F` | search |
| `Ctrl+E` | toggle exact words while typing a search |
| `Ctrl+L` | add a URL to Read Later |
| `Ctrl+,` | settings |
| `Ctrl+\` | collapse / expand the sidebar |
| `Escape` | close search / pop pane / clear |

Background open (`B`) launches the browser with `xdg-open` and immediately
re-focuses Rill's window through Hyprland (`hyprctl dispatch focuswindow`),
since Wayland offers no portable "open without focus".

Mouse and trackpad: horizontal two-finger swipe on a list row (right = toggle
read, left = toggle star), vertical overscroll at the top triggers pull-to-refresh,
horizontal swipe in the article pane pops the navigation stack when in stack
mode.

## 14. Motion spec

Curves (from Omarchy's Hyprland defaults):

- `easeOutQuint` = cubic-bezier(0.23, 1, 0.32, 1) — movement
- `easeInOutCubic` = cubic-bezier(0.65, 0.05, 0.36, 1) — reflow
- `almostLinear` = cubic-bezier(0.5, 0.5, 0.75, 1) — fades
- Spring: `SpringAnimation { spring: 3.5; damping: 0.35; epsilon: 0.25 }` — snap-backs

| Interaction | Animation |
|---|---|
| Sidebar collapse/expand | width 0↔W over 300 ms easeOutQuint; content opacity 1↔0 over 150 ms almostLinear; neighbouring panes reflow with the same curve |
| Accounts pane show/hide (`U`) | same as sidebar collapse; the focus inset moves to the Accounts pane on show |
| Pane focus change (`Left`/`Right`) | 1 px accent inset fades out on the old pane and in on the new over 120 ms |
| Clear (`C`) | read rows collapse height→0 with opacity over 200 ms easeInOutCubic, staggered 15 ms per row |
| Overlay sidebar (mid width) | x −W→0 over 280 ms easeOutQuint, scrim opacity 0→0.3 over 200 ms |
| Stack push/pop | incoming pane x W→0, outgoing x 0→−W/3 with opacity 1→0.6, 320 ms easeOutQuint; pop mirrors; trackpad drag tracks finger, releases with spring |
| Selecting an article | article view: opacity 0→1 over 180 ms almostLinear, y 8→0 px over 220 ms easeOutQuint; list highlight moves via `Behavior on y` 180 ms easeOutQuint |
| Row swipe | row x follows drag; behind-row icon scales 0.6→1 and opacity 0→1 as drag passes 64 px threshold (with a haptic-like 40 ms scale overshoot to 1.15); release past threshold triggers action; row returns via spring |
| Marking read | text fades to gray, icon and thumbnail dim over 200 ms almostLinear |
| Unread badge count | number rolls: old digit y 0→−h, new y h→0 over 200 ms easeOutQuint; badge hides with scale 1→0 |
| Pull to refresh | list content y follows pull with resistance (Δ/2.2); indicator glyph rotates with progress, spins during sync, list springs back |
| Reader View toggle | cross-fade web view via a snapshot layer: old snapshot opacity 1→0 over 200 ms, new content fades in beneath |
| Folder collapse | chevron rotates 90° over 180 ms; children height animates 220 ms easeInOutCubic with opacity |
| Hover on rows/buttons | background fill alpha 0→0.08 over 120 ms |
| Toast/banner | y −h→0 with opacity over 220 ms easeOutQuint, auto-dismiss 4 s |
| Mark-as-read-on-scroll | each row fades to gray (200 ms) as the row's bottom edge crosses the list's top edge, debounced 500 ms |
| Window resize mode change | panes reflow with 250 ms easeInOutCubic; no jump cuts |

Global rule: no motion exceeds 350 ms; the "Reduce motion" setting sets all
durations to 0 and disables springs.

## 15. Theming

`ThemeProvider` (C++) parses `colors.toml` and exposes a `Theme` QML singleton.
It watches the theme directory and `theme.name` with `QFileSystemWatcher`,
re-reads on change (debounced 50 ms) and emits property changes; every colour
in QML binds to the singleton so the whole app restyles in one frame. Fonts
come from `fc-match monospace` (chrome) and `fc-match sans-serif` (reading,
overridable). Fonts are re-resolved at startup and whenever the theme
changes; a separate `font-set` hook listener is not part of v1.

Token mapping:

| Omarchy token | Rill use |
|---|---|
| `background` | article list, article view, article HTML background |
| `dark_background` | sidebar, code blocks |
| `darker_background` | overlay scrim base, search field |
| `lighter_background` | hover/selected fills (with alpha), splitters |
| `foreground` | primary text, 1 px borders at 25 % alpha |
| `bright_foreground` | unread titles, headings |
| `light_foreground` | summaries, article body secondary |
| `dark_foreground` | metadata, timestamps, placeholders |
| `accent` | selection outline, links, active toggles, refresh indicator |
| `selection` | selected row fill |
| `muted` | disabled controls, blockquote borders, dividers inside articles |
| `red` | errors, delete affordances |
| `yellow` | star glyph |
| `green` | success toast |
| `mode` | selects fallback palette + `prefers-color-scheme` in article CSS |

Surface conventions copied from Omarchy shell: normal fill 4 % foreground,
hover 8 %, selected 18 %, pressed 22 %, borders 1 px, radius 0, no shadows.

Fallback when `colors.toml` is missing: built-in dark and light palettes
(same token names), chosen by `QStyleHints::colorScheme`.

## 16. Settings

Stored in `~/.config/rill/rill.conf` (QSettings, INI, file mode 0600 because
it holds the FreshRSS token). Keys: refresh interval, retention days, reading
font + size, bionic on/off, reduce motion, pane widths, sidebar collapsed,
mark-read-on-scroll per account, default view on start (Unread).

Settings UI is a single QML page with sections: General, Reading, Accounts
(add/remove local or FreshRSS, test connection, mark-read-on-scroll toggle),
Import/Export, Shortcuts (read-only reference).

## 17. Error handling

- Network/parse errors on one feed never abort the run; they are recorded on
  the feed and shown as a red dot in the sidebar with the message in a tooltip
  and in the feed's context menu ("Retry now").
- FreshRSS auth failure: banner "Sign-in expired for <account>" with
  "Sign in again"; sync of that account pauses until resolved, others continue.
- Offline: detected by request errors, not by probing; queue keeps growing;
  a footer indicator shows pending count after one failed cycle.
- Database errors are fatal at startup (dialog with the path) and logged
  otherwise via `qCWarning(rillStore)`; logging categories: `rill.store`,
  `rill.sync`, `rill.freshrss`, `rill.parse`, `rill.theme`, `rill.reader`.
- Readability failure keeps the original article and shows a toast.

## 18. Testing

- **Qt Test (core):**
  - `tst_feedparser`: RSS 2.0, Atom, RDF, JSON Feed fixtures; malformed XML;
    missing dates; content preference order; dedupe keys.
  - `tst_opml`: import nested outlines, duplicates, export round-trip.
  - `tst_store`: migrations from empty, insert/upsert, unread counts per
    folder/feed/smart view, FTS queries, pruning.
  - `tst_actionqueue`: coalescing, retry counts, drain ordering.
  - `tst_freshrss`: `FreshRssSource` against an in-process fake GReader server
    (`QTcpServer` + minimal HTTP) covering login, token refresh on 401,
    subscription mapping, ids/contents paging, edit-tag payloads, mark-all-read.
  - `tst_localsource`: fake HTTP server serving fixtures with ETag/304 and
    error codes; backoff computation.
  - `tst_themeprovider`: parse Osaka Jade and Catppuccin `colors.toml`, missing
    file fallback, watcher change notification.
- **Qt Quick Test (qml):** Theme singleton bindings; `ArticleRow` swipe state
  machine (thresholds, actions emitted, snap-back); keyboard navigation in
  `ArticleList` model wiring.
- **Manual checklist** (in `docs/MOTION-CHECKLIST.md`, kept with the spec): one
  line per row of §14, checked on Osaka Jade and a light theme (flexoki-light),
  at 1920×1080 and in each responsive mode, with Reduce motion on and off.
- CI-style script `scripts/check.sh` runs configure, build, and `ctest`.

## 19. Packaging and repo

- CMake ≥ 3.25, `qt_standard_project_setup()`, `qt_add_qml_module(rill URI Rill)`,
  `qt_add_executable(rill)`. Build type Release with LTO for packaging.
- `data/rill.desktop` (Categories `Network;Feed;`, `MimeType
  text/x-opml+xml;`, `Exec=rill %u`), SVG + PNG icons, AppStream metainfo.
- `PKGBUILD` depends on `qt6-base qt6-declarative qt6-webengine qt6-svg`,
  makedepends `cmake ninja`. Installs to `/usr/bin/rill`.
- Git repository at `~/Work/rill`; conventional commits; this spec is commit 1.

## 20. Resolved decisions

- Stack: C++20 + Qt Quick/QML (approved).
- Renderer: QtWebEngine (approved).
- Look: Omarchy chrome with Reeder motion (approved).
- v1 scope: local feeds, OPML, FreshRSS, Reader View, starred + read-later,
  mark as read on scroll, search, Bionic Reading (approved).
- Name: Rill (approved).
- FreshRSS credentials: token in 0600 config file; a secret-service backend
  is a possible later addition, not v1.
- Fonts: chrome = Omarchy monospace; reading = system sans-serif by default.
