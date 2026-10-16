# View modes (Unread / All / Starred) and arrow-key navigation — design

Date: 2026-10-15. Extends `2026-09-04-rill-design.md` §11–§14; where they disagree, this document wins.

## Goal

Read the way Reeder for macOS works: one switch at the bottom of the article list decides whether
Rill shows unread articles, everything, or starred articles, and the sidebar and every list follow
it. Moving around is possible with the arrow keys alone, and `?` shows every key binding.

## Behaviour

### The view-mode switch

- A three-segment control at the bottom of the article-list pane, left to right: ★ Starred,
  ● Unread, ≡ All. `Ctrl+1` / `Ctrl+2` / `Ctrl+3` select them in that order (`⌘` on macOS).
- The mode is remembered across launches. It replaces Settings → "Open on"; an existing
  "Open on" value maps to a mode once (Unread → Unread, Starred → Starred, Read Later or All → All).
  The default is Unread. At launch the top row is selected.
- The switch is visible in every layout mode where the list pane is visible.

### Sidebar

- The four smart rows become two: a top row titled per mode — "All Unread", "All Starred",
  "All Articles" — and "Read Later". Accounts, folders and feeds follow as today.

| Mode    | Lists show                     | Sidebar shows                                        | Badges count            |
|---------|--------------------------------|------------------------------------------------------|-------------------------|
| Unread  | unread articles only           | feeds, folders, accounts with at least one unread    | unread                  |
| Starred | starred articles, read or not  | feeds, folders, accounts with at least one starred   | starred (read or not)   |
| All     | everything                     | everything                                           | unread                  |

- The top row and Read Later are always shown. Read Later follows the mode like any feed.
- Rows don't vanish under the cursor: which rows are shown is decided when the mode is set and
  whenever the top row is selected. Until then a feed read (or unstarred) down to zero stays, with
  its badge gone. A sync that gives a hidden feed something to show makes it appear.
- Flipping the switch keeps the selected feed or folder selected if it is shown in the new mode;
  otherwise the top row is selected.

### Lists

- Every scope — the top row, Read Later, a folder, a feed — lists only what the mode allows.
- In Unread mode an article you read stays listed (dimmed) until you leave that view or flip the
  switch; in Starred mode the same holds for an article you unstar. (The Unread list already does
  this today; it now applies to every scope.)
- Search filters within the mode. Mark all read (`A`) marks what is listed: in Starred mode, the
  starred unread articles in view. The "mark all N as read?" confirmation counts the same set.

### Keyboard

- `Left` / `Right` move focus between visible panes (unchanged).
- `Up` / `Down` do exactly what `K` / `J` do in the focused pane: accounts → previous/next account;
  sidebar → previous/next row (in overlay and stack layouts: move the highlight, `Enter` opens);
  article list and article view → open the previous/next article, marking it read.
- Arrows are inert while typing in a field, while a dialog is open, and while a context menu is open
  (the menu keeps its own arrow navigation).
- `Ctrl+1/2/3` set the view mode (see above).

### Shortcuts popup

- `?` opens a "Keyboard shortcuts" popup listing every binding, grouped: Navigation, Articles,
  Reading, General. It closes with `Esc`, `?`, or a click outside, and works anywhere except while
  typing. On macOS, `Ctrl` is shown as `⌘`.
- Settings → Shortcuts shows the same list from the same source.

## Design

### Store (`src/core`)

- `ViewKind` keeps only scopes, with their current numeric values (shared with QML and old
  settings): `ReadLater = 2`, `All = 3`, `Folder = 4`, `Feed = 5`. `0` and `1` (Unread, Starred) are
  retired and rejected by view validation.
- New `enum class ViewFilter { All, Unread, Starred }`; `ViewSelector` gains `filter`.
- `Store::viewWhere` adds the filter clause (`a.is_read = 0` / `a.is_starred = 1`) to the scope
  clause, so `articles`, `search`, `unreadCount`, `unreadAccountIds` and `markAllRead` all agree.
- `UnreadCounts` gains starred counts (read or not) per feed, folder and account, plus a total and
  the Read Later count; `starred`/`starredPerAccount` change to that meaning. Unread counts are
  unchanged.

### Controller and settings (`src/app`)

- `Settings`: `viewMode` (`ui/viewMode`, 0 All, 1 Unread, 2 Starred, default Unread), migrated once
  from `ui/startView`; `startView` and its Settings row are removed.
- `AppController`: `Q_PROPERTY int viewMode` (read/write, persisted), applied to `m_view.filter` and
  to the sidebar model. `selectView(scope, id)` keeps its signature. `unreadCountInView` and
  `markAllRead` use the current filter.
- Server sync of mark all read: Unread and All modes map to server scopes as today (`all`, `feed:`,
  `folder:`); Starred mode queues one `read` per listed starred article, because the Google Reader
  API has no "starred in this feed" stream to mark.

### Models

- `SidebarModel::setMode(filter)`: retitles the top row; counts badges per mode; omits rows with
  nothing to show unless pinned. The pinned set — rows shown when the mode was set or the top row
  was last selected — is recomputed on those two events only. A folder is shown while one of its
  feeds is, collapsed or not; an account header if anything beneath it is shown.
- `ArticleListModel`: generalises today's Unread stickiness to the filter — rows that stop matching
  (read in Unread mode, unstarred in Starred mode) stay until the view or filter changes.

### QML

- New `ViewSwitch.qml` (three segments on the existing `ToolButton`, keyboard-focusable), anchored
  to the bottom of `ArticleList.qml`.
- `Main.qml`: `Ctrl+1/2/3`; `Up`/`Down` routed like `K`/`J`; `?` opens `ShortcutsDialog.qml`, which
  joins the Escape chain and the modal set.
- New `KeyMap.qml` singleton: the grouped bindings, with a label helper that shows `⌘` on macOS.
  `ShortcutsDialog.qml` and `SettingsPage.qml` render it.
- `Sidebar.qml`: exposes `menuOpen` for the arrow guard; the top row's title follows the mode.

## Edge cases

- Account filter (Accounts pane) narrows the scope as today; the mode applies on top.
- Collapsed folders follow their feeds: a folder stays while one of its feeds is shown, so it
  doesn't vanish under the cursor either.
- A view kind of `0` or `1` from an old setting or caller is mapped by the migration or rejected.
- Selecting a feed hidden by a mode change cannot happen from the UI; programmatic selection of a
  hidden row selects the top row.

## Testing

- `tst_store`: every scope × filter for `articles`, `search`, `unreadCount`, `markAllRead`;
  starred counts.
- `tst_models`: sidebar rows and badges per mode; pinning (read to zero stays, appears on new
  unread, recomputed on mode change and top-row select); collapsed folders; list stickiness for
  both filters.
- `tst_settings` / `tst_appcontroller`: `viewMode` persistence and migration from `startView`;
  mark all read per mode, including server queueing.
- QML (real key events): switch clicks and `Ctrl+1/2/3`; `Up`/`Down` equal `K`/`J` in each pane;
  arrows inert while typing, in a dialog and with a context menu open; `?` opens and closes the
  popup; Settings and the popup show the same bindings.

## Out of scope

- Server-side "mark starred as read" streams; filtering the Accounts pane itself by mode.
