# View modes and arrow-key navigation Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A Reeder-style Starred / Unread / All switch that filters the sidebar and every list, `Up`/`Down` that act like `K`/`J`, and a `?` shortcuts popup.

**Architecture:** The filter becomes a property of `ViewSelector` (`ViewFilter`), applied in `Store::viewWhere` so every query agrees. `AppController` owns the persisted mode and hands it to `SidebarModel` (visibility, badges, top-row title) and, through the selector, to `ArticleListModel` (rows, stickiness). QML adds a switch under the list, the shortcuts popup, and one `KeyMap` singleton both the popup and Settings render.

**Tech Stack:** Qt 6.11 (C++20, Qt Quick, QtTest, Qt Quick Test), SQLite via QtSql, CMake/Ninja.

**Spec:** `docs/superpowers/specs/2026-10-15-view-modes-design.md`

## Global Constraints

- `ViewKind` numeric values stay: `ReadLater = 2`, `All = 3`, `Folder = 4`, `Feed = 5`; `0` and `1` are rejected.
- `ui/viewMode`: `0` All, `1` Unread, `2` Starred; default Unread; migrated once from `ui/startView` (0 → 1, 1 → 2, 2/3 → 0).
- Switch order left to right: ★ Starred, ● Unread, ≡ All; `Ctrl+1/2/3` in that order (`⌘` shown on macOS).
- Top row titles: "All Unread", "All Starred", "All Articles".
- Starred badges count starred articles, read or not; Unread and All badges count unread.
- Arrows are inert while typing, with a dialog open, or with the sidebar context menu open.
- Build/test: `make test` (Debug build in `build-tests/`, then `ctest`).

## Review Focus

1. Flipping the mode while a feed that the new mode hides is selected: the top row must become selected and the list must follow it (Task 5 test `viewModeFallsBackToTopRow`).
2. Reading the last unread article of the selected feed in Unread mode: the feed row stays (badge gone) until the top row is selected or the mode changes (Task 3 test `pinnedRowsStay`).
3. Mark all read in Starred mode on a FreshRSS feed: only starred articles turn read, and the server gets per-article reads, never `feed:` (Task 5 test `markAllReadStarredModeQueuesPerArticle`).
4. Search in Unread mode: reading a hit keeps it listed (Task 4 test `searchStickyInUnreadMode`).
5. An old `ui/startView = 2` (Read Later) settings file: opens in All mode and never shows the removed setting again (Task 2 test `migratesStartView`).

---

### Task 1: Store filter and starred counts

**Files:**
- Modify: `src/core/Types.h` (ViewKind, ViewFilter, ViewSelector)
- Modify: `src/core/store/Store.h` (`UnreadCounts`), `src/core/store/Store.cpp` (`viewWhere`, `unreadCounts`)
- Test: `tests/core/tst_store.cpp`

**Interfaces:**
- Produces: `enum class ViewKind { ReadLater = 2, All = 3, Folder = 4, Feed = 5 };`
  `enum class ViewFilter { All = 0, Unread = 1, Starred = 2 };`
  `struct ViewSelector { ViewKind kind = ViewKind::All; qint64 id = 0; qint64 accountId = 0; ViewFilter filter = ViewFilter::All; };`
  `UnreadCounts` adds `QHash<qint64,int> starredPerFeed, starredPerFolder; int readLaterStarred;` and `starred`/`starredPerAccount` now count read-or-not.

- [ ] **Step 1: Failing tests** — `viewFilters` (scope × filter for `articles`, `search`, `unreadCount`, `markAllRead`) and `starredCounts`:

```cpp
void viewFilters() {
    // feed A: a1 unread, a2 read+starred, a3 unread+starred
    ViewSelector unread{ViewKind::Feed, feedA}; unread.filter = ViewFilter::Unread;
    QCOMPARE(s.articles(unread).size(), 2);
    ViewSelector starred{ViewKind::Feed, feedA}; starred.filter = ViewFilter::Starred;
    QCOMPARE(s.articles(starred).size(), 2);
    QCOMPARE(s.unreadCount(starred), 1);
    QCOMPARE(s.markAllRead(starred, now).changed, 1);   // only a3
    QVERIFY(!s.article(a1)->isRead);
}
void starredCounts() {
    const auto c = s.unreadCounts();
    QCOMPARE(c.starredPerFeed.value(feedA), 2);   // read or not
    QCOMPARE(c.starred, 2);
}
```

