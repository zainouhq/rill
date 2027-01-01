# Using Rill

How to use Rill, in detail. The [README](../README.md) has the short version, and `?` in the app lists every
key. Shortcuts written with `Ctrl` use `⌘` on macOS.

The window has up to four panes: Accounts, subscriptions, the article list and the article.
Accounts stays hidden until you press `Left` on the subscriptions pane; `Right` puts it away.

## Keyboard

`Left` / `Right` move between panes. `J` / `K` and `Down` / `Up` step through
the focused pane; in the article pane, `Down` / `Up` scroll instead. When no selected
row shows which pane the keys work in, a line on top of it does, until you click.

Past the last article of a feed or folder, the next one opens and shows its name and
number of unread articles, or starred ones while the list shows Starred. Press the key
again to open its first article. Backwards, the first article leads to the previous feed
or folder and then to its last article.

`Tab` / `Shift+Tab` stop once at each pane and each row of buttons. There, `Left` / `Right`
choose a button, `Enter` presses it and `Escape` returns to the pane. After the article
pane, `Tab` goes through the links of the article.

`Space` pages down and moves on to the next unread article at the end. Press `?` for the
full list of keys, which is also in Settings (`Ctrl+,`) → Shortcuts.

To mark everything in the open feed, folder or search as read, press `A` or the check mark
beside Search. Rill first asks at the top of the list and says how many articles it will mark.
`Enter` confirms and `Escape` cancels. Any other key cancels too and then does what it usually
does. Articles that arrive while Rill asks stay unread. Use the Undo button or `Ctrl+Z` to
undo the last bulk read in this session. Later read changes are preserved.

On macOS, the menu bar has these commands too, with the keys that work in every pane. One that does nothing at the
moment is gray, as are most while you type in a text field. `⌘W` closes Settings if it is open, and otherwise the window.

## Settings

Open Settings with `Ctrl+,`. Press `/` or `Ctrl+F` to search for a setting, then
`Enter` to jump to the first match. Use the up and down arrows to choose another
match. `Esc` clears the search, then closes Settings. In narrow windows, the back
arrow returns to the categories.

Use `Ctrl+Page Up` and `Ctrl+Page Down` to switch categories. `Tab` moves between
controls. On a row of choices, `Left` and `Right` change the selection. Changes
apply immediately. Press `Enter` to apply a custom font name.

**General** previews list density on a sample article. Choose **Manually** under
**Refresh feeds** to refresh only when you press `R` or click Refresh. Set
**Keep read articles** to **Forever** to turn off automatic removal of read articles.
**What's new** shows what each version of Rill changed. Rill also offers it once after an update.
**Reading** shows how your typography looks on a sample passage.

## Subscribe

Press `Ctrl+N` (`⌘N` on macOS), paste a website or a direct feed URL,
and press Enter. Choose the destination account before submitting. Local is the default. If a website
advertises RSS, Atom or JSON feeds, choose one with the arrow keys and press Enter.
The chooser lists up to 50 distinct feeds. If yours is missing, paste its URL into
the same field. Esc cancels the request.

For a YouTube channel, paste the address of its page, such as `youtube.com/@name`, or of any of its tabs. A
playlist's address works too. Rill finds the feed and subscribes at once. It does so without cookies and never
answers YouTube's consent page for you. If that page still gets in the way, paste the feed's address:
`https://www.youtube.com/feeds/videos.xml?channel_id=` followed by the channel's ID. On YouTube, the ID is in the
channel's description under **Share channel**.

Videos in a YouTube channel's feed show their picture and description. So do entries of other feeds
that carry only these and no text of their own. The picture needs **Load remote images**.

