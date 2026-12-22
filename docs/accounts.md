# Accounts

Rill always has two accounts on this computer: **Local** for the feeds it fetches itself, and
**Read Later** for the pages you save. Both work without a server. Read Later can
[sync between your computers](read-later-sync.md) through a WebDAV folder. Beside them you can connect FreshRSS and
Miniflux, with several accounts of either. Each has its own section in the sidebar and its own feeds and
categories, and syncs read state and stars with its own server.

To see one account at a time, press `U`, or `Left` in the sidebar, choose it with `J` / `K` and press `Right`.
**All accounts** shows them together again.

To connect another account, open Settings (`Ctrl+,`) → Accounts → **Add another account**. The button reads
**Connect** until you have one.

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
keyring. This also applies to the AppImage. On macOS, Rill uses Keychain, and on Windows
Credential Manager.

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
first. Miniflux has no way to delete a category only if it is still empty, so a feed that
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