- [ ] **Step 2:** `cmake --build build-tests && ctest --test-dir build-tests -R tst_store` → FAIL (no `ViewFilter`).
- [ ] **Step 3:** Implement: `viewWhere` drops the Unread/Starred cases and appends `AND a.is_read = 0` / `AND a.is_starred = 1` by `view.filter`; `unreadCounts` runs `SELECT feed_id, COUNT(*) FROM articles WHERE is_starred = 1 GROUP BY feed_id` and fills per-feed/folder/account/total/read-later starred. Replace `ViewKind::Unread`/`Starred` in existing tests with `{ViewKind::All}` + filter.
- [ ] **Step 4:** Run `tst_store` → PASS.
- [ ] **Step 5:** Commit `feat(store): view filter and starred counts`.

### Task 2: `viewMode` setting with migration

**Files:** Modify `src/app/Settings.h`, `src/app/Settings.cpp`; Test `tests/app/tst_settings.cpp`.

**Interfaces:** Produces `Q_PROPERTY(int viewMode READ viewMode WRITE setViewMode NOTIFY changed)`; `IntKey ViewMode{"ui/viewMode", 1, 0, 2}`. Removes `startView`.

- [ ] **Step 1: Failing test**

```cpp
void migratesStartView_data() { QTest::addColumn<int>("start"); QTest::addColumn<int>("mode");
    QTest::newRow("unread") << 0 << 1; QTest::newRow("starred") << 1 << 2;
    QTest::newRow("readlater") << 2 << 0; QTest::newRow("all") << 3 << 0; }
void migratesStartView() {
    QFETCH(int, start); QFETCH(int, mode);
    { QSettings raw(path, QSettings::IniFormat); raw.setValue("ui/startView", start); }
    Settings s(path);
    QCOMPARE(s.viewMode(), mode);
    QVERIFY(!QSettings(path, QSettings::IniFormat).contains("ui/startView"));
}
```

- [ ] **Step 2:** Run `tst_settings` → FAIL.
- [ ] **Step 3:** In the constructor: if `ui/startView` exists and `ui/viewMode` doesn't, write the mapped mode; remove `ui/startView`. Default `viewMode()` is 1.
- [ ] **Step 4:** Run → PASS. **Step 5:** Commit `feat(settings): viewMode replaces startView`.

### Task 3: Sidebar modes

**Files:** Modify `src/core/models/SidebarModel.{h,cpp}`; Test `tests/core/tst_models.cpp`.

**Interfaces:**
- Consumes: `ViewFilter`, `UnreadCounts` from Task 1.
- Produces: `void setMode(ViewFilter mode)` (always re-pins and rebuilds); `ViewFilter mode() const`; `bool shows(ViewKind kind, qint64 id) const` (mode visibility, ignores collapse and account filter).

Rules: rows are the top row (`ViewKind::All`, title by mode), Read Later, then accounts. In Unread/Starred modes a feed is shown iff it is pinned; pinned = feeds with something to show when `setMode` ran, plus every feed that has had something to show since (`refreshCounts`/`rebuild` add, never remove). A folder is shown iff one of its feeds is pinned; an account header iff a folder or feed beneath it is shown. Badges: Starred mode uses starred counts, else unread.

- [ ] **Step 1: Failing tests** `topRowFollowsMode`, `unreadModeHidesEmptyFeeds`, `pinnedRowsStay`, `starredModeBadges`, `collapsedFolderInUnreadMode`:

```cpp
void pinnedRowsStay() {
    m.setMode(ViewFilter::Unread);
    const int row = m.rowForView(int(ViewKind::Feed), f.feedA);
    QVERIFY(row >= 0);
    for (const auto& a : s.articles({ViewKind::Feed, f.feedA})) s.setRead(a.id, true);
    QCOMPARE(m.rowForView(int(ViewKind::Feed), f.feedA), row);       // still there, badge 0
    QCOMPARE(role(m, row, "unreadCount").toInt(), 0);
    m.setMode(ViewFilter::Unread);                                    // top row select re-pins
    QCOMPARE(m.rowForView(int(ViewKind::Feed), f.feedA), -1);
}
```

- [ ] **Step 2:** Run `tst_models` → FAIL. **Step 3:** Implement. Update existing sidebar tests for the two smart rows. **Step 4:** PASS. **Step 5:** Commit `feat(sidebar): per-mode rows, badges and pinning`.

