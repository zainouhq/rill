# Rill

Rill is a fast, keyboard-first RSS reader for Omarchy Linux, built with C++20 and Qt 6
(Qt Quick / QML). It reads local feeds, syncs with FreshRSS, and ships a Read Later
account. The UI follows the Omarchy/Hyprland look — colors, fonts and motion curves are
pulled from the running theme. It also builds and runs on macOS (see below), where it falls back
to the system's light/dark appearance and fonts.

## Install (Arch / Omarchy)

```bash
git clone https://github.com/zainou/rill && cd rill
makepkg -si
```

This builds a Release binary from the checkout and installs `rill`, its desktop entry, icons
and AppStream metadata under `/usr`. Launch it from the Omarchy menu (Super+Space → Rill) or run
`rill`. `rill <file.opml>` imports subscriptions; `rill <url>` saves a page to Read Later;
`rill feed://example.com/feed.xml` (or a `feed:` link opened from the browser, which the desktop
entry registers Rill for) subscribes to the feed.

## FreshRSS

Open Settings (`Ctrl+,`) → Accounts → "Add account…" under FreshRSS. Rill uses the Google
Reader compatible API: enable it in FreshRSS under Settings → Authentication and set an API
password. Rill stores only the auth token it receives at sign-in, never the password. When a
token stops working, a banner offers "Sign in again"; queued read/star changes are pushed on
the next successful sync.

## Build

Requires Qt 6.8+ (Core, Network, Sql, Gui, Quick, QuickControls2, WebEngineCore,
WebEngineQuick) and CMake 3.25+. The tests also need Qt's QuickTest and Test modules; they are
built by default, and `-DRILL_BUILD_TESTS=OFF` skips them. To install runtime and build
dependencies on Arch, run:

```bash
sudo pacman -S qt6-base qt6-declarative qt6-webengine qt6-svg cmake ninja librsvg
```

Then configure and build:

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build
```

Alternatively, run `scripts/check.sh [build-dir]` to validate packaging metadata,
configure, build, and run tests.

### macOS

Install Xcode's command line tools (`xcode-select --install`) and the dependencies from Homebrew,
whose `qt` formula pulls in every module including Qt WebEngine (the Qt online installer works
too: pick the macOS kit plus Qt WebEngine, and point `CMAKE_PREFIX_PATH` at that kit instead):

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
`~/Library/Application Support/rill/`. The interface's icons are Nerd Font glyphs, so install one
(`brew install --cask font-jetbrains-mono-nerd-font`); without it Rill uses the system's
monospace font and the icons show as boxes. Shortcuts written with `Ctrl` use `⌘` on macOS.

## Run

```bash
./build/src/app/rill
```

Useful flags:

- `--db <path>` — use a specific SQLite database file instead of the default app-data location.
- `--import <file.opml>` — import an OPML file into the Local account and exit.
- `--add <url>` — save a URL to Read Later; if Rill is already running, this is forwarded to
  the running instance instead of starting a second one.
- `--socket <path>` — override the single-instance socket path.
- `--width <px>` — set the initial window width (mainly a testing aid).

The full keyboard map is documented inside the app: open Settings (`Ctrl+,`) and see the
Shortcuts section.

## Testing

```bash
ctest --test-dir build --output-on-failure
```

This runs the core, app, and QML test suites (QML tests are labelled `qml`; the WebEngine
snapshot test is labelled `webengine`). For manual verification of motion and interaction
details that automated tests don't cover, see `docs/MOTION-CHECKLIST.md`.

## License

Rill is MIT licensed (`LICENSE`). It bundles Mozilla's Readability.js, which is Apache-2.0
(`third_party/readability/LICENSE.md`); both licences are installed under
`/usr/share/licenses/rill/`.

## Design docs

- `docs/superpowers/specs/` — the product/design spec Rill is built against.
- `docs/superpowers/plans/` — the phased implementation plans (core, then UI) tracking the
  work that produced this codebase.
