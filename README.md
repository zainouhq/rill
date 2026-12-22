# Rill

Rill is a fast, keyboard-first RSS reader for Omarchy Linux, built with C++20 and Qt 6
(Qt Quick / QML). It reads local feeds, syncs with FreshRSS, and ships a Read Later
account. Rill follows Omarchy’s colors, fonts and desktop text size as they change. On macOS
it uses the system’s light or dark appearance and fonts.

## Install (Arch / Omarchy)

```bash
git clone https://github.com/zainouhq/rill && cd rill
makepkg -si
```

This builds a Release binary from the checkout and installs `rill`, its desktop entry, icons
and AppStream metadata under `/usr`. Launch it from the Omarchy menu (Super+Space → Rill) or run
`rill`. `rill <file.opml>` imports subscriptions; `rill <url>` saves a page to Read Later;
`rill feed://example.com/feed.xml` (or a `feed:` link opened from the browser, which the desktop
entry registers Rill for) subscribes to the feed. If a FreshRSS account can also receive it,
Rill fills in the address and waits for you to choose the account.

The interface follows Omarchy’s desktop text size (9–20 px, default 12). The `base-size`
setting under `[font]` in `~/.config/omarchy/shell.toml` overrides the active theme. In Settings
(`Ctrl+,`) → Reading, choose **Editorial** for the system serif or **Classic** for sans-serif.
A custom article font takes precedence over either style. Clear the field and press Enter to
use the selected style again. You can also adjust the size, line spacing and column width.
On macOS, the default is Classic at 17 px with 1.6 line spacing and a 60-character
maximum. Smaller windows narrow the column automatically. Use Fluid to fill wider panes.
On macOS you can enable **Story thumbnails** to request preview images from publishers
as you browse the standard list, even before you open a story. They are off by default
and require **Load remote images**. Compact and narrow lists omit them.
Changes keep your place in the open article. **Reset** restores the reading defaults.

## Using Rill

The window has up to four panes: Accounts, subscriptions, the article list and the article.
Accounts stays hidden until you press `Left` on the subscriptions pane; `Right` puts it away.

- **Subscribe.** Press `Ctrl+N` (`⌘N` on macOS), paste a website or a direct feed URL,
  and press Enter. Choose the destination account before submitting. Local is the default. If a website
  advertises RSS, Atom or JSON feeds, choose one with the arrow keys and press Enter.
  The chooser lists up to 50 distinct feeds. If yours is missing, paste its URL into
  the same field. Esc cancels the request.
- **Organize Local.** Use `Ctrl+Shift+N` to create a folder. In the sidebar, press `F2`
  to rename or move a feed or folder. Tab to the destination list and use the arrow keys
  to choose a parent. You can also correct a direct feed URL here. Rill checks the new
  address and keeps your articles, stars and reading preference. Press `Delete` in
  the sidebar to review a removal or `Esc` to cancel. Removing a folder moves its
  contents up one level. Removing a feed deletes its articles, including starred ones.
- **Import and export OPML.** In Settings (`Ctrl+,`) → Import / Export, choose a file to import.
  Rill shows how many feeds are new and how many you already have before it writes anything. Local is
  the default and keeps nested folders. A FreshRSS or Miniflux account gets one request per new feed,
  and each nested folder path becomes one category, such as “Tech › Linux”. Failed feeds are listed
  with the reason the server or the connection gave, and **Retry failed feeds** sends them again,
  starting with any the import did not get to. Large imports take a while: like **Add subscription**,
  Rill first loads each new feed's address itself to learn where it redirects. It reads the server's
  subscription list before the first feed and after the last one; only then do the new feeds appear in
  the sidebar. The preview compares addresses as written in the file, so a feed you already have under
  a redirected address counts as new there. The import counts it as already subscribed; if the server
  kept an address Rill was never sent to, the feed is listed as failed instead, and nothing is added
  twice. A category made for the import on Miniflux stays if none of its feeds could be added. The
  result names it, so you can retry or remove it in Miniflux's web app.
  Each account has its own export. For FreshRSS and Miniflux it leaves out the server address,
  your user name and credentials in feed addresses.
