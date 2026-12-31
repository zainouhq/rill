# Options, settings and data

Replace `rill` in these commands with the program you run: `./build/src/app/rill` for a build of your own, or
`./Rill-*.AppImage`. On macOS that is `Rill.app/Contents/MacOS/Rill` and on Windows `bin\rill.exe`, where you
[built or staged them](building.md).

To read or change the library from scripts, without a display, see the [command-line reference](cli.md).

## Export from the command line

Use `rill accounts` to find an account ID, then `rill export --account ID [FILE]` to write its
subscriptions as OPML. Omit `--account ID` to export Local. Omit `FILE` to print the OPML to
standard output, or add `--yes` to replace an existing file. As in Settings, FreshRSS and
Miniflux exports leave out the server address, account username and token, and any
`user:password@` in titles, feed addresses and site addresses. A key elsewhere in an address,
such as `?token=…`, stays. If Rill can't tell where the login details in an address end, that
feed is skipped with a notice. Local addresses are exported as you entered them. Read Later has no
subscriptions to export: `rill export --read-later [FILE]` writes its links, tags, highlights and notes
[as JSON](cli.md#read-later-export-version-1) instead, as does Settings → Import & export → **Export Read
Later**.

## Options

`rill <file.opml>` imports subscriptions; `rill <url>` saves a page to Read Later;
`rill feed://example.com/feed.xml` (or a `feed:` link opened from the browser, which the desktop
entry registers Rill for) subscribes to the feed. If a FreshRSS or Miniflux account can also receive it,
Rill fills in the address and waits for you to choose the account.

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

## Updates

The AppImage, the macOS download and the Windows download update themselves. Shortly after it starts and then
once a day, Rill asks downloads.zainou.com for the newest version. It downloads a newer one in the background, on
Linux and macOS usually only the few megabytes that changed, and checks that Zainou signed it. **Restart to
update** in the window or in Settings → General opens it. Without a restart, the next start does. Your library,
accounts and settings stay as they are.

**What's new** beside the offer shows the changes in every version after yours. After an update, Rill offers them once
more. Settings → General → **What's new** has them at any time, also in a package and without internet.

Turn off **Automatic updates** in Settings → General to have Rill look only when you choose **Check for
updates**. If Rill can't write to the folder it is in, it says so and offers the download page. It does the same if
a version can't be installed, and tries that version again after a week or when you choose **Check for updates**.
On macOS and Windows, an update waits until the last window closes if you have several libraries open.

On Windows, if a file of Rill is in use as it closes, the old version stays and the update is tried again the next
time. If Rill ever does not open after an update, run the installer again.

To remove Rill from Windows, use **Settings → Apps**. Your library, accounts and settings stay.

A package updates with your system, and a build of your own when you rebuild it. Neither has **Automatic updates** and
**Check for updates**.

## Settings file

Settings are stored in `rill.conf`, an INI file that only you can read. On Linux it lives in
`${XDG_CONFIG_HOME:-$HOME/.config}/rill/` and on macOS in `~/Library/Preferences/rill/`. All
databases share it. You can edit the file by hand while Rill is closed. A number outside its range
is clamped, a column width other than those listed reads as `0`, and a number Rill cannot read falls
back to the default.

| Key | Default | Values |
| --- | --- | --- |
| `sync/refreshIntervalMinutes` | `15` | 0–1440 minutes; `0` refreshes only on request |
| `sync/retentionDays` | `30` | 0–3650 days to keep read articles; `0` keeps them all |
| `updates/automatic` | `true` | `false` checks for a new version only on request. Only for copies that [update themselves](#updates) |
| `updates/lastVersion` | empty | the version that ran last, which Rill writes to show **What's new** once after an update |
| `reading/style` | `classic` on macOS, otherwise `editorial` | `editorial` for serif or `classic` for sans-serif. An existing `reading/font` key without a style keeps the classic fallback. |
| `reading/font` | empty | custom article font family. An empty value uses the selected style. |
| `reading/fontSize` | `17` | 10–40 px |
| `reading/lineHeight` | `160` | 120–200, percent of the font size (`160` is 1.6) |
| `reading/storyThumbnails` | `false` | opt in to remote story previews in the Mac list |
| `reading/measure` | `60` on macOS, otherwise `0` | `60`, `72` or `84` characters per line, `0` for the classic 680 px column, `-1` to fill the pane |
| `reading/remoteImages` | `true` | load remote images in feed and Reader text, and the player of YouTube videos |
| `reading/offlineImages` | `false` | keep copies of Read Later pages' images for offline reading |
| `reading/offlineImageLimit` | `250` | storage for those copies: `100`, `250`, `500` or `1000` MB; any other value reads as `250` |
| `reading/bionic` | `false` | Bionic Reading |
| `ui/reduceMotion` | `false` | turn off animations |
| `filters/showHidden` | `false` | list articles that hide rules match |
| `notifications/show` | `true` | show the notifications that rules ask for; `false` pauses all of them |
| `ui/compactList` | `false` | the Ultra-compact article list (Settings → General → List density) |
| `ui/viewMode` | `1` | `0` All, `1` Unread, `2` Starred |
| `ui/accountsWidth` | `180` | 140–260 px |
| `ui/sidebarWidth` | `240` | 180–360 px |
| `ui/listWidth` | `320` | 260–480 px |
| `ui/sidebarCollapsed` | `false` | start with the sidebar collapsed |

An older Rill ignores the keys it does not know, such as `reading/lineHeight` and `reading/measure`,
and keeps them in the file.

## Library and upgrades

Rill upgrades compatible version 1, 2, 3, 4, 5, 6, 7, 8, 9, 10 and 11 databases to version 12 on first open.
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
Versions 8 and 9 add what [Read Later sync](read-later-sync.md) needs; sync stays off,
and the upgrade changes no articles, tags, highlights or flags. Version 10 prepares rules that
mark new articles read or star them; the rules you have hide the same articles as before. Version 11 lets
them save to Read Later as well, and version 12 lets them notify; nothing is saved or announced by the upgrade.
The query commands also read version 4, 5, 6, 7, 8, 9, 10 and 11 libraries (version 4 more slowly),
so they keep working while an older Rill
window is still open after a package upgrade. Quit that window and open Rill once
to upgrade. Failed upgrades roll back. Earlier builds cannot open a version 12
database: their window and their query commands say that a newer version has
used it. Use this build, or restore the backup you made before upgrading as described below.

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
