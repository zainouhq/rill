# Rill

Rill is a fast, keyboard-first RSS reader for Omarchy Linux, built with C++20 and Qt 6
(Qt Quick / QML). It reads local feeds today, with FreshRSS sync and a Read Later account
planned. The UI follows the Omarchy/Hyprland look — colors, fonts and motion curves are
pulled from the running theme.

## Build

Requires Qt 6.8+ (Core, Network, Sql, Gui, Quick, QuickControls2, QuickTest, Test,
WebEngineCore, WebEngineQuick) and CMake 3.25+.

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build
```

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

## Design docs

- `docs/superpowers/specs/` — the product/design spec Rill is built against.
- `docs/superpowers/plans/` — the phased implementation plans (core, then UI) tracking the
  work that produced this codebase.