- **Reorder Local.** Drag a feed or folder to a row’s top or bottom edge, the center of a
  folder, or the Local heading to move it to the top level. Hover over a closed folder to
  expand it. You can also choose **Reorder…** from the context menu or press `Ctrl+M`
  in the sidebar. Use Up and Down to pick a row, Left and Right to choose before, inside
  or after, and Home for the top level. Press Enter to move or Esc to cancel.
- **View modes.** The switch at the bottom of the article list (or `Ctrl+1` / `Ctrl+2` /
  `Ctrl+3`) shows Starred, Unread or All. In Unread and Starred, subscriptions with nothing to
  show are hidden. The one you have open stays until you move to another, and failing feeds
  always show. The mode is remembered and Rill opens in it.
- **Today.** The Today row lists articles published on the current local day, in the account and
  mode you have chosen. As in All Articles, that includes links saved to Read Later today. It
  moves to the new day at midnight, after the computer wakes and when the time zone changes.
  Mark all read there marks only those articles, on a server too.
- **Tag saved articles.** Open a Read Later article and press `G` (or the tag button in its
  toolbar) to edit its tags. Type a name and press Enter, or pick an existing tag with Up / Down.
  A name you have used before, in any case or spacing, adds the same tag. Tags are listed under
  Read Later in the sidebar. Select one to see its articles; search and Starred, Unread or All
  narrow within it. In the sidebar, `F2` renames a tag. Renaming it to another tag's name offers
  to merge the two. `Delete` removes a tag. Removing or merging tags never deletes an article,
  and saving a link again keeps its tags.
- **Delete saved articles.** Press `Delete` on an open Read Later article, or choose **Delete from
  Read Later…** in its menu in the list. Rill asks first, because the article's tags, highlights,
  notes and offline images go with it and there is no undo.
- **Highlight saved articles.** In a Read Later article, select text and press `H` (or the
  highlight button in its toolbar). Press `H` with the cursor on a highlight to write or edit its
  note. `Shift+H` lists the article's highlights: Up / Down pick one, Enter shows it in the
  article, `E` edits its note and `Delete` removes it (a highlight with a note asks twice).
  Highlights stay in place when you change the reading typography or Bionic Reading, and when you
  reopen the article offline. If saving the link again brings changed text, Rill finds each
  highlight again by its words and the text around them. When it cannot tell exactly where one
  goes, it marks nothing and lists the highlight under “Not found in the article's current text”,
  note and all, until you remove it.
- **Hide articles.** In Settings (`Ctrl+,`) → Hidden articles, choose **Add rule…** and enter a
  word, phrase or regular expression to match in titles, summaries or both. Words and phrases
  match whole words, and case is ignored (a regular expression can start with `(?-i)` to match
  case). The editor previews what the rule hides before you save it, and rejects invalid
  patterns and patterns too slow to run on every article. Hidden articles stay unread, here and
  on a FreshRSS server, and are left out of lists, search, counts and Mark all read. Starred and
  Read Later articles are never hidden. Switch a rule off or edit it to bring its articles back,
  or turn on **Show hidden articles** to list them, marked “Hidden”. While shown, they count and
  are marked read like other articles. Because hidden articles stay unread, “Keep read articles
  for” never removes them; show them and mark them read to let them go.
- **Keyboard.** `Left` / `Right` move between panes. `J` / `K` and `Down` / `Up` step through
  the focused pane; in the article pane, `Down` / `Up` scroll instead. `Space` pages down and moves
  on to the next unread article at the end. Press `A` to mark all read. Use
  the Undo button or `Ctrl+Z` to undo the last bulk read in this session.
  Later read changes are preserved. Press `?` for the full list.
