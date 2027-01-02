# Changes in Rill

## 0.1.10

- **Mark all as read with a click.** A check mark beside Search marks everything in the open feed, folder or search as read.
- **No more marking everything by accident.** The check mark, the `A` key and the Mac menu now always ask first and say how many articles they will mark. `Enter` confirms and `Esc` cancels. Until now, `A` marked up to 50 articles without asking.
- **Scroll an article from around it.** The wheel and the trackpad now also scroll an article over its title and, on the Mac, in the empty margins beside the text.
- **No crash after `Space` on a web page.** Rill could crash when you pressed `Space` on an article's web page and closed the page right away.

### Good to know

- **The Mac download for both processors is gone.** Choose the one for Apple silicon or the one for Intel. If you have the `universal` one installed, Rill switches to the right one when it updates. Only Rill 0.1.0 can't do that, so download this version by hand.
- **The Windows installer is unsigned.** Windows may show a warning. Smart App Control blocks installation when enabled.

## 0.1.9

- **Notifications on the Mac.** Choose **Notify about new articles** in the menu of a feed or folder, or add **Notify** to a rule. macOS then asks whether Rill may notify you. Rill announces new articles while it is open, and a click on a notification opens its article.
- **A full menu bar on the Mac.** The menus at the top of the screen now hold Rill's commands and show their keys, so you can find one without knowing its key.
- **`⌘M` and `⌘W` on the Mac.** `⌘M` minimizes the window. `⌘W` closes Settings if it is open, and otherwise the window.
- **The feed list stays still.** It no longer jumps or flashes when a feed you have finished reading leaves it.
- **No passwords in saved links.** If the address of a page you save to Read Later contains a user name and password, Rill uses them to fetch the page but no longer stores them.
- **Story thumbnails load only from public addresses.** Rill skips images in your local network, unless they come from the feed's own server or through your Miniflux server.

### Good to know

- **On the Mac, moving a feed or folder is now `⇧⌘M`.** It was `⌘M` before.
- **Links that Rill 0.1.8 or older saved with a password keep it.** To get rid of it, delete the page and save it again. Its tags, highlights and notes go with it.
- **The Windows installer is unsigned.** Windows may show a warning. Smart App Control blocks installation when enabled.

## 0.1.8

- **Rules that do the work for you.** A rule can now mark new articles as read, star them or save them to Read Later, as well as hide articles. It can look at the author, text and link too, and apply everywhere or only in one account, folder or feed. The editor in **Settings → Rules** shows which articles match before you save.
- **Notifications on Linux.** Choose **Notify about new articles** in the menu of a feed or folder, or add **Notify** to a rule. Rill announces new articles while it is open, and a click on a notification opens its article.
- **YouTube videos play in the article.** Click the player at the top of the article to watch, also in full screen. If the owner allows a video only on YouTube, a button opens it in your browser.
- **Subscribe to a YouTube channel by its address.** Paste the address of the channel's page, such as `youtube.com/@name`, and Rill finds its feed.
- **See what's new.** From this version on, Rill shows what an update changes before you install it, and offers the same list once afterwards. You can open it at any time in **Settings → General → What's new**.
- **A smaller AppImage.** The download for other Linux systems is about 26 MB smaller.

### Good to know

- **Your library is upgraded when you first open this version.** Rill 0.1.7 and older can't open it afterwards.
- **The Windows installer is unsigned.** Windows may show a warning. Smart App Control blocks installation when enabled.

## 0.1.7

- **Search Settings.** Open Settings with `Ctrl+,` (`⌘,` on the Mac). Press `/` and type a few letters, then press `Enter` to jump to a match. Related settings are grouped together, and the reader toolbar stays out of the way.
- **See how your articles will look.** General shows a sample of the list as you change its density. Reading previews your font and spacing on a short passage. Your place in the article stays the same.
- **Keep read articles as long as you like.** Choose **Forever** under **General → Keep read articles** to turn off automatic removal.
- **A fresh start when switching feeds.** Choosing a different feed, folder or account closes the previous article. Choosing the same one again keeps it open.

### Good to know

- **The Windows installer is unsigned.** Windows may show a warning. Smart App Control blocks installation when enabled.

## 0.1.6

- **Rill for Windows.** There is now an installer for Windows 11 on x64. It needs no administrator, and Rill then updates itself.

On Linux and macOS, Rill works as in 0.1.5.

### Good to know

- **The installer isn't signed yet, so Windows warns about it.** Choose **More info**, then **Run anyway**. If Smart App Control is on, Windows blocks the installer and Rill can't be installed for now.

## 0.1.5

- **A stop between feeds.** After the last article of a feed, `J` stops at the next feed and shows how many unread articles wait there. Nothing is marked read until you press `J` again. Folders now lead on to the next folder in the same way.
- **Fewer stops for Tab.** `Tab` goes from pane to pane and stops once at each row of buttons, where `←` and `→` choose one. `Esc` returns to the pane.
- **A quieter window.** The line that marks the pane in use appears only when you move there with the keys.
- **Updates with the system on Omarchy and Arch Linux.** Add [Rill's own repository](README.md#omarchy-and-arch-linux) once, and `omarchy update` or `pacman -Syu` brings new versions.
- **No black article on Omarchy.** The article no longer turns black when you come back from another workspace.
- **Steadier window on the Mac.** The panes follow the window while you resize it, and an article or web page no longer shows a black box when the window first grows. A slow double-click on the toolbar no longer keeps the window from shrinking again.
- **Two sites open again on the Mac.** Zive.cz and Mobilmania.cz, which answered with error 520, load again.

## 0.1.4

Version 0.1.3 was tagged but never offered for download. Its changes are here.

- **YouTube videos with their picture and description.** A video in a channel's feed opens with its picture, the whole description and working links. So do entries of other feeds that carry only a picture and a description. Videos you already have are filled in when their channel next publishes something, as long as they are still in its feed.
- **More in the Mac menu.** The Rill menu now has About Rill, Check for Updates and Settings (`⌘,`).
- **Double-click the toolbar on the Mac.** The window fills the screen, zooms or minimizes, whichever you chose in **System Settings → Desktop & Dock**.
- **Steady memory use.** A feed with an oversized base address no longer takes far more memory than its size.

## 0.1.2

- **A cleaner reading window.** The toolbar has fewer borders, and dividers between panes appear when you point at them. On the Mac, the toolbar shares a row with the window controls.
- **Search in the same place on every desktop.** Click the magnifying glass above the article list or press `/` to search. Press `Esc` to return to the list.
- **Simpler filters.** Only the selected filter shows its name. The buttons stay in place as you switch between Starred, Unread and All.
- **Instant unread counts.** The number changes without animation and disappears as soon as you read the last unread article.

## 0.1.1

- **Read stories fade to gray.** The blue dot is gone. All text in a read row turns gray instead, in a shade that stays readable in every theme.
- **A calmer unread count.** Only the digits that change move, and quick changes go straight to the latest number.
- **Smaller on the Mac.** There are now separate downloads for Apple silicon and Intel. Installed, Rill takes about half the space it did.

### Good to know

- **macOS:** Rill 0.1.0 updates itself to the version for both processors, which is a little smaller than before. The update after this one brings the small version for your Mac. To have it now, download it and replace Rill in Applications. Your library stays.
- **Windows:** there is no download yet. You can [build Rill from source](docs/building.md#windows-11-x64) or [make the installer](docs/building.md#windows-download).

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
