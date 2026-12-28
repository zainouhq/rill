# Verify the desktop reader

Use a disposable OS profile and an isolated desktop. A separate `--db` file alone
still shares Rill's settings and caches. Keep personal subscriptions, accounts,
clipboard contents and browser profiles out of the run.

Compare against the seven concepts in Plan document 13. Keep the actual builds,
captures, logs and exceptions together in **Rill desktop verification and native
captures** (initiative 16, document 14). The behavior at `de5be18` is the baseline.
The README's pictures are separate: [docs/media](media/README.md) describes them.

## Reproduce the checks

Use a clean checkout, a Qt 6.9+ desktop kit with WebEngine and Quick Test, and
the [platform build instructions](building.md#build). From the repository
root, configure a build with `RILL_BUILD_TESTS=ON`. For example, on Linux or macOS

```sh
cmake -S . -B build/verify -G Ninja -DCMAKE_BUILD_TYPE=Debug -DRILL_BUILD_TESTS=ON
cmake --build build/verify
ctest --test-dir build/verify -R '^(tst_qml|tst_themeprovider|tst_articledocument|tst_singleinstance)$' --output-on-failure --no-tests=error
scripts/check.sh build/verify
```

On Windows use the [MSVC build](building.md#windows-11-x64) and run the same
focused command and `ctest --test-dir build/verify --output-on-failure --no-tests=error`.
Check that all four targets ran. Record skips and exclusions, including absent
Linux browsers. Set `RILL_TEST_FIREFOX` and `RILL_TEST_CHROMIUM` to stock browser
executables when they are outside the search path.

### Collect the window images

The optional `check_desktop` build target runs just the two Quick Test cases
below. It opens real windows. Run it in an isolated Wayland session on Omarchy,
a Cocoa session on macOS and a private Windows desktop. Leave Qt's scale
overrides unset for native evidence. Use a fresh directory per build and scale.

```sh
RILL_CAPTURE_DIR="$PWD/build/desktop-$(date +%s)" \
RILL_CAPTURE_REVISION="$(git rev-parse HEAD)" \
cmake --build build/verify --target check_desktop
```

In Developer PowerShell

```powershell
$captures = Join-Path $PWD "build\desktop-$([guid]::NewGuid())"
$revision = git rev-parse HEAD
cmake -E env "RILL_CAPTURE_DIR=$captures" "RILL_CAPTURE_REVISION=$revision" cmake --build build/verify --target check_desktop
```

Without `RILL_CAPTURE_DIR`, the tests run without writing images. With it, Qt
resolves installed fonts. The command refuses to overwrite an earlier manifest
or PNG. A failed test can leave partial output. Use only a successful run with
a matching revision in `manifest.json`. The manifest records OS, CPU architecture,
Qt, platform plugin and the number of detected Nerd Font families. Each image
records its profile, theme, text size, resolved UI font, density, effective
display scale and logical and pixel dimensions.

For Linux preflight, `QT_QPA_PLATFORM=offscreen` works without a desktop.
To collect images after the full suite, set `RILL_CAPTURE_DIR` when running
`scripts/check.sh build/verify`. The script defaults to offscreen on Linux,
uses the checkout revision and marks tracked edits with `-dirty`. Set the
revision explicitly for an archive. Offscreen checks, substitute fonts and
platform overrides cannot certify a native desktop.

### Inspect the captures

`DesktopCapture::test_desktopCapture` starts with no subscriptions or saved
items. It then loads 12 fictional stories with a fixed local clock, including
long titles and stories without summaries. The selected story is North Country's
“A river in the high meadows” by Ada Ellis. Its embedded meadow illustration
must finish decoding before the reader is captured.

Expect 26 PNGs. Each name below ends in `-WIDTHxHEIGHT.png` in logical pixels.
The `system-` set exercises the host profile with light and dark fallback colors.
The unprefixed set loads the watched synthetic Omarchy theme. Both use the same
story and artwork. On macOS and Windows compare the `system-` files. On
Omarchy compare the unprefixed files. Theme fixtures leave OS preferences alone.

| Logical size | Names in each set | What to inspect |
| --- | --- | --- |
| 1280 × 800 and 480 × 400 | `empty` | Centered welcome actions and Settings, with 20 px text at minimum size |
| 1280 × 800 | `light`, `dark` | Standard rows, focused story, readable source, title and time |
| 1280 × 800 | `compact-light`, `compact` | All 12 rows, keyboard hints, unchanged reading column |
| 1280 × 800 | `stories`, `large` | End of list with mixed titles, then 20 px navigation text |
| 1280 × 800 | `settings`, `shortcuts` | Legible controls, focus and keyboard map |
| 900 × 800 | `two` | List and reader retain the same story |
| 480 × 400 | `list`, `reader` | Single pane before and after Enter, visible actions |

## Repeat on the packaged application

`Main::test_desktopReadingRoundTrip` uses the real controls and a loopback feed.
It reads the committed article and subscription through a fresh SQLite snapshot
and reloads a copy of the settings file to bypass the in-process cache. Check a
normal process restart separately. Run the test binary in another terminal to
serve the same two-story feed throughout this check.

```sh
build/verify/tests/qml/tst_qml --serve-desktop-feed
```

Use `tst_qml.exe` on Windows. The helper prints a loopback URL and stays open
until stopped. Use the clean profile and the app's normal graphics settings.
Use Command for Ctrl on macOS.

1. Choose All, subscribe to the printed address with Ctrl+N, search for
   `river` with /, click the result and press Escape. J then K should visit
   “The return of the swallows” and return to the same river story.
2. Enter opens the article. T should reveal “Wildflowers” from the full page.
   Press Left to focus the list, Right for Website and Left to return. Check
   the same selected story, closed search and visible focus on the list.
3. Click Star. S must toggle the same action and its checked state. Leave it
   starred, save with L, change density in Settings (Ctrl+,), then Escape.
   Check the next story with J, and the saved text in Read Later.
4. Quit and reopen the same app and library. Verify the subscription, read
   and starred state, compact setting and saved text. Toggle Star again and
   reopen Read Later. Stop the helper when done.
5. Repeat with pointer actions, Tab and Shift+Tab. Tab stops once at each pane
   and row of buttons, Left and Right choose in the row. Check named buttons and
   toggles with a screen reader, visible focus, contrast and [reduced motion](MOTION-CHECKLIST.md).
   Test a clean install with no Nerd Font. Inspect all SVG controls and make
   sure the keyboard hints match the commands. Record speech separately from
   accessible names exposed by Qt.

## Design comparison

Check the geometry of the client area and the next action after each change.
Compare line breaks and rasterization visually on the host. A cross-OS pixel
diff would confuse different fonts and native controls with layout regressions.

On each desktop, check that the toolbar has standalone icons and that only the active
filter shows its label. Switch filters with the mouse and keyboard. The icons should
keep their slots. Check that the rows have feed icons and no separator lines.
Hover over a pane boundary to reveal the divider, then resize the pane.
Check the magnifying glass at the right of the article list heading. Click it
or press the search shortcut. Resize the window and check that the query and
cursor stay in place. Escape should restore the heading, icon and list focus.
Read the last unread article and mark it unread again. The count should disappear
and return immediately.

| Reference | Expected relationship to the build |
| --- | --- |
| Refined Omarchy | Nine full 79 px rows at base size, live monospace UI, square selection and an accent edge. The default pane boundaries are at 240 and 561 px. |
| Editorial | A separate serif reading column keeps its measure in both densities. The shared sample uses an embedded SVG instead of the concept painting. There is no ornamental drop cap. |
| Ultra-compact | Twelve visible rows at 47 px on Omarchy, one-line titles, contextual hints and the same article styling. |
| macOS light and dark | The toolbar shares the native window controls’ row. Drag blank space and check the window buttons with the sidebar collapsed. Seven full 98 px stories fit the standard client area. With Classic at 60 characters, drag the right edge rapidly across the column width. Verify a single centered image, aligned headline and uninterrupted reading position. Check thumbnail opt-in, then disable remote images and check the visible list again. |
| Windows 11 light and dark | Keep the native title bar at all widths and an inset neutral selection with a focus accent. Eight full 81 px stories fit in the standard client area. |

## Native evidence

### 21 December 2026

All three platforms ran the shared capture and reading tests. The table gives
the full-suite revision and the follow-up checks separately. The client
captures use synthetic subscriptions. Document 14 contains the selected images,
issue results and pull requests.

These runs predate RILL-80, RILL-84, RILL-85, RILL-98 and RILL-100, which changed
Settings, Mac typography, first launch, feed icons and shortcut help. They do not
cover those screens. No native run has been recorded since. Window captures also
leave out what Windows itself draws, so they do not show whether the caption
buttons are visible.

| Platform | Results | Limits of the run |
| --- | --- | --- |
| Omarchy, Qt 6.12.1 | All 35 targets passed on `182057a`, including 592 QML results and both browser integrations. The 24 Wayland captures at each of 1× and 2× matched the corresponding files on `b25ae92` byte for byte. | Isolated Sway session with a watched Omarchy theme. The 1× run used JetBrainsMono Nerd Font and the 2× run used Liberation Mono without Nerd Fonts. |
| macOS 27.4, Apple silicon, Qt 6.12.1 | On `3a3a883`, 26 of 27 targets passed. Both failures were stale Copy actions in the Windows overflow menu under Cocoa. After the fix on `cb984b8`, all 11 focused results passed at each scale. A fresh Copy still worked. | Retina 2× and simulated 1× each produced 24 verified images after isolated retries for window activation. AppKit move, resize, minimize, restore and zoom passed. |
| Windows 11 Pro x64, MSVC 19.44, Qt 6.9.3 | All 28 targets passed on `3a3a883`, including 591 QML results. The final menu and layout checks passed 11/11 on `cb984b8`. Caption hit regions, modal stacking and search passed at effective 100%, 125%, 150% and 200% on a 150% desktop. | The private desktop produced 24 verified images at 1×. One Apia timezone case was skipped and two RILL-65 assertions remain expected failures. |

The Windows capture target stalled waiting for the window to appear on the
private desktop. Running `tst_qml.exe DesktopCapture::test_desktopCapture Main::test_desktopReadingRoundTrip`
directly with the same capture variables and a fresh output directory passed
all seven results. The staged application also imported the sample OPML.

The Ubuntu AppImage build on `b25ae92` passed all 30 applicable targets, the
package smoke checks and checksum verification. The isolated builder skipped
Secret Service, two bar tests and two browser tests. Native Linux covered all
five. In the extracted package, two stories retained their read state, the
selected story retained its star, the saved article reopened and compact
density survived a process restart. The next Star action cleared only that star.

An unstyled site showed dark text on a dark background during the reading
test. Website now uses the browser's default background while Reader View
keeps the active theme. The website regressions passed on Cocoa and Windows
on `0880291` and in the integrated Linux runs. The packaged Wayland run
also showed black text on white in Website with the desktop in dark mode.

### Remaining manual checks and limitations

Keep RILL-77 open for the outstanding desktop observations.

- On macOS, check physical dragging, full-screen Spaces and movement between
  displays with different scales. The headless CLI suite `tst_cli` runs there
  too, and `scripts/check.sh` prints which of its checks were skipped and why.
- On Windows, check physical title-bar dragging and the Explorer Snap flyout
  in an interactive session. Repeat the credential test in a disposable OS
  profile across sign-out. The automated test used synthetic targets under
  the current logon, verified the persistence flag and removed both targets.
- Listen to the controls with a screen reader on each platform. Qt accessible
  names and Linux AT-SPI actions were checked separately.
- At 480 px the stock Qt picker without a portal can overlap its size and
  date columns. Selection, preview and cancellation worked. A supplemental
  Wine/MinGW run also clipped a line under a large Arabic title. The line
  fit on all three supported native builds.