- **Context menus.** Right-click an article, or press `Shift+F10` or the Menu key on the selected one, to
  go to its feed, copy the feed's address or home page, refresh the feed, or mark the unread articles above
  or below it as read. Marking covers the whole list as you see it, with its search, view mode and rules, past
  the rows loaded so far, and never the article itself. The menu shows how many it will mark; articles that
  arrive while it is open stay unread. Undo restores exactly those articles. The same keys open a sidebar
  row's menu, where **Refresh folder** fetches every feed in a folder and its subfolders once.
- **Web page view.** Some feeds carry only a headline. `Right` on an article in the list opens its
  real web page inside Rill: the left panes slide away, `Down` / `Up` and `Space` scroll it,
  `J` / `K` load the next article's page, and `Left` or `Escape` close it. It is for reading: the
  page keeps no cookies past the session, gets no camera, mic, location or notification access,
  and can't download files. Links and videos work with the mouse, and links that want a new
  window open in your browser. Typing into a page's forms isn't supported: Rill keeps the keys
  for its shortcuts.
- **Saved pages offline.** Turn on Settings (`Ctrl+,`) → Reading → **Keep saved images offline** to
  store copies of the images on Read Later pages, so a saved page shows its pictures without a
  connection. Rill downloads them when you save or open a page and when you turn the setting on,
  only while **Load remote images** is on, and never for other articles. Choose how much space they
  may use, from 100 MB to 1 GB; when it is full, the images viewed least recently go first.
  **Clear** deletes the copies and keeps the pages and their text, and turning the setting off
  deletes them too. They are kept under Rill's cache directory (`~/.cache/rill/offline-images` on Linux).
- **Browser.** `V` opens the article in your default browser. `B` opens it in the background:
  on macOS the browser stays behind; on Hyprland Rill takes focus back once the browser has opened
  the link.

## FreshRSS

Choose **Connect account** on first launch or Settings (`Ctrl+,`) → Accounts → **Connect**,
then **FreshRSS**. Enable API access in FreshRSS under Settings → Authentication and set a
separate API password in Profile. Enter the base URL (e.g. `https://rss.example.org/freshrss`),
username and API password. Choose **Test**, then **Save** after the connection succeeds.
Rill stores only the auth token it receives at sign-in, never the password. When a
token stops working, a banner offers "Sign in again"; queued read/star changes are pushed on
the next successful sync.

Choose a FreshRSS account in **Add subscription** to send the feed address to that server.
Use **Edit subscription** in the sidebar (or `F2`) to rename a feed or type an existing or
new category. Clear the category to move the feed to FreshRSS's default category. Use
**Edit folder** to rename a category for all its feeds, and **Remove folder** to delete it;
its feeds move to the default category and keep their articles. FreshRSS keeps its default
category. Change feed addresses in FreshRSS. Removing a subscription affects the server
and deletes its local articles, including stars. Sync pending changes first. Closing a
dialog cannot undo a write already sent to the server.

## Miniflux

Choose **Connect account** on first launch or Settings → Accounts → **Connect**,
then **Miniflux**. Enter the HTTPS base URL
(including any subdirectory) and a key from Miniflux Settings → API Keys.
Choose **Test**, then **Save** after the connection succeeds. Plain HTTP
is supported only on loopback. On Linux, install `secret-tool` (Arch package
`libsecret`, Ubuntu package `libsecret-tools`) and unlock a Secret Service
keyring. This also applies to the AppImage. On macOS, Rill uses Keychain.

Read state and stars sync both ways. Rill sends the state you chose, so a
retry after a lost reply cannot undo a change: before starring or unstarring
it checks the entry, because Miniflux only offers a star toggle. Mark all
read sends the IDs of the articles you saw, never the whole server stream,
so articles that arrived since the last refresh stay unread. Edits made
offline or while the keyring is locked wait until the next refresh.

