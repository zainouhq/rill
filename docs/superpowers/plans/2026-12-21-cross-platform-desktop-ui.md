# Rill cross-platform desktop UI implementation plan

> **Verification on 2026-12-21** — The remaining unchecked steps need an interactive desktop or a disposable Windows user. RILL-77 tracks these gaps and screen-reader speech. See “Rill desktop verification and native captures” in the project for results and screenshots.

**Goal** — Polish everyday reading on Omarchy first, then deliver the same workflow on macOS and Windows 11 from one source tree.

**Architecture** — Share the C++ models, commands, QML panes and WebEngine article renderer. Resolve colors, fonts, dimensions and selection appearance centrally. Give each desktop a small window header that calls the same actions. Isolate OS services behind existing C++ interfaces.

**Tech stack** — C++20, Qt 6.9+, Qt Quick Controls, Qt WebEngine, CMake 3.25+, Qt Test and Quick Test.

**Spec** — Combine Refined Omarchy navigation with Editorial reading typography. Use Ultra-compact as an optional density setting. Preserve the illustration, source, story and selection across reference captures. These mockups are visual targets produced on Linux with substitute fonts and simulated system controls. Validate actual fonts and window behavior on each operating system.

The design brief below and the seven 1280 × 800 references in the linked It’s a Plan document “Rill cross-platform desktop UI implementation plan” define the targets. The current build at `3a8de41` is the behavioral baseline. See the [original Rill design](../specs/2026-09-04-rill-design.md), [view modes](../specs/2026-10-15-view-modes-design.md) and [browser view](../specs/2026-10-16-browser-view-design.md) for existing behavior.

## Global constraints

- Retain the C++20, Qt 6.9+ and CMake 3.25+ floors. Preserve existing library identities, single-writer rules, account permissions, saved settings and unread state. No library schema change is planned.
- Keep one sidebar, list, reader, account picker, shortcut map and command path. One, two and three panes switch at 700 and 1100 logical pixels. Keep the 480 × 400 minimum, hidden accounts pane, 9–20 px Omarchy scaling and reduced motion. Numbers in the mockups are targets at normal scale. Accessibility and visible controls take precedence.

- On Omarchy, retain live theme colors, monospace UI type, square corners and an accent at the focused row. Use a labeled view switch and visible search, refresh, subscribe and settings controls.
- On macOS, use system UI type, the native window controls, grouped toolbar actions, a solid selected row and a segmented view switch. On Windows 11, use system UI type, title-bar search, labeled commands, a tinted selected row and an accent edge.
- Keep article typography independent of navigation density. Preserve existing reader overrides and give users a way to return to the original reading style. Use an opaque fallback for effects that the desktop cannot supply.
- Keep the work independent of release media (RILL-25), signed DMG distribution (RILL-29) and headless macOS CLI coverage (RILL-62). Windows readiness here means a tested desktop build. Store publication, signing, new sync features and porting Linux-only extensions are outside this initiative.

## Review focus

1. A theme or text change during navigation must leave focus and selection intact. Check this in RILL-67 and RILL-69.
2. A missing icon font must leave named, usable controls. Check the packaged build in RILL-68.
3. A delayed image or a stale WebEngine reply must preserve the correct story, position and highlights. Cover this in RILL-70.
4. A density change in a paged view must never mark articles read. Exercise this with mark-read-on-scroll enabled in RILL-72.
5. Two launch paths for a single Windows database must still yield one writer. Race two real processes in RILL-75.

## Delivery order

Start with RILL-67 and RILL-68. Review the first integrated Omarchy reading workflow after RILL-69 and RILL-70. Follow with first launch and settings, then optional compact density. The macOS header can proceed once the shared panes and reading column work. The Windows core and launch work can proceed independently, then join the shared work for Windows UI integration. RILL-77 collects verification on all three platforms. A missing Windows runner leaves that check open without holding the Omarchy work.