An article that links to a YouTube video starts with its player. Click it to play. The video stops when you
leave the article or open its web page. `J`, `K`, `Space` and `Esc` keep working after a click in the player.
Its full screen button fills the whole screen. There the keys belong to the player, and `Esc` ends it.
Other embedded players and frames in such an article are left out.
Some owners allow their videos only on YouTube. The player then offers a button that opens the video in your browser.
Reader View keeps the player and the description. The player comes from `youtube-nocookie.com` and loads with the
article. With **Load remote images** off, it loads only after you choose **Load video and images once**.
If the feed gives no description, choosing Reader View fetches it from YouTube. Saving a video to Read Later does too.
Both ask YouTube for the text alone, also with **Load remote images** off.

## Organize Local

Use `Ctrl+Shift+N` to create a folder. In the sidebar, press `F2`
to rename or move a feed or folder. Tab to the destination list and use the arrow keys
to choose a parent. You can also correct a direct feed URL here. Rill checks the new
address and keeps your articles, stars and reading preference. Press `Delete` in
the sidebar to review a removal or `Esc` to cancel. Removing a folder moves its
contents up one level. Removing a feed deletes its articles, including starred ones.

Local folders can be nested up to 64 levels. Existing names such as `Tech / Deep`
remain single folder names. OPML import and export preserve folder nesting.

Redirected feeds keep the address you chose for refresh and OPML export.
Rill stores a fingerprint of the last successful destination to detect duplicates
and sends conditional request headers only to the address that supplied them.

## Reorder Local

Drag a feed or folder to a row’s top or bottom edge, the center of a
folder, or the Local heading to move it to the top level. Hover over a closed folder to
expand it. You can also choose **Reorder…** from the context menu or press `Ctrl+M`
(`⇧⌘M` on macOS, where `⌘M` minimizes the window) in the sidebar. Use Up and Down to pick a row, Left and Right to choose before, inside
or after, and Home for the top level. Press Enter to move or Esc to cancel.

## Import and export OPML

In Settings (`Ctrl+,`) → Import & export, choose a file to import.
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

## View modes

The switch at the bottom of the article list (or `Ctrl+1` / `Ctrl+2` /
`Ctrl+3`) shows Starred, Unread or All. In Unread and Starred, subscriptions with nothing to
show are hidden. The one you have open stays until you move to another, and failing feeds
always show. The mode is remembered and Rill opens in it.

## Today

The Today row lists articles published on the current local day, in the account and
mode you have chosen. As in All Articles, that includes links saved to Read Later today. It
moves to the new day at midnight, after the computer wakes and when the time zone changes.
Mark all read there marks only those articles, on a server too.

## Context menus

