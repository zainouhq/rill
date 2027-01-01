# Building and testing Rill

To install Rill on Arch or Omarchy, run `makepkg -si` in the checkout. It builds a Release binary and installs `rill`,
its desktop entry, icons and AppStream metadata under `/usr`. This page is for developing Rill, for other systems and
for reproducing the downloads.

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
./build/src/app/rill --db /tmp/rill-dev.db
```

The `--db` option keeps the build away from your own library. Without it, the build opens the same library as an
installed Rill. The two share settings and the icon cache either way.

The CLI tests on Linux and macOS use Python 3 with its standard SQLite module.

Run `scripts/check.sh [build-dir]` to validate packaging metadata, configure, build and run
the tests. On Arch the checks also need `desktop-file-utils`, `appstream` and `libxml2`.
Rill bundles its interface icons as SVGs. No icon font is required.

## AppImage for other Linux systems

With rootless Podman, run this in a full clone (not a linked worktree) without uncommitted changes:

```bash
podman build -t localhost/rill-appimage-builder - < scripts/appimage-builder.Containerfile
podman run --rm -v "$PWD:/work" localhost/rill-appimage-builder scripts/appimage.sh
```

The AppImage is then in `build/appimage/dist/`. Make it executable and run it:

```bash
chmod +x build/appimage/dist/Rill-*.AppImage
./build/appimage/dist/Rill-*.AppImage
```

It needs an x86_64 Linux desktop with glibc 2.39 or newer and Wayland or X11. Without FUSE, start it with
`APPIMAGE_EXTRACT_AND_RUN=1` in front.

## Linux downloads (x86_64)

Forgejo runs **Linux downloads** on pushes to `master`, tags matching `v*`, and manual runs
from Actions. Its `Rill-linux-x86_64` artifact holds one set of files, all built from the run's commit:

- `rill-reader-<version>-1-x86_64.pkg.tar.zst`, the Arch package. Its version names the commit.
- `Rill-<version>-x86_64.AppImage`, for other distributions.
- `Rill-<version>-x86_64-from-<older>.patch`, once a version is published. The AppImage of that version
  downloads it to [update itself](settings-and-data.md#updates).
- `LICENSE-*.txt`, the licenses of Rill, Readability.js, and Qt, xcb-util-cursor, zstd and Monocypher inside
  the AppImage.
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

The package uses Arch's own Qt, so install it on an up-to-date system. It is built against Omarchy's stable channel,
which gets Qt after Arch, because Rill does not start with an older Qt than it was built with. The AppImage bundles
Qt Quick, Qt SVG, WebEngine and SQLite, without WebEngine's developer tools and translations or the Qt Quick
Controls styles that Rill never uses. It targets Linux desktops with
glibc 2.39 or newer and Wayland or X11. Without FUSE, use
`APPIMAGE_EXTRACT_AND_RUN=1 ./Rill-*.AppImage`.

The jobs use the same `linux-amd64` runner and container engine. The first caches the
Ubuntu 24.04 builder by the hash of `scripts/appimage-builder.Containerfile`. The next
runs the test suite in it, packages Rill and checks OPML import, the command-line
queries and write commands, and offscreen startup with the packaged app. Another builds
`PKGBUILD` in a clean Arch container, where a dependency it does not declare fails the build,
installs and updates it from a signed pacman repository made for the test, and runs the same command-line checks on
the installed package. The last job puts both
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

### Updates

Only the AppImage, the macOS download and the Windows download update themselves. They set
`-DRILL_UPDATES=ON`, which makes CMake download zstd and Monocypher and also builds the update tests and the
tool that makes the patches. Windows has no patches and always downloads the whole installer. After a change in
`src/app/update/`, update real packages from one version to the next:

- Linux: `scripts/test-update.sh`, in the AppImage builder after `scripts/appimage.sh`
- macOS: `scripts/test-update-macos.sh`
- Windows: `scripts/test-update-windows.ps1`, after `scripts/windows-release.ps1`

All use a key of their own and never contact the real server.

## Windows 11 (x64)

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
to where you want to keep it, and start Rill with `bin\rill.exe` in it.

To check a build before giving it to others, copy the stage directory to a clean
Windows profile with the Visual C++ x64 runtime. Keep the Qt Quick and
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

Windows runs the Windows single-instance and credential tests. The CLI
shell harness runs on Linux and macOS. The Secret Service, browser extension
and Omarchy bar integration tests stay on Linux. The bar model runs everywhere. With Python installed,
Windows runs the WebDAV scenarios and convergence checks of the Read Later
prototype. The folder scenarios and folder-based device trials need POSIX
directory `fsync`.
The skipped-day test checks for the 2011 date-line change in Pacific/Apia
and reports a skip when the Windows time zone data lacks that transition.

### Windows download

`scripts/windows-release.ps1` builds the installer for other people. It needs Visual Studio 2022 with its C++ and
CMake tools, and `scripts/windows-tools.ps1` puts Qt's own kit and NSIS in `%LOCALAPPDATA%\rill-windows-tools`. The script runs the tests, which open windows and take the keyboard, installs
the finished download beside any Rill you have, tries it and removes it again. The result is in
`build\windows\dist`.

```powershell
powershell -ExecutionPolicy Bypass -File scripts\windows-release.ps1
```

The installer brings Qt and the C++ runtime and needs no administrator. It puts Rill in
`%LOCALAPPDATA%\Programs\Rill`. To sign the programs and the installer, set `RILL_WINDOWS_SIGN` to a command
that signs the file whose path follows it. Without it they are unsigned, and SmartScreen warns about the download.

## macOS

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
and wraps it with an Applications shortcut. This DMG is for your own Mac. It's signed ad hoc, and
with Homebrew's Qt it runs only on the same processor and about the same macOS version.

### macOS download

`scripts/macos-release.sh` builds the DMGs for other people: one for Apple silicon and one for Intel. It
uses Qt's own macOS kit and OpenSSL, which `scripts/macos-qt.sh` puts in `~/Library/Caches/rill-macos-qt`, so the
app runs from macOS 14.4 on. `scripts/macos-slim.sh` leaves out the parts of Qt that Rill never uses and the code for
the other processor. That takes the app from about 800 MB to 330 MB on Apple silicon. It signs the app with a
Developer ID and the hardened runtime, has Apple notarize each app and DMG, and then checks the finished apps.
Before that it runs the tests with the same Qt, except the QML tests, which open windows on the Mac's screen.

It starts only the app for this Mac's own processor. For the other one it checks the signature, the notarization, and
the processor, the oldest macOS and the libraries of every program in it. So a build on Apple silicon does not show
that the Intel app starts. Rosetta could start it, but macOS then warns the person at the Mac that Rill will not open
in macOS 28. To try it anyway, for example after a Qt update, install Rosetta and open the app from the Intel DMG.
An installed copy updates itself only to a version that can print its version number on that Mac. That does not show that
the window or the browser engine works.

Apart from Xcode, CMake and Ninja the script needs two items in your keychain:

- a **Developer ID Application** certificate with its private key
- App Store Connect credentials, saved with `xcrun notarytool store-credentials PROFILE`

```bash
SIGN_IDENTITY="Developer ID Application: …" NOTARY_PROFILE=PROFILE scripts/macos-release.sh
```

The DMGs are then in `build/macos/dist/`, each with a small patch from the published version if there is one. Apple usually answers within minutes, but can take longer.

The [command-line options](settings-and-data.md#options) work on the bundle's executable, e.g.
`build-release/src/app/Rill.app/Contents/MacOS/Rill --add <url>`. Data lives in
`~/Library/Application Support/rill/`. Shortcuts written with `Ctrl` use `⌘` on macOS.

## Testing

```bash
ctest --test-dir build --output-on-failure
```

This runs the core, app, and QML test suites (QML tests are labelled `qml`; the WebEngine
snapshot test is labelled `webengine`; the tests that drive real browsers are labelled `browser` and skip
when the browser is missing).

Use the [desktop verification guide](desktop-ui-verification.md) to run
`cmake --build build --target check_desktop` in an isolated session, capture the
same synthetic library on each platform and check a restart. The
[motion checklist](MOTION-CHECKLIST.md) covers transitions and reduced motion.
[Article paging](article-paging.md) describes how to benchmark article paging and records
the results.
[How rules work](filter-rules.md) covers rules that hide articles or act on new ones, and what they cost.

Omarchy’s app preview can capture a clean window with a temporary database, settings
and icon cache. For example, to inspect Settings with a light theme, run

```bash
omarchy agent look app --theme catppuccin-latte --keys 'Ctrl+,' -- ./build/src/app/rill
```

[The README's pictures](media/README.md) are taken in a container and can be repeated with one command.