| Backlog item | Depends on | Priority |
| --- | --- | --- |
| RILL-67 · Centralize desktop appearance and capture a repeatable Rill baseline | Independent | high |
| RILL-68 · Replace Nerd Font controls with bundled, accessible SVG icons | RILL-67 | high |
| RILL-69 · Polish the shared sidebar, article list and keyboard focus on Omarchy | RILL-67, RILL-68 | high |
| RILL-70 · Align the reading column and add editorial typography without losing reading position | RILL-67, RILL-68 | high |
| RILL-71 · Make first launch, settings and keyboard help easier to navigate | RILL-69, RILL-70 | high |
| RILL-72 · Offer compact list density and contextual keyboard hints | RILL-69, RILL-71 | medium |
| RILL-73 · Integrate the shared reader with the macOS window and keyboard | RILL-69, RILL-70 | medium |
| RILL-74 · Add a Windows credential store and separate Linux build dependencies | Independent | medium |
| RILL-75 · Run Rill on Windows with one writer per library and working WebEngine | RILL-74 | medium |
| RILL-76 · Adapt search, selection and the command bar for Windows 11 | RILL-69, RILL-70, RILL-75 | medium |
| RILL-77 · Verify the redesigned reader on three native desktops | RILL-71, RILL-72, RILL-73, RILL-76 | medium |

## How to verify each change

Follow the repository's implementation-check instructions before editing behavior and again before handoff. Configure a dedicated build with `cmake -S . -B build/verify -G Ninja -DCMAKE_BUILD_TYPE=Debug -DRILL_BUILD_TESTS=ON`. Rebuild with `cmake --build build/verify` before each test run. For RILL-74 on Windows, build only `--target rillcore tst_minifluxsource tst_minifluxkeyring_windows` until the application port is ready.

Each task gives the regression scenario, key assertions and focused command. Use the existing test fixtures and bind the local test variables to the specified state. Check that the intended test runs and fails on the missing behavior before fixing it. For build blockers, capture the failing configure or compile command first. Require the named tests to run and pass after implementation. Run `scripts/check.sh build/verify` on Linux and macOS before handoff. On Windows run the equivalent native configure, build and `ctest --test-dir build/verify --output-on-failure --no-tests=error`. Record skipped platform tests explicitly.

## Work items

### RILL-67 · Centralize desktop appearance and capture a repeatable Rill baseline

Give all panes the same source of fonts, colors, focus and spacing. Keep Omarchy’s live settings and resolve a system light or dark fallback on other desktops. Capture the current reader with synthetic data before changing its look.

**Files** — `src/core/theme/ThemeProvider.{h,cpp}`, `src/app/qml/Style.qml`, `src/app/qml/DesktopStyle.qml (new)`, `src/app/qml/CMakeLists.txt`, `tests/core/tst_themeprovider.cpp`, `tests/qml/tst_style.qml`, `tests/qml/main.cpp`, `tests/qml/tst_desktop_capture.qml (new)`

**Interface** — Expose Style.desktop using a DesktopStyle QML object with a platform key, uiFamily, readingFamily, selectionFill, selectionRadius, focusWidth and standardRowHeight. Allow the test harness to instantiate each profile separately. Supply platform font defaults through ThemeProvider. Keep Style.rowHeight as the sole list metric.

- [x] Add `test_desktopProfiles` to the named test suite. Set up the scenario in the acceptance check below. Include these assertions.

```qml
compare(Style.modeFor(699), 1)
compare(Style.modeFor(700), 2)
compare(Style.modeFor(1099), 2)
compare(Style.modeFor(1100), 3)
compare(omarchy.selectionRadius, 0)
compare(mac.selectionRadius, 9)
compare(windows.selectionRadius, 5)
```

- [x] Reproduce the gap with `ctest --test-dir build/verify -R "^(tst_themeprovider|tst_qml)$" --output-on-failure --no-tests=error`.
- [x] Add an isolated capture fixture with a fixed clock, 12 fictional stories, long titles, missing summaries and a local illustration. Record the 1280 × 800 baseline and narrow views. Keep real profiles and startup refresh out of the fixture.
- [x] Register DesktopStyle in the existing Rill module. Route Style through it and retain the current fallback for unrecognized desktops. Reuse the theme watcher and reduced-motion setting.
- [x] Rebuild and repeat the focused command. Confirm all expected tests pass.
- [x] Switch light to dark and change Omarchy text size from 12 to 20 px while an article is open. Colors and metrics update without losing focus, article ID or selection. At 9 px controls remain reachable. Repeat captures use the same content and show no private data.
- [x] Record the evidence on RILL-67 and commit the reviewed change separately.

### RILL-68 · Replace Nerd Font controls with bundled, accessible SVG icons

Make every Rill control legible on a clean desktop with no Nerd Font installed. Preserve user feed icons, text actions and shortcuts.