Choose a Miniflux account in **Add subscription** to subscribe on the server;
Miniflux files the feed under the first category by name. A title you type is
applied once the feed exists. If Miniflux keeps its own name, or the feed was
already there, Rill says so. **Edit subscription** renames a feed or moves it
to an existing or new category. Miniflux keeps every
feed in a named category, so the category cannot be left empty. **Edit
folder** renames a category. Miniflux deletes a category's feeds and all their
articles, starred ones included, when the category is deleted, so Rill only
removes an empty category and never the last one. Move or unsubscribe its feeds
first. Miniflux cannot delete a category only while it is empty, so a feed that
another client moves or adds into the category during the removal is deleted
with it, starred articles included. Rill reports such a loss when it had listed
the feed, and keeps its local copies until the next refresh. Rill checks the
server before and after each change, so retrying after a lost reply does not
add a second feed or category.

Reader View (`T`) first asks Miniflux to fetch the article's full text, using
the feed's scraper rules, without changing the stored entry. If the server
cannot extract the article, or has not answered within a few seconds, Rill also
runs its own Reader View extractor and shows whichever succeeds first. When the
server cannot be reached, Rill leaves it out of Reader View until the next
successful refresh, or for five minutes. For feeds set to fetch original
content, Miniflux's stored copy may be the crawled article or a failed crawl's
summary, so Rill shows it only when its own extractor fails.

Rill imports unread and starred articles of any age,
plus entries changed in the last 30 days on first sync. Subsequent refreshes
use the server's HTTP Date when available and overlap the previous checkpoint
by five minutes. The server must support category feed counts and the
`changed_after` filter. Routine refreshes use entry IDs when available.
Miniflux does not update the change timestamp for title or body edits.
Manual refresh and the first sync of each UTC day fetch the full text of
unread and starred articles and revisit the last 30 days of changes.

Rill stages articles in temporary storage and retries once if the lists change
during import. Oversized entry pages are retried with fewer articles. Rill
keeps the previous library if a single response still exceeds 64 MiB, an
import exceeds 2 GiB of JSON, or a list exceeds one million entries. Reduce
server history or article sizes before retrying in that case.

Use **Sign in again** to
replace the key for the same user. Removing an account deletes its local copy
and requests removal of the stored key. Revoke the API key in Miniflux to
invalidate it on the server.

## Build

Requires Qt 6.9+ (Core, Concurrent, Network, Sql, Gui, Quick, QuickControls2, Svg, WebEngineCore,
WebEngineQuick, plus DBus on Linux) and CMake 3.25+. The tests also need Qt's QuickTest and Test modules; they are
built by default, and `-DRILL_BUILD_TESTS=OFF` skips them. To install runtime and build
dependencies on Arch, run:

```bash
sudo pacman -S --needed base-devel git cmake ninja librsvg qt6-base qt6-declarative \
    qt6-webengine qt6-svg qt6-wayland fontconfig hicolor-icon-theme
```

