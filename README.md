# Rill

[Rill](https://rill.zainou.com/) is an RSS reader for Linux, macOS and Windows that you use from the keyboard. It
fetches feeds itself, syncs with FreshRSS and Miniflux, which are feed servers you can run yourself, and saves pages to
read later. On [Omarchy](https://omarchy.org) it follows your colors, fonts and text size, and on macOS the light or dark
appearance.

![Rill in a dark theme: accounts and feeds on the left, the article list in the middle and an open article on the right.](docs/media/dark.webp)

## Install

Download Rill from [downloads.zainou.com](https://downloads.zainou.com/rill/). The [changelog](CHANGELOG.md) says
what is new.

| System | How to install | Good to know |
| --- | --- | --- |
| Omarchy, Arch Linux | [Add Rill's repository](#omarchy-and-arch-linux) | Rill then updates with the system |
| Other Linux, x86_64 | Download the AppImage, make it executable with `chmod +x` and run it | It needs glibc 2.39 or newer, as in Ubuntu 24.04, and Wayland or X11. It [updates itself](docs/settings-and-data.md#updates) |
| macOS 14.4 or newer | Open the DMG and drag Rill to Applications | `arm64` is for Apple silicon, `x86_64` for Intel and `universal` for both. Notarized by Apple. It [updates itself](docs/settings-and-data.md#updates) |
| Windows 11, x64 | Download the installer and open it. It needs no administrator | The installer isn't signed yet, so [Windows warns about it](#windows). It [updates itself](docs/settings-and-data.md#updates) |

### Omarchy and Arch Linux

Update the system first, on Omarchy with `omarchy update`. Then trust the key that signs Rill's packages, add the
repository and install Rill. Copy all of it at once: it stops at the first command that fails.

```bash
curl -fsSLO https://downloads.zainou.com/rill/latest/rill-package-key.asc &&
sudo pacman-key --add rill-package-key.asc &&
sudo pacman-key --lsign-key D76CDCA5FA787BB7F49402995969E5AC13789B67 &&
printf '[rill]\nSigLevel = Required\nServer = https://downloads.zainou.com/rill/latest\n' |
    sudo tee /etc/pacman.d/rill.conf &&
{ grep -qxF 'Include = /etc/pacman.d/rill.conf' /etc/pacman.conf ||
    echo 'Include = /etc/pacman.d/rill.conf' | sudo tee -a /etc/pacman.conf; } &&
sudo pacman -Sy rill-reader
```

If only the last command fails, the repository is already added, and system updates fail with it too. Try again later, or
remove the repository as described below.

Omarchy writes a new `pacman.conf` when you change its channel. Once Rill is installed, this hook adds the repository
again:

```bash
mkdir -p ~/.config/omarchy/hooks/pre-refresh-pacman.d
cat > ~/.config/omarchy/hooks/pre-refresh-pacman.d/rill <<'END'
grep -qxF 'Include = /etc/pacman.d/rill.conf' /etc/pacman.conf ||
    echo 'Include = /etc/pacman.d/rill.conf' | sudo tee -a /etc/pacman.conf >/dev/null
END
```

On Omarchy, open Rill from the menu (`Super+Space`, then type Rill), or run `rill` in a terminal.
`sudo pacman -R rill-reader` removes the package and keeps your library. To remove the repository too, delete its
`Include` line from `/etc/pacman.conf`, `/etc/pacman.d/rill.conf` and the hook. To stop trusting its key, run
`sudo pacman-key --delete D76CDCA5FA787BB7F49402995969E5AC13789B67`.

To build the package from the newest source instead:

```bash
git clone https://git.zainou.com/peter/rill && cd rill
makepkg -si
```

To update that build, run this in the same folder. The first command undoes the version number that `makepkg` writes
into `PKGBUILD`.

```bash
git restore PKGBUILD && git pull && makepkg -si
```

### Windows

The installer isn't signed yet, so Windows warns about it when you open it. Choose **More info**, then
**Run anyway**. To check the download first, compare it with its
[checksum](https://downloads.zainou.com/rill/latest/SHA256SUMS).

If Smart App Control is on, Windows blocks the installer and offers no way past it, so Rill can't be installed for now.
**Windows Security → App & browser control** shows whether it is on.

## First steps

1. Press `Ctrl+N`, paste the address of a website or feed and press `Enter`. If you have a list of feeds from another
   reader, choose **Import OPML** instead, on the first screen or in Settings (`Ctrl+,`) → Import & export.
2. Press `J` to open the next article and `K` for the previous one.
3. Press `?` to see every key.

If you already use FreshRSS or Miniflux, choose **Connect account** on the first screen.

## The main keys

| Key | What it does |
| --- | --- |
| `J` / `K` | Next / previous article |
| `←` / `→` | Move between the panes. `→` on an article opens its web page inside Rill, and `←` closes it |
| `Space` | Page down, then on to the next unread article |
| `T` | Reader View: the full article without the rest of the page |
| `L` | Save the article to Read Later |
| `S` | Star |
| `B` | Open in the browser and keep reading in Rill |
| `V` | Open in the browser |
| `A` | Mark all as read. `Ctrl+Z` undoes it |
| `/` | Search |
| `Ctrl+N` | Add a feed |
| `Ctrl+,` | Settings |
| `?` | All the keys |

On macOS, press `⌘` where this page says `Ctrl`. `B` keeps you in Rill on macOS and Hyprland;
[Browser](docs/using-rill.md#browser) has the details.

![Recording of Rill, with each key named below the picture: J and K move through the articles, T shows the full article, the right arrow opens its web page and the left arrow closes it, L saves it to Read Later, B opens it in the browser behind Rill, and J goes on to the next article.](docs/media/workflow.webp)

The recording takes half a minute and repeats. [The same steps in words](docs/media/README.md#the-recording-step-by-step).

## Read Later

`L` saves the article you are reading, and `Ctrl+L` saves any page by its address. Rill keeps the page's text on your
computer, so you can read it without a connection. If it cannot get the text, it saves the link and says so. You can
tag saved articles, highlight passages and add notes. On Linux, a [browser extension](docs/browser.md) saves the tab
you are looking at.

Read Later stays on this computer unless you [sync it](docs/read-later-sync.md) through a WebDAV folder of your own.

## Several accounts

Feeds you add to **Local** need no server. Beside them you can connect several FreshRSS and Miniflux accounts, for
example one at home and one you share with a club. Each keeps its own feeds and categories, and what you have read and
starred syncs with its server. Press `U` to choose one account or see all of them together.
[Accounts](docs/accounts.md) explains how to connect one.

![Rill in a light theme with an article in Reader View. The sidebar lists local feeds, Read Later and two FreshRSS accounts, FreshRSS Home and FreshRSS Club.](docs/media/light.webp)

## In a narrow window

Rill shows one pane at a time when there is little room, with the same keys. `Esc` goes back to the list, and `Enter`
opens the selected article again.

![Two views of Rill in a narrow window: the article list, and an article filling the window.](docs/media/narrow.webp)

## Documentation

- [Using Rill](docs/using-rill.md): feeds and folders, OPML, hiding articles, web pages, tags, highlights, offline
  images, and fonts and text size
- [Accounts](docs/accounts.md): FreshRSS and Miniflux, and [Read Later sync](docs/read-later-sync.md) between computers
- [Options, settings and data](docs/settings-and-data.md): launch options, the settings file, backups and upgrades
- [Command line](docs/cli.md): read and change the library from scripts
- [Browser extension](docs/browser.md) and [Omarchy bar plugin](integrations/omarchy-bar/README.md)
- [Building and testing](docs/building.md): every system, and how the Linux downloads are made
- [Pictures and recording](docs/media/README.md): what they show and how to retake them

## Contributing

Report problems and send patches through [GitHub](https://github.com/zainouhq/rill). See
[CONTRIBUTING.md](CONTRIBUTING.md) for how a change gets in and how to build and test one.

Rill is written in C++20 with Qt 6 (Qt Quick / QML). Its [product and design spec](docs/superpowers/specs/) and
[implementation plans](docs/superpowers/plans/), core first and then the UI, are in the repository.

## License

Rill and its original SVG controls are [MIT licensed](LICENSE). It bundles Mozilla's Readability.js, which is
[Apache-2.0](third_party/readability/LICENSE.md). The Arch package installs both licenses under
`/usr/share/licenses/rill-reader/`.