**Files** — `src/app/qml/Icons.qml`, `src/app/qml/Icon.qml (new)`, `src/app/qml/icons/ (new)`, `src/app/qml/ToolButton.qml`, `src/app/qml/MenuEntry.qml`, `src/app/qml/CMakeLists.txt`, `src/core/theme/ThemeProvider.cpp`, `CMakeLists.txt`, `PKGBUILD`, `scripts/appimage.sh`, `tests/qml/tst_icons.qml (new)`

**Interface** — Map semantic icon names to local resources in Icons.qml. Give Icon.qml a source URL, color and logical size. Give ToolButton an iconSource URL while retaining glyph for text such as Reset and 17. Use the existing label as the accessible action name.

- [x] Add `test_iconsWithoutNerdFont` to the named test suite. Set up the scenario in the acceptance check below. Include these assertions.

```qml
verify(icon.ready)
compare(button.Accessible.name, button.label)
compare(clicks.count, 1)
```

- [x] Reproduce the gap with `ctest --test-dir build/verify -R "^(tst_themeprovider|tst_qml)$" --output-on-failure --no-tests=error`.
- [x] Bundle licensed SVGs and the required Qt SVG support in each build. Use a single tintable renderer that works with software rendering. Test every resource with a plain system font at 1× and 2×.
- [x] Inventory all Icons.* consumers, including inline error, hidden and swipe indicators. Replace glyph concatenation with icons beside text. Remove the icon-driven font preference only once every consumer has migrated.
- [x] Rebuild and repeat the focused command. Confirm all expected tests pass.
- [x] On a system without Nerd Fonts, toolbar, folder, menu, dialog and swipe icons all render. Tab, Enter, held Space, tooltips, disabled state and screen-reader labels still work. Check packaged resources outside the source tree.
- [x] Record the evidence on RILL-68 and commit the reviewed change separately.

### RILL-69 · Polish the shared sidebar, article list and keyboard focus on Omarchy

Implement Refined Omarchy in the shared panes. Separate the selected subscription from the keyboard-focused story and make source, unread status, star and time easy to scan.

**Files** — `src/app/qml/Main.qml`, `src/app/qml/Sidebar.qml`, `src/app/qml/SidebarRow.qml`, `src/app/qml/ArticleList.qml`, `src/app/qml/ArticleRow.qml`, `src/app/qml/FocusInset.qml`, `src/app/qml/ViewSwitch.qml`, `src/app/qml/SearchField.qml`, `tests/qml/tst_main.qml`, `tests/qml/tst_articlelist.qml`, `tests/qml/tst_articlerow.qml`, `tests/qml/tst_nav_sidebar.qml`

**Interface** — Bind the focused selection to pane focus and current article ID. Derive row height once per list from Style.rowHeight. Keep App.viewMode values 2, 1, 0 for Starred, Unread and All. Share command handlers with existing shortcuts.

- [x] Add `test_focusAndPagedRows` to the named test suite. Set up the scenario in the acceptance check below. Include these assertions.

```qml
compare(win.focusedPane, 2)
compare(win.currentArticleId, selectedId)
compare(App.articles.articleIdAt(topRow), anchorId)
```

- [x] Reproduce the gap with `ctest --test-dir build/verify -R "^(tst_qml|tst_models)$" --output-on-failure --no-tests=error`.
- [x] Add the visible subscription, refresh, settings and search actions and a labeled view switch. Route them through current handlers. Distinguish hover, inactive selection and keyboard focus with a 3 px accent edge in Omarchy.
- [x] Align folder names and counts. Use semibold titles and quieter metadata with reserved star and time space. Target 79 px uniform rows at 12 px UI size. Fit two title lines by dropping a summary before clipping text. Use measured font bounds to grow the common height.
- [x] Rebuild and repeat the focused command. Confirm all expected tests pass.
- [x] At 1280 × 800 target nine complete sample stories. At 480, 699, 700, 1099 and 1100 px, keyboard navigation, account reveal, folder drag, splitters, exact search and mode changes keep the focused pane visible. Prepending a page while scrolled preserves article ID and viewport offset.
- [x] Record the evidence on RILL-69 and commit the reviewed change separately.

### RILL-70 · Align the reading column and add editorial typography without losing reading position

Make headline, byline and article text share a left edge at every supported measure. Put article commands above the headline and offer a serif reading style independent of list density. Extend the existing typography settings from RILL-51.