### Task 4: List stickiness for both filters

**Files:** Modify `src/core/models/ArticleListModel.{h,cpp}`; Test `tests/core/tst_models.cpp`.

**Interfaces:** `setView(int viewKind, qint64 id, qint64 accountId)` keeps the current filter; `setView(const ViewSelector&)` takes it from the selector. A row is sticky while `view.filter != All`; a row "matches" when `!isRead` (Unread) or `isStarred` (Starred).

- [ ] **Step 1: Failing tests** `starredStickiness` (unstar a row in a Starred view: it stays; `setView` drops it) and `searchStickyInUnreadMode`.
- [ ] **Step 2:** FAIL. **Step 3:** Replace the `ViewKind::Unread` checks with `m_view.filter != ViewFilter::All` and a `matches()` helper; search uses the same scope with `filter = All`, then drops non-matching, non-sticky rows. **Step 4:** PASS. **Step 5:** Commit `feat(list): sticky rows for Unread and Starred modes`.

### Task 5: Controller `viewMode`

**Files:** Modify `src/app/AppController.{h,cpp}`; Test `tests/app/tst_appcontroller.cpp`.

**Interfaces:** Produces `Q_PROPERTY(int viewMode READ viewMode WRITE setViewMode NOTIFY viewModeChanged)`. `selectView(kind, id)`: kinds 2–5 only; a Feed/Folder the sidebar does not show selects the top row; selecting the top row re-pins the sidebar. `setViewMode(m)`: persists, `m_sidebar.setMode`, keeps the current Feed/Folder if shown, else the top row.

- [ ] **Step 1: Failing tests** `viewModePersistsAndFilters`, `viewModeFallsBackToTopRow`, `markAllReadStarredModeQueuesPerArticle`, `rejectsRetiredKinds` (`selectView(0,0)`/`(1,0)` no-ops).
- [ ] **Step 2:** FAIL. **Step 3:** Implement; scope for server mark-all-read is empty in Starred mode. **Step 4:** PASS. **Step 5:** Commit `feat(app): view mode`.

### Task 6: QML switch and startup

**Files:** Create `src/app/qml/ViewSwitch.qml`; modify `ArticleList.qml`, `Main.qml`, `SettingsPage.qml`, `src/app/qml/CMakeLists.txt`, `tests/qml/main.cpp` (start the harness in All mode), QML tests that used kinds 0/1.

- [ ] **Step 1: Failing QML tests** in `tst_main.qml`: clicking each segment sets `App.viewMode`; `Ctrl+1/2/3` set 2/1/0; the list count follows (seed: 4 unread, 0 starred, 5 all).
- [ ] **Step 2:** FAIL. **Step 3:** `ViewSwitch` = `Row` of three `ToolButton`s (`Icons.star`, `Icons.circle`, `Icons.list`) bound to `App.viewMode`, anchored to the list's bottom above a 1 px border. Remove "Open on". `Component.onCompleted` selects `(3, 0)`. **Step 4:** PASS. **Step 5:** Commit `feat(ui): view-mode switch`.

### Task 7: Arrows, KeyMap and the shortcuts popup

**Files:** Create `src/app/qml/KeyMap.qml` (singleton), `src/app/qml/ShortcutsDialog.qml`; modify `Main.qml`, `Sidebar.qml` (`readonly property bool menuOpen: menu.opened`), `SettingsPage.qml`, `CMakeLists.txt`; Test `tests/qml/tst_main.qml`.

- [ ] **Step 1: Failing QML tests**: `Down`/`Up` equal `J`/`K` in panes 1, 2 and 3; arrows inert while the search field has focus, with a dialog open, and with the sidebar menu open; `?` opens the popup, `?` and `Esc` close it; popup rows equal Settings rows (`KeyMap.groups`).
- [ ] **Step 2:** FAIL. **Step 3:** `Shortcut { sequences: ["Down"]; enabled: win.arrowsEnabled; onActivated: win.step(1) }` where `step()` is the J/K body; `?` toggles `shortcutsDlg`. **Step 4:** PASS. **Step 5:** Commit `feat(ui): arrow keys like J/K and a shortcuts popup`.

### Task 8: Finish

- [ ] Align the spec's collapsed-folder edge case with Task 3's rule; full `make test`; Release build; commit; push to `origin master`.