Then configure and build:

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build
```

The Linux CLI tests use Python 3 with its standard SQLite module.

Run `scripts/check.sh [build-dir]` to validate packaging metadata, configure, build and run
the tests. On Arch the checks also need `desktop-file-utils`, `appstream` and `libxml2`.
Rill bundles its interface icons as SVGs. No icon font is required.

### Linux downloads (x86_64)

Forgejo runs **Linux downloads** on pushes to `master`, tags matching `v*`, and manual runs
from Actions. Its `Rill-linux-x86_64` artifact holds one set of files, all built from the run's commit:

- `rill-reader-<version>-1-x86_64.pkg.tar.zst`, the Arch package. Its version names the commit.
- `Rill-<version>-x86_64.AppImage`, for other distributions.
- `LICENSE-*.txt`, the licenses of Rill, Readability.js, and Qt and xcb-util-cursor inside the AppImage.
- `SHA256SUMS`, which covers all of them.

Unpack the artifact and run `sha256sum -c SHA256SUMS`. On Arch and Omarchy, install the package:

```bash
sudo pacman -U ./rill-reader-*.pkg.tar.zst
```

Elsewhere, run the AppImage:

```bash
chmod +x Rill-*.AppImage
./Rill-*.AppImage
```

The package uses Arch's own Qt, so install it on an up-to-date system. The AppImage bundles
Qt Quick, Qt SVG, WebEngine and SQLite. It targets Linux desktops with
glibc 2.39 or newer and Wayland or X11. Without FUSE, use
`APPIMAGE_EXTRACT_AND_RUN=1 ./Rill-*.AppImage`.

The jobs use the same `linux-amd64` runner and container engine. The first caches the
Ubuntu 24.04 builder by the hash of `scripts/appimage-builder.Containerfile`. The next
runs the test suite in it, packages Rill and checks OPML import, the command-line
queries and write commands, and offscreen startup with the packaged app. Another builds
`PKGBUILD` in a clean Arch container, where a dependency it does not declare fails the build,
and runs the same command-line checks on the installed package. The last job puts both
results together and uses them as a reader would: it installs the package in a fresh Arch
container, runs the AppImage in an Ubuntu one without Qt, and in each opens an article,
switches to Reader View, imports OPML and upgrades a library made by an older Rill, in a
window on a virtual X11 display. The set is uploaded only if every check passes. The
`unverified-*` artifacts are the job's inputs, not downloads. A tag build also produces a
workflow artifact. Publishing a release is a separate step.

To reproduce the downloads with rootless Podman, run this in a full clone (not a linked worktree)
without uncommitted changes:

```bash
podman build -t localhost/rill-appimage-builder - < scripts/appimage-builder.Containerfile
podman run --rm -v "$PWD:/work" localhost/rill-appimage-builder scripts/appimage.sh
scripts/arch-package.sh
scripts/collect-downloads.sh
scripts/verify-downloads.sh
```

The files are in `build/downloads/`. `scripts/verify-downloads.sh DIR SCREENSHOTS` checks an
unpacked artifact in `DIR` instead and saves pictures of the window. Each build also works
alone: the first two commands leave the AppImage in `build/appimage/dist/`, the third
leaves the package of the checked-out commit in `build/arch/dist/`.

### Windows 11 (x64)

Use a Visual Studio 2022 x64 Developer PowerShell with C++ tools, CMake 3.25+,
Ninja and a matching **MSVC** Qt 6.9+ desktop kit including Qt WebEngine, Qt
Positioning, Qt WebChannel, Qt SVG and Qt's test modules. From the repository root,
point these commands at that kit. Use a short build path and an empty staging directory.

```powershell
$qt = 'C:\Qt\6.9.3\msvc2022_64'
$env:PATH = "$qt\bin;$env:PATH"
cmake -S . -B build/verify -G Ninja -DCMAKE_BUILD_TYPE=Release -DRILL_BUILD_TESTS=ON "-DCMAKE_PREFIX_PATH=$qt"
cmake --build build/verify
ctest --test-dir build/verify --output-on-failure --no-tests=error
cmake --install build/verify --prefix "$PWD\build\stage"
```

When a test desktop lacks normal window composition, run the QML suite with
software rendering for that process only. Leave the staged app on its defaults.

```powershell
cmake -E env QT_QUICK_BACKEND=software QSG_RENDER_LOOP=basic ctest --test-dir build/verify -R '^tst_qml$' --output-on-failure --no-tests=error
```

Some kits lack `translations/catalogs.json` or the `Qt6SerialPort.dll` dependency
of `qtposition_nmea.dll`. The corresponding `windeployqt` warnings concern Qt
translations and a serial GPS receiver plugin. Rill uses neither. WebEngine
still needs its separate `qtwebengine_locales` directory.

The install step runs Qt's deployment tools. Copy the **whole** stage directory
to a clean Windows profile with the Visual C++ x64 runtime. Keep the Qt Quick and
WebEngine QML imports, SQLite driver, SVG plugins, QtWebEngineProcess, resources
and locales together. Test from a normal PowerShell without the Qt kit on PATH,
Qt plugin or import paths, or any WebEngine overrides. From the copied directory,
use a disposable library and a sample OPML file containing a local test feed.

```powershell
$db = Join-Path $env:TEMP "Rill $([guid]::NewGuid()).db"
.\bin\rill.exe --db $db --import .\sample.opml
.\bin\rill.exe --db $db status --json
Start-Process .\bin\rill.exe -ArgumentList "--db `"$db`""
.\bin\rill.exe --db $db status --json
.\bin\rill.exe --db $db refresh --json
```