**Files** — `src/app/AppController.cpp`, `src/app/qml/ArticleView.qml`, `src/app/qml/ArticleToolbar.qml`, `src/app/reader/ArticleDocument.{h,cpp}`, `src/app/Settings.{h,cpp}`, `src/app/qml/SettingsPage.qml`, `tests/app/tst_articledocument.cpp`, `tests/app/tst_settings.cpp`, `tests/qml/tst_articleview.qml`

**Interface** — Keep articleCss(const ThemeProvider&, const ArticleDocumentOptions&) as the source of body geometry. Report the settled .rill-body bounds to the QML header in logical pixels, ignoring stale article and document IDs. Reuse readingFont, readingMeasure and readingLineHeight. Keep a custom family ahead of any preset.

- [x] Add `test_headerTracksReadingColumn` to the named test suite. Set up the scenario in the acceptance check below. Include these assertions.

```qml
verify(Math.abs(headerLeft - bodyLeft) <= 1)
compare(view.articleId, selectedId)
compare(firstVisibleBlock, savedBlock)
```

- [x] Reproduce the gap with `ctest --test-dir build/verify -R "^(tst_articledocument|tst_settings|tst_qml)$" --output-on-failure --no-tests=error`.
- [x] Group Reader View, Bionic Reading, star, read, save and link actions above the column. Retain the conditional tag and highlight actions and the separate Website toolbar behavior. Give the primary title more emphasis than section headings.
- [x] Use the system serif fallback for Editorial and offer the existing sans reading style. Preserve saved preferences, the 680 px classic measure and 1.6 spacing. Keep the existing position and highlight restoration paths when fonts, width or palette change.
- [x] Rebuild and repeat the focused command. Confirm all expected tests pass.
- [x] Check 1280 and 1440 px widths with classic, 60/72/84-character and fluid measures. Switch typography mid-article during image load and then change stories. Long RTL titles, code, blocked images, highlights and Bionic Reading stay readable. Website CSS is untouched.
- [x] Record the evidence on RILL-70 and commit the reviewed change separately.

### RILL-71 · Make first launch, settings and keyboard help easier to navigate

Give people a usable first screen, distinct empty results and settings they can operate entirely from the keyboard. Apply the shared controls to dialogs and shortcut help.

**Files** — `src/app/qml/Main.qml`, `src/app/qml/ArticleList.qml`, `src/app/qml/ArticleView.qml`, `src/app/qml/SettingsPage.qml`, `src/app/qml/SettingRow.qml`, `src/app/qml/Dialog.qml`, `src/app/qml/AddFeedDialog.qml`, `src/app/qml/ShortcutsDialog.qml`, `src/app/qml/KeyMap.qml`, `src/app/AppController.{h,cpp}`, `tests/qml/tst_dialog_input.qml`, `tests/qml/tst_settings_page.qml`, `tests/qml/tst_main.qml`

**Interface** — Expose App.hasSubscriptions from the unfiltered library if necessary. Select a single empty-state message from library presence, current account, search and view mode. Use KeyMap.label for platform shortcuts. Reuse import, account setup and subscription dialogs.

- [x] Add `test_emptySearchIsNotFirstLaunch` to the named test suite. Set up the scenario in the acceptance check below. Include these assertions.

```qml
compare(emptyKind, 'noMatches')
verify(!firstLaunch.visible)
verify(clearSearch.visible)
```

- [x] Reproduce the gap with `ctest --test-dir build/verify -R "^(tst_qml|tst_appcontroller)$" --output-on-failure --no-tests=error`.
- [x] Offer Add subscription, Import OPML and Connect account for a new library. Suppress the competing article prompt. Show Clear search for no matches and View all for an exhausted unread list. Keep saved items reachable.
- [x] Add section navigation and an adjacent live reading preview when space permits. Stack them at narrow widths. Label primary dialog actions, group shortcut descriptions and keep Tab and Escape scoped to the topmost dialog.
- [x] Rebuild and repeat the focused command. Confirm all expected tests pass.
- [x] Exercise a blank library, saved-only library, caught-up subscription, filtered account and empty search. Follow each action through cancel and retry. At 480 × 400 and 20 px text every primary action is reachable by keyboard, with focus restored after dismissal.
- [x] Record the evidence on RILL-71 and commit the reviewed change separately.

### RILL-72 · Offer compact list density and contextual keyboard hints

Offer Ultra-compact as an optional presentation on every desktop. Keep standard density as the default. Changing density must leave article typography and read state alone.

