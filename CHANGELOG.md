# Changes in Rill

## 0.1.1

- **Rill for Windows 11.** The installer sets Rill up for your user, without administrator rights, and adds it to the Start menu. New versions install themselves, as on Linux and macOS. To remove Rill, use **Settings → Apps**. Your library stays.

### Good to know

- **Windows:** the installer needs Windows 11 on x64 and is not signed. If Windows warns about it, choose **More info** and then **Run anyway**. Where Smart App Control is on, Windows blocks it, but you can [build Rill from source](docs/building.md#windows-11-x64).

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
- **macOS:** the app needs macOS 14.4 or newer and runs on Apple silicon and Intel. It is signed by Zainou s. r. o. and notarized by Apple. The browser extension works only on Linux.
- **Windows:** there is no download yet. You can [build Rill from source](docs/building.md#windows-11-x64).
