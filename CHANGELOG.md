# Changes in Rill

## 0.1.0

The first release.

- **Read from the keyboard.** `J` and `K` move through the articles, `Space` pages on to the next unread one, `T` shows the full article without the rest of the page, and `→` opens its web page inside Rill. Press `?` for every key.
- **Feeds from anywhere.** Rill fetches feeds itself and syncs with several FreshRSS and Miniflux accounts. Import the list of another reader with OPML.
- **Read Later.** `L` saves an article and `Ctrl+L` any page, with its text for reading offline. Add tags, highlights and notes. Sync between computers through a WebDAV folder of your own.
- **Search and scripts.** Search the full text of your library, or read and change it from the command line.
- **Looks like your desktop.** On Omarchy, Rill follows your colors, fonts and text size.
- **Stays up to date.** The AppImage and the macOS app download new versions themselves, usually only the few megabytes that changed, and install only what Zainou signed. Turn this off in **Settings → General**.

### Good to know

- **Linux:** the AppImage needs x86-64, glibc 2.39 or newer, as in Ubuntu 24.04, and Wayland or X11. On Omarchy and Arch Linux, install the package, which updates when you install the next one.
- **macOS:** the app needs macOS 14.4 or newer and runs on Apple silicon and Intel. It is signed by Zainou s. r. o. and notarized by Apple. It is newer than the Linux version and not yet fully checked by hand. The browser extension works only on Linux.
- **Windows:** there is no download yet. You can [build Rill from source](docs/building.md#windows-11-x64).