**Files** — `src/app/Settings.{h,cpp}`, `src/app/qml/Style.qml`, `src/app/qml/Main.qml`, `src/app/qml/ArticleList.qml`, `src/app/qml/ArticleRow.qml`, `src/app/qml/SettingsPage.qml`, `src/app/qml/KeyMap.qml`, `tests/app/tst_settings.cpp`, `tests/qml/tst_articlelist.qml`, `tests/qml/tst_settings_page.qml`

**Interface** — Add Settings.compactList (bool, ui/compactList, default false). Compute Style.rowHeight for the chosen density. Anchor reflow by top article ID and offset before replacing row metrics. Use the existing key map for the footer.

- [x] Add `test_densityPreservesAnchorAndReadState` to the named test suite. Set up the scenario in the acceptance check below. Include these assertions.

```qml
compare(topArticleId(), beforeId)
compare(win.currentArticleId, selectedId)
compare(unreadIds(), beforeUnread)
compare(App.settings.readingFont, fontBefore)
```

- [x] Reproduce the gap with `ctest --test-dir build/verify -R "^(tst_settings|tst_qml)$" --output-on-failure --no-tests=error`.
- [x] At normal text size target 47 px rows with headline, source and time, no summary, and a distinct active selection. Fit the shortcut strip into the idle footer. Give sync status, errors and Undo priority over hints.
- [x] Persist the choice, handle missing and invalid settings, and re-anchor without treating relayout as a user scroll. Recompute the page bounds for mark-read-on-scroll. Increase height as needed for large text.
- [x] Rebuild and repeat the focused command. Confirm all expected tests pass.
- [x] The 1280 × 800 sample shows all 12 stories at default size. Toggle while scrolled beyond 1,000 items with mark-read-on-scroll enabled. No stories are marked by reflow. Restart restores density. A real subsequent scroll still marks exactly the intended rows.
- [x] Record the evidence on RILL-72 and commit the reviewed change separately.

### RILL-73 · Integrate the shared reader with the macOS window and keyboard

Apply the macOS references in light and dark modes. Use native window controls, the system UI font, grouped article actions, solid selection and a segmented view switch. Keep all pane and command behavior shared.

**Files** — `src/app/qml/MacToolbar.qml (new)`, `src/app/qml/Main.qml`, `src/app/qml/DesktopStyle.qml`, `src/app/qml/ViewSwitch.qml`, `src/app/qml/KeyMap.qml`, `src/app/qml/CMakeLists.txt`, `src/app/CMakeLists.txt`, `tests/qml/tst_main.qml`, `tests/qml/tst_nav_sidebar.qml`

**Interface** — Mount MacToolbar in the shared window header. Route refresh, sidebar, search and article actions to the existing handlers. Use KeyMap.label for shortcuts. Respect OS-provided control insets and fall back to a normal decorated window when required.

- [x] Add `test_macToolbarCommands` to the named test suite. Set up the scenario in the acceptance check below. Include these assertions.

```qml
compare(KeyMap.label('Ctrl+F'), '⌘F')
verify(win.parts.list.searchOpen)
compare(win.focusedPane, 2)
```

- [x] Reproduce the gap with `ctest --test-dir build/verify -R "^(tst_qml|tst_themeprovider)$" --output-on-failure --no-tests=error`. Run on macOS with the native window system.
- [x] Use a 9 px selected-row radius and target 87 px standard rows. Keep the system window buttons and drag regions free of QML controls. Use the existing macOS build branch for any Cocoa integration.
- [x] Check the segmented switch, toolbar, search and modal shortcuts on macOS. Match keyboard and pointer results, including the conditional saved-article actions.
- [x] Rebuild and repeat the focused command. Confirm all expected tests pass.
- [ ] On macOS, resize, maximize, enter and exit full screen, and move between displays. Confirm click targets never overlap window buttons. Command+F and Escape restore list focus. Capture light and dark modes at standard and Retina scale. Leave signing to RILL-29.
- [x] Record the evidence on RILL-73 and commit the reviewed change separately.

### RILL-74 · Add a Windows credential store and separate Linux build dependencies

Build the shared core on Windows 11 without a Linux Secret Service installation. Keep Miniflux credentials in the OS store and keep existing macOS and Linux account behavior intact.

**Files** — `src/core/CMakeLists.txt`, `src/core/sources/MinifluxKeyring.{h,cpp}`, `src/core/sources/MinifluxKeyringWindows.cpp (new)`, `tests/core/CMakeLists.txt`, `tests/core/tst_minifluxkeyring_windows.cpp (new)`, `tests/core/tst_minifluxsource.cpp`