Right-click an article, or press `Shift+F10` or the Menu key on the selected one, to
go to its feed, copy the feed's address or home page, refresh the feed, or mark the unread articles above
or below it as read. Marking covers the whole list as you see it, with its search, view mode and rules, past
the rows loaded so far, and never the article itself. The menu shows how many it will mark; articles that
arrive while it is open stay unread. Undo restores exactly those articles. The same keys open a sidebar
row's menu, where **Refresh folder** fetches every feed in a folder and its subfolders once, and
**Notify about new articles** [announces](#notifications) what arrives there.

## Rules

A rule hides articles, or it acts on new ones: it marks them as read, stars them, saves them to Read
Later, notifies you, or any of these together. In Settings (`Ctrl+,`) → Rules, choose **Add rule** and set:

- **What to look for:** a word, a phrase or a regular expression. Words and phrases match whole
  words, and case is ignored (a regular expression can start with `(?-i)` to match case).
- **Where to look:** in titles, summaries, authors, text and links. One match is enough. A new rule
  starts with titles and summaries. The text is what the feed sent, not what Reader View fetched, and
  only its first 10,000 characters are examined. The link is the article's address.
- **Where it applies:** everywhere, or in one account, folder or feed. A folder includes its
  subfolders. Removing a feed, folder or account also removes the rules that apply only there, and
  Rill says how many before you confirm.
- **What to do:** hide, or act on new articles.

The editor shows which articles match now. It rejects invalid patterns and patterns too slow to run
on every article. A rule can be edited, switched off or removed at any time. Read Later is never matched.

### Hide articles

A rule that hides applies to old and new articles alike. Hiding does not mark them as read, here or
on a server, but leaves them out of lists, search, counts and Mark all read. Starred and Read Later
articles are never hidden. Switch a rule off or edit it to bring its articles back, or turn on
**Show hidden articles** to list them, marked “Hidden”. While shown, they count and are marked read
like other articles. **Keep read articles** removes only read articles, so hidden ones that are
unread stay. Show them and mark them read to let them go. A rule that marks new articles as read
does so for hidden ones too.

### Act on new articles

A rule that acts changes only articles that arrive after you save it, each of them once. The preview
shows what matches in your library now, but those articles stay as they are, and removing the rule does
not undo what it did. The first articles of a feed you add, and the first sync of an account, are not new.
If several rules match an article, all of them act, and an article that a rule stars is not hidden. On
a server account the changes are sent to the server like your own.

**Save to Read Later** stores the link at once, under the article's title. Rill then fetches the text of
the pages one at a time while there is a connection, and goes on after a restart. It tries a page that
fails again after an hour, a day and a week, and whenever you open the page. A page whose address is in
your own network stays a link until you open it. A link that is already in Read Later stays as it is,
with its text, tags, highlights and notes. An article without a web address is skipped. With
[sync](read-later-sync.md) on, the links reach your other computers.

If such a rule applies to one folder or feed, you can leave the pattern empty. It then acts on
everything new there.

### Notifications

On Linux and macOS, a rule with **Notify** announces new articles on the desktop while Rill is open. For everything
new in one feed or folder, choose **Notify about new articles** in its context menu. That switches a rule
without a pattern on or off, and the rule is listed in Settings like the others. If a rule without a pattern
already does something else with all articles of that feed or folder, it gets **Notify** instead.

Up to three articles of one refresh are announced one by one, and more as one summary. Clicking a
notification opens its article. Clicking a summary brings Rill forward. Articles that are hidden or
already read, here or on the server, are not announced, and nothing is shown if Rill's window is active
when the refresh ends. A rule that marks articles as read and notifies still announces what it marks.
A name that contains a web address is replaced by the name of its website, because the address may carry a
password or key. **Show notifications** in Settings → Rules pauses all of them and leaves the rules as they are.
If no notification service runs on the desktop, Settings says so, and rules do everything else.

macOS asks whether Rill may notify you when you first save or switch on a rule with **Notify**. If you refuse, rules
still do everything else, and Settings → Rules has a button that opens the place in System Settings where you can
allow it. A change there applies at once. Notifications that are still in Notification Center after you quit Rill
start it again when you click them.

## Web page view

Some feeds carry only a headline. `Right` on an article in the list opens its
real web page inside Rill: the sidebar slides away, `Down` / `Up` and `Space` scroll it,
`J` / `K` load the next article's page, and `Left` or `Escape` close it. It is for reading: the
page keeps no cookies past the session, gets no camera, mic, location or notification access,
and can't download files. Links and videos work with the mouse, and links that want a new
window open in your browser. Typing into a page's forms isn't supported: Rill keeps the keys
for its shortcuts.

Choose Feed, Reader or Website in a feed’s context menu to set its default view.
Website opens the live page automatically, including its remote resources,
even when images in feed and Reader text are blocked. Press Left or Escape
to close it. T and Right switch views without changing the default.

## Browser

`V` opens the article in your default browser. `B` opens it in the background:
on macOS the browser stays behind. On Hyprland, which Omarchy uses, Rill takes the focus back, also
from a browser that first has to start, for up to six seconds. If you go to another window meanwhile, it leaves
the focus there.
On other Linux desktops and on Windows `B` does the same as `V`.

## Read Later

Press `L` on an article to save it, or `Ctrl+L` to save a page by its address. Rill fetches the page's
text and keeps it in the library on this computer, under Read Later in the sidebar. If it cannot get the text, it saves
the link and says so; save it again to retry. A user name and password in the address are used to fetch the page
and are not saved, so they don't sync either. Give them again when you save the page again. If its images need
them too, Rill asks for them when you open the article. You can also save from
the [command line](settings-and-data.md#options) and, on Linux, from [the browser](browser.md). Read Later
is never sent to FreshRSS or Miniflux. It stays on this computer unless you
[sync it with your other computers](read-later-sync.md) through a WebDAV folder.

## Tag saved articles

Open a Read Later article and press `G` (or the tag button in its
toolbar) to edit its tags. Type a name and press Enter, or pick an existing tag with Up / Down.
A name you have used before, in any case or spacing, adds the same tag. Tags are listed under
Read Later in the sidebar. Select one to see its articles; search and Starred, Unread or All
narrow within it. In the sidebar, `F2` renames a tag. Renaming it to another tag's name offers
to merge the two. `Delete` removes a tag. Removing or merging tags never deletes an article,
and saving a link again keeps its tags.

## Highlight saved articles

In a Read Later article, select text and press `H` (or the
highlight button in its toolbar). Press `H` with the cursor on a highlight to write or edit its
note. `Shift+H` lists the article's highlights: Up / Down pick one, Enter shows it in the
article, `E` edits its note and `Delete` removes it (a highlight with a note asks twice).
Highlights stay in place when you change the reading typography or Bionic Reading, and when you
reopen the article offline. If saving the link again brings changed text, Rill finds each
highlight again by its words and the text around them. When it cannot tell exactly where one
goes, it marks nothing and lists the highlight under “Not found in the article's current text”,
note and all, until you remove it.

## Delete saved articles

Press `Delete` on an open Read Later article, or choose **Delete from
Read Later…** in its menu in the list. Rill asks first, because the article's tags, highlights,
notes and offline images go with it and there is no undo.

## Saved pages offline

Turn on Settings (`Ctrl+,`) → Images & storage → **Keep saved images offline** to
store copies of the images on Read Later pages, so a saved page shows its pictures without a
connection. Rill downloads them when you save or open a page and when you turn the setting on,
only while **Load remote images** is on, and never for other articles. Choose how much space they
may use, from 100 MB to 1 GB; when it is full, the images viewed least recently go first.
Images at an address in your local network are skipped. A page from your own server keeps the images
that server holds under the same address and port, once you save or open the page. Where only a proxy
can look names up, no other images are stored.
**Clear** deletes the copies and keeps the pages and their text, and turning the setting off
deletes them too. They are kept under Rill's cache directory (`~/.cache/rill/offline-images` on Linux).

## Appearance and typography

Rill follows Omarchy’s colors, fonts and desktop text size as they change. On macOS
it uses the system’s light or dark appearance and fonts.

The interface follows Omarchy’s desktop text size (9–20 px, default 12). The `base-size`
setting under `[font]` in `~/.config/omarchy/shell.toml` overrides the active theme. In Settings
(`Ctrl+,`) → Reading, choose **Editorial** for the system serif or **Classic** for sans-serif.
A custom article font takes precedence over either style. Clear the field and press Enter to
use the selected style again. You can also adjust the size, line spacing and column width.
On macOS, the default is Classic at 17 px with 1.6 line spacing and a 60-character
maximum. Smaller windows narrow the column automatically. Use Fluid to fill wider panes.
On macOS you can enable Settings → Images & storage → **Story thumbnails** to request preview images from publishers
as you browse the standard list, even before you open a story. They are off by default
and require **Load remote images**. Compact and narrow lists omit them. Images at an address in your local network are
skipped, unless they are on the same address and port as the feed, or your Miniflux server passes them on from the
address you gave Rill. For feeds from FreshRSS and for saved pages they are always skipped. Where only a proxy can look
names up, or a VPN or proxy app answers every name with an address of its own, no others are shown.
Changes keep your place in the open article. **Reset** restores the reading defaults.