Open an article, then its website in Rill. Launch the same database again to
raise the first window. Try another database in a second window. Windows uses
per-user named pipes and identifies an open library by its volume and file ID,
so a different path or `--socket` name still reaches the same writer. Exiting
or terminating the writer releases its locks.

Windows runs the Windows single-instance and credential tests. The Linux-only
CLI shell harness, Secret Service, browser extension and Omarchy bar integration
tests stay on Linux. The bar model runs everywhere. With Python installed,
Windows runs the WebDAV scenarios and convergence checks of the Read Later
prototype. The folder scenarios and folder-based device trials need POSIX
directory `fsync`.
The skipped-day test checks for the 2011 date-line change in Pacific/Apia
and reports a skip when the Windows time zone data lacks that transition.

### macOS

Install Xcode's command line tools (`xcode-select --install`) and the dependencies from Homebrew,
whose `qt` formula pulls in every module including Qt WebEngine (the Qt online installer works
too: pick the macOS kit with Qt SVG and Qt WebEngine, and point `CMAKE_PREFIX_PATH` at that kit instead):

```bash
brew install qt cmake ninja
make            # Release build: build-release/src/app/Rill.app
make run        # build and open it
make dmg        # build-release/Rill-<version>-<arch>.dmg, ready to drag into Applications
```

`make help` lists the targets (`make test` builds and runs the test suite; `make` works on Linux
too). The Makefile drives CMake with `-DCMAKE_PREFIX_PATH="$(brew --prefix)"`; set `QT_PREFIX` for
another Qt. `make dmg` copies the app, bundles Qt into the copy with `macdeployqt`, signs it
(`scripts/macos-sign.sh`, which re-signs the WebEngine helper with the entitlements Chromium needs)
and wraps it with an Applications shortcut. The DMG holds a build for this Mac's architecture.

By default the app is signed ad hoc, which runs on this Mac. On another Mac, Gatekeeper blocks a
downloaded ad-hoc app until you allow it (System Settings → Privacy & Security → Open Anyway, or
`xattr -dr com.apple.quarantine /Applications/Rill.app`). To distribute it, sign with your
Developer ID (`make dmg SIGN_IDENTITY="Developer ID Application: …"`, which adds the hardened
runtime), then notarise the DMG with `xcrun notarytool submit … --wait` and `xcrun stapler staple`.

The command-line flags below work on the bundle's executable, e.g.
`build-release/src/app/Rill.app/Contents/MacOS/Rill --add <url>`. Data lives in
`~/Library/Application Support/rill/`. Shortcuts written with `Ctrl` use `⌘` on macOS.

## Run

```bash
./build/src/app/rill
```

For read-only library queries without a display, see the [CLI reference](docs/cli.md). To show unread
stories in the Omarchy bar, see the [bar plugin](integrations/omarchy-bar/README.md). To save the current
browser tab to Read Later from Chromium, Chrome, Brave or Firefox on Linux, see [browser tabs](docs/browser.md).

Use `rill accounts` to find an account ID, then `rill export --account ID [FILE]` to write its
subscriptions as OPML. Omit `--account ID` to export Local. Omit `FILE` to print the OPML to
standard output, or add `--yes` to replace an existing file. As in Settings, FreshRSS and
Miniflux exports leave out the server address, account username and token, and any
`user:password@` in titles, feed addresses and site addresses. A key elsewhere in an address,
such as `?token=…`, stays. If Rill can't tell where the login details in an address end, that
feed is skipped with a notice. Local addresses are exported as you entered them. Read Later has no
subscriptions to export.

Useful flags:

- `--db <path>` — use a separate SQLite database and running instance. Settings and
  the icon cache are shared across databases.
- `--import <file.opml>` — import into the Local account and exit. On Linux this works
  without a display. An open instance handles the import and refreshes the new feeds.
- `--add <url>` — save a URL to Read Later; if Rill is already running, this is forwarded to
  the running instance instead of starting a second one.
- `--socket <path>` — override the single-instance socket path (a per-library name on Windows).
  On Linux and macOS, a path Qt cannot bind as a Unix
  socket (over 106 bytes on Linux or 102 on macOS, or one in a directory within 9 bytes of that)
  is reached through a short alias in `/tmp/rill-<uid>`, a directory only you own, so a deep
  `XDG_RUNTIME_DIR` still works. One process still writes each library: the instance that has it
  open holds `<database>.rill.lock` and records its socket in `<database>.rill.socket`, or keeps
  both in `/tmp/rill-<uid>` when others can write to the library's folder. Later launches and
  commands on that database reach it, whatever socket or environment they were started with. An older Rill does not take that lock, so restart a window started
  with `--socket` after upgrading. Rill run as another user, such as with `sudo`, does not reach
  your instance.
- `--width <px>` — set the initial window width (mainly a testing aid).

The full keyboard map is documented inside the app: press `?`, or open Settings (`Ctrl+,`) and
see the Shortcuts section.

### Settings file

Settings are stored in `rill.conf`, an INI file that only you can read. On Linux it lives in
`${XDG_CONFIG_HOME:-$HOME/.config}/rill/` and on macOS in `~/Library/Preferences/rill/`. All
databases share it. You can edit the file by hand while Rill is closed. A number outside its range
is clamped, a column width other than those listed reads as `0`, and a number Rill cannot read falls
back to the default.

| Key | Default | Values |
| --- | --- | --- |
| `sync/refreshIntervalMinutes` | `15` | 0–1440 minutes; `0` refreshes only on request |
| `sync/retentionDays` | `30` | 0–3650 days to keep read articles; `0` keeps them all |
| `reading/style` | `classic` on macOS, otherwise `editorial` | `editorial` for serif or `classic` for sans-serif. An existing `reading/font` key without a style keeps the classic fallback. |
| `reading/font` | empty | custom article font family. An empty value uses the selected style. |
| `reading/fontSize` | `17` | 10–40 px |
| `reading/lineHeight` | `160` | 120–200, percent of the font size (`160` is 1.6) |
| `reading/storyThumbnails` | `false` | opt in to remote story previews in the Mac list |
| `reading/measure` | `60` on macOS, otherwise `0` | `60`, `72` or `84` characters per line, `0` for the classic 680 px column, `-1` to fill the pane |
| `reading/remoteImages` | `true` | load remote images in feed and Reader text |
| `reading/offlineImages` | `false` | keep copies of Read Later pages' images for offline reading |
| `reading/offlineImageLimit` | `250` | storage for those copies: `100`, `250`, `500` or `1000` MB; any other value reads as `250` |
| `reading/bionic` | `false` | Bionic Reading |
| `ui/reduceMotion` | `false` | turn off animations |
| `filters/showHidden` | `false` | list articles that hide rules match |
| `ui/viewMode` | `1` | `0` All, `1` Unread, `2` Starred |
| `ui/accountsWidth` | `180` | 140–260 px |
| `ui/sidebarWidth` | `240` | 180–360 px |
| `ui/listWidth` | `320` | 260–480 px |
| `ui/sidebarCollapsed` | `false` | start with the sidebar collapsed |

An older Rill ignores the keys it does not know, such as `reading/lineHeight` and `reading/measure`,
and keeps them in the file.

### Pre-release databases

Local folders can be nested up to 64 levels. Existing names such as `Tech / Deep`
remain single folder names. OPML import and export preserve folder nesting.

Redirected feeds keep the address you chose for refresh and OPML export.
Rill stores a fingerprint of the last successful destination to detect duplicates
and sends conditional request headers only to the address that supplied them.