**Interface** — Select the Windows Credential Manager backend in MinifluxKeyring::platform(). Keep slotFor(const AccountRecord&) and read, write and remove semantics. Retain the worker-thread boundary. Link the Windows backend only on WIN32 and keep Qt DBus on the existing Secret Service path.

- [x] Add `windowsKeyringRoundTrip` to the named test suite. Set up the scenario in the acceptance check below. Include these assertions.

```cpp
QVERIFY(store->write(slot, sample));
QCOMPARE(store->read(slot), sample);
QVERIFY(store->remove(slot));
QVERIFY(store->read(slot).isEmpty());
```

- [ ] Reproduce the gap with `ctest --test-dir build/verify -R "^(tst_minifluxkeyring_windows|tst_minifluxsource)$" --output-on-failure --no-tests=error`. Run on Windows with a disposable user profile.
- [x] Separate backend selection and toolchain dependencies. Register tst_minifluxkeyring_windows under WIN32. Use a disposable test slot and clean it up even on failure.
- [x] Check an unavailable credential store and changed account endpoint. Report failure without logging or saving a plaintext fallback. Verify account separation with the existing fake server.
- [x] Rebuild and repeat the focused command. Confirm all expected tests pass.
- [x] Configure on Windows without DBus. Build the core and named test targets. Verify write, reopen, read, removal, missing keys and isolated accounts. Linux Secret Service and macOS Keychain tests or native smoke checks still pass.
- [x] Record the evidence on RILL-74 and commit the reviewed change separately.

### RILL-75 · Run Rill on Windows with one writer per library and working WebEngine

Deliver a runnable Windows desktop build with the same single-instance, CLI and per-library ownership guarantees as Linux and macOS. Keep the request protocol shared.

**Files** — `CMakeLists.txt`, `src/app/CMakeLists.txt`, `src/app/SingleInstance.{h,cpp}`, `src/app/SingleInstanceWindows.cpp (new)`, `src/app/main.cpp`, `src/app/cli/Commands.cpp`, `tests/app/CMakeLists.txt`, `tests/app/tst_singleinstance.cpp`, `tests/app/tst_singleinstance_windows.cpp (new)`, `tests/qml/CMakeLists.txt`, `README.md`

**Interface** — Keep SingleInstance::tryListen(), claimLibrary(), request() and forward() stable. Separate Unix-only headers, owner checks and socket path logic from shared messages. Use a per-user Windows local server name and library locks based on stable file identity.

- [x] Add `concurrentWindowsLibraryLaunch` to the named test suite. Set up the scenario in the acceptance check below. Include these assertions.

```cpp
QCOMPARE(primaryCount, 1);
QCOMPARE(forwardedRequestCount, 1);
QVERIFY(otherLibraryOwnsLock);
```

- [x] Reproduce the gap with `ctest --test-dir build/verify -R "^(tst_singleinstance|tst_launchargument|tst_appcontroller|tst_qml)$" --output-on-failure --no-tests=error`. Run on Windows and rerun Unix single-instance and Linux CLI tests.
- [x] Register the Windows fixture as tst_singleinstance on Windows and keep existing Unix coverage. Race two real processes using equivalent paths, then different databases. Exercise owner exit and retry.
- [x] Build the app and tests with CMake and Ninja. Stage the executable with QML modules, SQLite, SVG and WebEngine helpers, resources and locales. Record repeatable build and staging commands for a clean Windows profile.
- [x] Rebuild and repeat the focused command. Confirm all expected tests pass.
- [x] Opening the same library twice forwards once, a second library stays independent and a stale owner recovers. Run a CLI query with and without the window. Import sample OPML, open a feed article and a web page from the staged build without development paths. Record Windows-specific test exclusions.
- [x] Record the evidence on RILL-75 and commit the reviewed change separately.

### RILL-76 · Adapt search, selection and the command bar for Windows 11

Apply the Windows references in light and dark modes. Provide a title-bar search box, labeled commands, system UI font and a tinted selection with a visible edge. Use system window controls and preserve snap and resize behavior.

**Files** — `src/app/qml/WindowsToolbar.qml (new)`, `src/app/qml/CMakeLists.txt`, `src/app/qml/DesktopStyle.qml`, `src/app/qml/Main.qml`, `src/app/qml/ArticleList.qml`, `src/app/qml/SearchField.qml`, `src/app/qml/ArticleToolbar.qml`, `tests/qml/tst_main.qml`, `tests/qml/tst_articlelist.qml`

**Interface** — Host the existing SearchField through one active visual parent, retaining ArticleList.searchText and searchOpen. Ctrl+F and slash use the same search command. Ctrl+E toggles exact matching. Keep a normal system title bar and in-content search fallback when space is insufficient.

- [x] Add `test_windowsSearchAcrossResize` to the named test suite. Set up the scenario in the acceptance check below. Include these assertions.

```qml
compare(win.parts.list.searchText, 'trail/atlas')
compare(App.articles.exactSearch, true)
compare(activeSearchInputs(), 1)
```

- [x] Reproduce the gap with `ctest --test-dir build/verify -R "^(tst_qml|tst_themeprovider)$" --output-on-failure --no-tests=error`. Run on Windows 11.
- [x] Bind Reader view, Star, Save and overflow actions to the existing commands. Target 81 px standard rows, a 5 px selected-row radius and 3 px accent edge. Respect the system caption buttons and available drag area.
- [x] Move search back into the list at narrow widths without losing query, caret, exact mode or keyboard ownership. Verify Escape dismisses the field once and returns to list navigation.
- [x] Rebuild and repeat the focused command. Confirm all expected tests pass.
- [ ] On Windows 11, type a slash-containing query, resize through all pane modes and press Escape. Verify actions, caption buttons, drag, snap and maximize at 100%, 125%, 150% and 200% scaling. Capture both themes with the same sample story.
- [x] Record the evidence on RILL-76 and commit the reviewed change separately.

### RILL-77 · Verify the redesigned reader on three native desktops

Compare actual Qt builds with the design references using a reproducible library. Record platform-specific differences and fix regressions before claiming parity. Complete each platform check as soon as its build is ready.

**Files** — `docs/desktop-ui-verification.md (new)`, `docs/MOTION-CHECKLIST.md`, `README.md`, `tests/qml/tst_desktop_capture.qml`, `tests/qml/tst_main.qml`, `scripts/check.sh`, `tests/qml/CMakeLists.txt`

**Interface** — Use the shared capture fixture and record revision, OS, Qt version, display scale, theme, density and screenshot for each run. Keep OS-specific font rasterization outside strict image comparisons.

- [x] Add `test_desktopReadingRoundTrip` to the named test suite. Set up the scenario in the acceptance check below. Include these assertions.

```qml
compare(win.currentArticleId, selectedId)
compare(win.focusedPane, 2)
verify(!win.parts.list.searchOpen)
```

- [x] Reproduce the gap with `ctest --test-dir build/verify -R "^(tst_qml|tst_themeprovider|tst_articledocument|tst_singleinstance)$" --output-on-failure --no-tests=error`. Run the full applicable suite per platform as well.
- [x] Exercise subscription, search, J/K, article open, Reader View, Website, return, star, save, settings and restart with the same local sample. Record isolated empty, mixed-title, narrow and large-text captures alongside 1280 × 800 light and dark images.
- [x] Compare keyboard paths with pointer actions, screen-reader names, visible focus, contrast and reduced motion. Check clean installs without a Nerd Font. Record deviations, add regression coverage for failures and rerun affected checks.
- [x] Rebuild and repeat the focused command. Confirm all expected tests pass.
- [x] Run the native matrix on Omarchy, macOS and Windows 11. Record actual pass, failure or unavailable status for every platform. Keep parity open for missing native evidence. Attach the captures to the initiative and document build limitations. Release media remains with RILL-25.
- [x] Record the evidence on RILL-77 and commit the reviewed change separately.

## Design references

Open the plan linked to any of RILL-67 through RILL-77 in It’s a Plan. Its attachments are independent of this checkout. All seven show the same fictional library. Treat the combined design as the target. For example, retain the Refined Omarchy article list when adopting Editorial reading typography.

- `refined.png` — Refined Omarchy with a focused article and visible summaries
- `editorial.png` — Editorial reading column and type hierarchy
- `compact.png` — Optional compact rows with keyboard hints
- `macos-light.png` — macOS light with grouped toolbar controls
- `macos-dark.png` — macOS dark with a solid selected row
- `windows-light.png` — Windows 11 light with title-bar search
- `windows-dark.png` — Windows 11 dark with a tinted selection and accent edge