Choose Feed, Reader or Website in a feed’s context menu to set its default.
Website opens the live page automatically, including its remote resources,
even when images in feed and Reader text are blocked. Press Left or Escape
to close it. T and Right switch views without changing the default.

Rill upgrades compatible version 1, 2, 3, 4, 5, 6 and 7 databases to version 8 on first open.
Quit all running copies and back up your library first. Feeds set to always use
Reader View keep Reader as their default, and all other feeds use Feed. The
version 1 upgrade records which queued edits may already have reached the
server. Existing queued edits are treated as potentially sent so undo can
correct them on the next sync. Version 4 adds rules that hide articles; an
upgraded library starts with none, so every article stays visible. Version 5
adds an index that keeps every page of All Articles and Today quick in large
libraries, and the pages of an account or folder with many recent articles; it
changes no articles, flags or queued edits. Version 6 adds Read Later tags and
gives every saved link a lasting ID; an upgraded library starts with no tags and
changes no articles, flags or queued edits. Version 7 adds highlights and notes on
saved articles; an upgraded library starts with none and changes nothing else.
Version 8 adds what Read Later sync between devices keeps beside the library; sync
stays off and the upgrade changes no articles, tags, highlights or flags.
The query commands also read version 4, 5, 6 and 7 libraries (version 4 more slowly),
so they keep working while an older Rill
window is still open after a package upgrade. Quit that window and open Rill once
to upgrade. Failed upgrades roll back. Earlier builds cannot open a version 8
database: their window reports an incompatible development database, and their
`rill` query commands report one created by a newer version. Use this build, or
restore the backup you made before upgrading as described below.

When this build can't open a library, a window says why and names the file. It
leaves incompatible and newer libraries intact. Use a fresh path with
`--db` to try this build. You can export
subscriptions as OPML from the original build and import them into the new
database. OPML does not include articles, read status or stars.

Before upgrading, quit Rill and privately back up `rill.db` together with any
`rill.db-wal` and `rill.db-shm` files. The default directory on Linux is
`${XDG_DATA_HOME:-$HOME/.local/share}/rill/`. If you use `--db`, back up that file
and its matching companions instead. The database can contain account tokens.

If you need to restore the previous version, quit Rill, move the current database
and its companion files aside, and copy the complete backup set back to its
original location. Start the previous Rill version with that database. Changes
made after the backup will remain in the files you set aside.

## Testing

```bash
ctest --test-dir build --output-on-failure
```

This runs the core, app, and QML test suites (QML tests are labelled `qml`; the WebEngine
snapshot test is labelled `webengine`; the tests that drive real browsers are labelled `browser` and skip
when the browser is missing).

Use the [desktop verification guide](docs/desktop-ui-verification.md) to run
`cmake --build build --target check_desktop` in an isolated session, capture the
same synthetic library on each platform and check a restart. The
[motion checklist](docs/MOTION-CHECKLIST.md) covers transitions and reduced motion.
`docs/article-paging.md` describes how to benchmark article paging and records
the results.

Omarchy’s app preview can capture a clean window with a temporary database, settings
and icon cache. For example, to inspect Settings with a light theme, run

```bash
omarchy agent look app --theme catppuccin-latte --keys 'Ctrl+,' -- ./build/src/app/rill
```

## Contributing

Report problems and send patches through [GitHub](https://github.com/zainouhq/rill). See
[CONTRIBUTING.md](CONTRIBUTING.md) for how a change gets in and how to build and test one.

## License

Rill and its original SVG controls are MIT licensed (`LICENSE`). It bundles Mozilla's Readability.js, which is Apache-2.0
(`third_party/readability/LICENSE.md`). The Arch package installs both licenses under
`/usr/share/licenses/rill-reader/`.

## Design docs

- `docs/superpowers/specs/` — the product/design spec Rill is built against.
- `docs/superpowers/plans/` — the phased implementation plans (core, then UI) tracking the
  work that produced this codebase.
