# Read Later sync: transport spike (RILL-56)

> **Status: recommendation. Transport decision pending Peter.**
> This document recommends a transport. It does not choose one. RILL-57 (merge) and RILL-58
> (shipping sync) wait for Peter's decision. Everything below except the transport choice was
> tested with the prototype in `tests/fixtures/readlater-sync/`.

## Recommendation in one paragraph

Use a **user-controlled WebDAV location** as the transport for RILL-58. Use one storage layout
that works unchanged in a **synchronized folder**, so a folder option can be added later at low
cost. Each device writes only its own files: immutable journal segments, a head file and a
snapshot. Neither transport ever has two writers on one file. Merging is a state-based CRDT on the
saved item's `uid`, with these rules:

- **Read, starred, title and tags:** last writer wins, on a hybrid logical clock, over every
  value no later write saw.
- **Notes:** concurrent edits keep every text.
- **Deletes:** a delete beats a concurrent edit but never discards notes it did not see.
- **Re-save:** only an explicit re-save brings an item back.

Article bodies do not travel. Sync is off by default and leaves the local library intact when
turned off.

WebDAV wins mainly because RILL-58 asks Rill to:

- know whether a change reached the other side;
- retry with backoff and show the last success;
- notice lost authorization;
- stop all requests on disconnect.

With a synchronized folder Rill only knows that a local file was written. Everything after that
happens in another program that Rill cannot see.

## What syncs

| Data | Syncs | Notes |
| --- | --- | --- |
| Saved item: `uid`, link, first-saved time | yes | `uid` is `saved_items.uid` (RILL-54). A link saved on two devices before they met becomes one item with both uids. |
| Read and starred | yes | Last writer wins. Saving again marks it unread, as locally. |
| Title | yes | From the save or a later extraction. Last writer wins. Author is re-extracted locally. |
| Deletion | yes | A tombstone, kept for the retention period. |
| Tags | yes | Label per tag key (`Store::tagKey`) plus the item's membership. Last writer wins per item and tag. A rename or merge travels as relabel, untag and tag. |
| Highlights and notes (RILL-55) | yes | Highlight `uid`, quote, prefix, suffix, offsets, `text_hash` and the note text, including conflicting versions. |
| Article body (`content_html`, `reader_html`, `body_text`) | **no** | Each device extracts the page itself. |
| Offline image copies (RILL-53) | no | Local cache. |
| Feed articles, Local, FreshRSS and Miniflux accounts, subscriptions, folders | no | Sync is scoped to Read Later only. |
| Credentials, settings, filter rules, pending actions, local row ids, search index | no | |

**Article bodies stay local.** A saved page is 50–500 KB of HTML and an item's metadata is about
710 bytes. Bodies also expose more of what someone reads to the storage operator, and a device
can reproduce them by extracting the link again.

The cost is that a device that has never been online since learning of an item has only the
link. If a page changed between extractions, highlights rely on RILL-55's re-anchoring from quote
and context. When `text_hash` differs, re-anchor or show the highlight as unmatched, never drop
it.

Carrying bodies as content-addressed blobs is a possible later opt-in. It is not part of this
recommendation.

## Storage layout (both transports)

```
<sync root>/devices/<device-id>/seg-<first>-<last>.json   journal segment: created once, never edited
<sync root>/devices/<device-id>/snap-<seq>.json           the device's compacted library
<sync root>/devices/<device-id>/head.json                 progress: last sequence, what it has applied, when
```

Every file is a JSON envelope with these fields:

- `format`: `rill-readlater-sync`
- `version`: 1
- `kind`
- `device`
- `body`
- `sha256` of the canonical body

A reader applies nothing from a file that:

- fails to parse;
- fails its checksum;
- names another device;
- does not match its file name;
- has a newer `version`.

In those cases the reader also stops reading that device's later files and retries on the next
sync. This is the only place an interrupted or corrupted write can surface, and it surfaces as
"not yet".

### Ops

An op is one user action. Each carries:

- a `dot` (`device:seq`) and a hybrid logical clock (`[ms, counter, device]`);
- the item `uid` and link;
- the saves it saw (`origin`).

Delete and unhighlight ops also carry what the device had applied (`seen`). Op types are `save`,
`set` (read, starred, title), `tag` (on/off), `highlight`, `note` (with the version it replaces),
`unhighlight` and `delete`.

### Publishing

A device writes its unsent ops as one new segment with a create-only write:

- WebDAV: `PUT` with `If-None-Match: *`.
- Folder: a temporary file, then `link()`.

Then it updates its head. The segment's name and bytes depend only on its ops, so a retry after
a crash writes the same file. If the file is already there and identical, the retry has no
effect.

A damaged file at the device's own name is its own earlier attempt, and is replaced. A *valid*
but different segment at that name means another installation uses the same device id, for
example a restored backup or a copied profile. Publishing then stops with an error instead of
overwriting.

### Pulling

For each other device, read `head.json`:

- WebDAV: a conditional `GET`, which answers 304 when nothing changed.
- Folder: compare the stat-based ETag.

Then list the directory and apply new segments in sequence order. All of it goes into one
transaction, so a crash mid-pull leaves the previous library.

A head is only treated as "seen" once everything it announces has been applied. A synchronized
folder may deliver a head before its segment.

Whenever a device announces a new snapshot, join it before its segments, even when no segment
is missing. Compaction drops a tombstone together with everything the delete had seen. A device
that only read the segments would keep those parts, and a later save the delete never saw would
bring them back on that device alone. The randomized property found exactly that divergence
before this rule.

After a pull that changed anything, a device writes its head even if it never edits. Compaction
keeps segments until every active device's head covers them.

## Merge and conflict policy

The library is a join-semilattice: applying the same ops in any order, any number of times, gives
the same library.

Every component carries the dot of the op that made it, and the library carries the dots it has
applied. A component is any of: a save, a value of read, starred, title or a tag, a delete, a
highlight, a note version, or a highlight removal. A join keeps a component both sides hold. It
also keeps a component only one side holds, unless the other side has already seen its dot: in
that case the other side replaced or removed it.

The rules:

- **Read, starred, title and each tag** keep every value that no later write saw. Each write
  names the values it replaces. A reader shows the latest by HLC.
  - A device whose clock runs behind still orders an edit after everything it has already
    applied.
  - Concurrent add and remove of the same tag: the later HLC wins.
  - Keeping only the winning value is not enough. When compaction later removes the winner,
    devices that had discarded different losers disagree; the property test found this too.
  - Labels: last writer wins per key.
- **Notes:** a multi-value register. Each edit names the version it replaces. Concurrent edits of
  one note keep both texts: the later is shown and the other is listed as a conflicting copy.
  **No note text is lost silently.**
- **Highlight removal** removes only what the removing device saw. A concurrent note edit keeps
  the highlight.
- **Item deletion:**
  - A delete covers only the saves its device had seen. Read, star, tag and note changes from a
    device that had not seen it never bring the item back.
  - Annotations the deleting device never saw stay listed with the deleted item as recoverable.
    After the tombstone expires they become *recovered notes*.
  - An explicit re-save of the link revives the item under its original uid, with its tags and
    notes. The same link saved independently on a device that never saw the delete also keeps the
    item.
- **Same link, two uids** (both devices saved it offline) are one item:
  - the lowest uid is the canonical one;
  - tags and annotations are unioned;
  - saved-at is the earliest save.
- **Compaction and a concurrent re-save:** a re-save the delete never saw, arriving after the
  tombstone expired, keeps the link and the changes the deleting device never saw. What the
  delete saw stays deleted on every device: tags, title and notes from before. Before expiry, the
  same re-save restores everything.
- **Stale devices** never publish their old library: they send only their unsent ops. When they
  return after compaction they join the snapshot first. Each record carries the dots that created
  it, and the library carries the dots it has applied. So a record the snapshot's writer saw and
  dropped is removed on join, not resurrected. Unsent notes on such an item are kept as recovered
  notes; unsent read, star and tag changes to it are dropped.

## Transports compared

| | WebDAV location | Synchronized folder |
| --- | --- | --- |
| **Availability, Linux** | Any WebDAV server: Nextcloud and ownCloud (app passwords), Fastmail Files, Koofr, Box, Apache `mod_dav`, nginx dav, `rclone serve webdav` (which also fronts Google Drive, S3, Dropbox and more). Qt Network supports custom verbs (`PROPFIND`, `MKCOL`); no new dependency. | Any tool that syncs a folder: Syncthing, the Nextcloud client, Dropbox, Insync, `rclone bisync`. The user installs and configures it on every device. |
| **Availability, macOS** | Same code path (QNetworkAccessManager). *Unverified.* | iCloud Drive, Dropbox, Google Drive, Syncthing. iCloud and Dropbox "online-only" placeholders may block or fail reads; Rill would need to handle them. *Unverified.* |
| **Data exposure** | The server operator, and anyone holding the credential, sees links, titles, tags and notes. Requires HTTPS except on loopback (Rill's Miniflux rule). | Whatever the tool's provider sees: Syncthing only the user's devices; Dropbox, iCloud and Google their own servers. Any local process can read the folder. |
| **Credentials** | Username and app password in the Secret Service (`secret-tool`, as `MinifluxKeyring`) on Linux and in the Keychain on macOS; never in SQLite or settings. Loss of authorization is a 401: the edit waits in the outbox (tested). | None in Rill: the folder path lives in settings. Authorization lives in the other tool, invisible to Rill. |
| **Atomic writes** | The server decides. Most write to a temporary file and rename, but it is not guaranteed: the stand-in's non-atomic mode left a truncated file at the final name. Covered by checksums and create-only names (tested). | `link()`/`rename()` is atomic on the local disk. The sync tool may expose partial or out-of-order files (some clients, network file systems); covered by checksums and head-after-segment handling (tested). |
| **Concurrent writers** | `If-None-Match: *` and `If-Match` are enforced by the server (412 when a write would lose an update). The layout avoids shared files anyway. | No locking across devices. Two writers to one file produce conflict copies (tested with a shared-file control). The layout never shares a file. |
| **Versioning** | Some servers keep file versions (Nextcloud). Not relied on. | Some tools keep versions (Syncthing optional, Dropbox history). Not relied on. |
| **Conflicts** | None at the transport level with this layout. | None with this layout. Stray conflict copies are ignored and reported: they mean a cloned device id. |
| **Recovery** | Rill sees each failure (network, 401, 412, 5xx) and can retry with backoff and show the last success time. | Rill sees nothing after the local write. Stalls show up only as "the other device has not caught up". |
| **Set-up for a person** | URL, username and app password in Settings. | Install and pair a sync tool on every device, then choose the folder in Rill. |
| **Work in RILL-58** | HTTP client (PROPFIND parsing with QXmlStreamReader, conditional requests), keyring, TLS checks, polling. More code, all testable with a fake server like the prototype's. | File watcher plus periodic scan, and placeholder handling on macOS. Less code, but behavior depends on external tools Rill can't test. |

### Why not the folder first?

It is less code and needs no credentials, and Syncthing keeps everything between the user's own
devices, which is the best privacy story. But Rill could not say "synced" or show why something
is stuck. RILL-58's acceptance (loss of authorization, retry with backoff, last-success status,
disabling stops requests) would mostly not apply. Because the layout is identical, offering a
folder later costs one small transport (about 100 lines in the prototype) plus macOS placeholder
handling.

## Evidence

The prototype runs every scenario twice: over two local folders joined by a simulated sync tool,
and over a WebDAV server on 127.0.0.1. Both runs must end with the same library on every device,
and equal to `tests/fixtures/readlater-sync/expected/<scenario>.json`.

The stand-ins:

- **Folder sync tool:** behaves as Syncthing documents. It copies through a temporary name,
  makes conflict copies on two-sided edits, and can also expose truncated or reordered files.
- **WebDAV server:** a stdlib server with strong ETags and preconditions, with switches for
  non-atomic `PUT` and ignored preconditions.

It runs in CTest as `tst_readlatersync_prototype`. Run it directly:

```
python3 tests/fixtures/readlater-sync/run_scenarios.py [--transport folder|webdav] [--measure]
```

Result on Linux, 2026-12-20 (Python 3.14): **all scenarios pass on both transports**, and both
transports converge to the same library.

| Scenario | Shown |
| --- | --- |
| Independent offline edits (`offline_edits`) | Star on one device and read on the other both apply. A tag added on one and removed on the other both apply. Concurrent note edits keep both texts (one shown, one as a conflict). Device b's clock is 2 h behind: its unstar, made after seeing a's star, still wins (HLC). Re-applying every segment from the start changes nothing. |
| Interrupted writes (`interrupted_writes`) | A publish stopped after 120 of 397 bytes changes nothing elsewhere; the retry lands once. A truncated copy (folder) or truncated upload at the final name (non-atomic WebDAV) is skipped with a reason, then applied once complete. A head delivered before its segment applies nothing until the segment arrives. A crash after the upload but before recording it re-sends the identical segment: applied exactly once. A crash mid-pull leaves the previous library. A newer format version and a checksum mismatch are refused without changes. A copied profile publishing under the same id is stopped. |
| Simultaneous saves (`simultaneous_saves`) | Both devices publish at the same moment. The same link saved on both becomes one item with both uids and both tags; different links both arrive; no conflict copies. Control with one shared file: over WebDAV without `If-Match` the second writer silently replaced the first; with `If-Match` it got 412. In a synced folder the tool kept one version and made `library.sync-conflict-1-a.json`. |
| A deleted item (`deleted_item`) | a deletes an item while b, offline, stars, tags and annotates it. The item stays deleted on both, and b's note is listed as recoverable. A delete made after seeing everything leaves nothing to recover. b saving the link again revives it under the same uid with its tags and notes, unread. |
| Re-save after collection (`resave_after_collection`) | a deletes an item while b, offline, saves the link again and tags it. A third device c has read all of a's segments. a's tombstone expires and a compacts. c, missing nothing, still joins the new snapshot. b returns. On all three devices the link stays, with only b's later tag. |
| Stale device reconnect (`stale_reconnect`) | b is away 200 days with unsent edits. Meanwhile a deletes an item, keeps editing and compacts: its segments go, and the expired tombstone goes. b returns: the item does not come back. b's read mark and tag arrive. b's note on the removed item is kept as a recovered note. A third, new device converges from the snapshot, and the export is identical on all three. |
| Lost authorization (`lost_authorization`, WebDAV) | A revoked password gives 401; the edit waits in the outbox and is sent after signing in again. |
| Convergence property | 2,000 random three-device histories in CTest (20,000 run by hand): saves, edits, tags, highlights, notes, removals, deletes and compactions, with clock skew, exchanged in random partial orders. Every device and a join of the whole libraries as snapshots show the same library. A fresh device replaying all journals in another order, twice, does too whenever nothing was compacted. |

Mutation checks, run by hand: each rule broken on purpose made the scenarios or the property
fail.

- a join that keeps components the other side has seen;
- letting deletes always win;
- dropping unseen annotations;
- dropping note conflicts;
- ordering by wall clock instead of HLC;
- ignoring checksums;
- not grouping one link's two uids;
- caching a head before its segment;
- pulls that never join snapshots;
- registers that keep only the winning value;
- an order-dependent last-writer-wins;
- a non-minimal saved-at;
- not unioning replaced note versions.

Ignoring the replaced-value lists changes no result: HLC already orders a replacing write after
what it replaced. The lists exist so RILL-57 can prune replaced values.

An adversarial sequence and the randomized property found two divergences in the first version
of the prototype, both fixed: registers that kept only the winner, and devices that joined
snapshots only after a gap. The scenario and the property above now cover both.

## Resource limits

Measured with the prototype on 2,000 items (4 tags in rotation, a highlight with a 150-character
note on every other item, 6,000 ops). These are Python numbers; C++ over SQLite will be faster.

| | Measured | Recommended limit |
| --- | --- | --- |
| Segment | 500 ops: 159 KiB, 13 KiB gzipped | At most 500 ops per segment |
| Snapshot | 1.39 MB, 158 KiB gzipped (about 710 bytes per item) | Gzip snapshots (`snap-<seq>.json.gz`); one per device |
| Joining a 2,000-item snapshot into an empty library | 37 ms | — |
| Idle poll, 2 devices | 2 requests: one `PROPFIND`, one `GET` that returns 304 | Poll every 5 min while Rill runs, and 10 s after a local change |
| Publishing one edit | 2 `PUT`s (segment, head); `MKCOL` only the first time | Batch edits made within 10 s |
| Pulling one new segment | 5 requests: `PROPFIND` devices, `GET` head, `PROPFIND` its directory, `GET` segment, `PUT` own head | — |
| Compaction | — | Snapshot after 8 own segments; then delete own segments every active device has applied |

## Retention

- **Tombstones:** 180 days, then dropped from the snapshot. Notes the deleter never saw survive
  as recovered notes.
- **Silent devices:** a device whose head has not changed for 180 days no longer holds back the
  removal of other devices' segments. When it returns it joins the snapshots: nothing it had is
  resurrected. Its unsent notes are kept; its unsent read, star and tag changes to items removed
  meanwhile are dropped.
- **Segments:** removed by their own device once every active device has applied them and its
  snapshot covers them.
- **Snapshots:** only the latest per device.
- **Recovered notes:** kept until the person exports or dismisses them.

## Export path

`rill export --read-later FILE`, and Settings → Read Later → Export, write
`rill-readlater-export` version 1 JSON. It contains:

- every saved item with link, title, saved-at, read, starred, tags, highlights and notes,
  including conflicting copies;
- recovered notes.

The export works whether or not sync is on, and is the same on every synced device (tested). It
is the format a person keeps and the import path for a new library. Netscape bookmark HTML for
other apps can follow. Bodies are not exported; the links are.

## Turning it off

- **Default:** sync is off. Read Later stays local-only until a person connects a location in
  Settings.
- **Disconnect:** stops every request at once and keeps the local library as it is. An option
  also removes this device's files from the location (its `devices/<id>/` directory). Other
  devices keep what they already merged.
- **Scope:** only Read Later items and their tags and annotations sync (see the table above). Feed
  articles and every other account never leave the device.

## Not verified

- **macOS:** everything. Keychain storage, iCloud Drive and Dropbox placeholder (dataless) files,
  and file coordination are untested.
- **Real WebDAV servers:**
  - Nextcloud chunked uploads and `.part` files;
  - servers that omit `ETag` on `PUT`, send weak `W/` ETags, encode `href` differently, or ignore
    `If-None-Match: *`;
  - TLS and redirects.

  The design tolerates ignored preconditions because no file has two writers, but duplicate
  detection then relies on the content check.
- **Real sync tools:** Syncthing, the Nextcloud client, Dropbox and iCloud. Their ordering and
  partial-file behavior was simulated, not observed.
- **Scale and clocks:** libraries above 2,000 items; C++ performance. Clocks set far into the
  future: an HLC would carry that time, and a tombstone dated in the future expires late.
  RILL-57 should refuse ops dated more than a day ahead of the receiving device's clock.
- **Lost storage:** a location that was wiped (a missing own head while the local library has
  published ops). The intended behavior is that each device writes a fresh snapshot on its next
  sync. Not prototyped.

## For RILL-57 and RILL-58

- **No delete yet.** Rill has no way to remove a saved item; saved rows are kept for good. Deletion
  needs a local action and a tombstone before the merge can carry it.
- **Store needs:**
  - the dot and HLC of every component: saves, each value of read, starred, title and each tag,
    deletes, highlights, note versions and removals;
  - the values each write replaced;
  - the applied context, the snapshots already joined, and an outbox journal.
- **Stable identity:**
  - a device id stored in the profile and re-minted when the machine identity changes;
  - the canonical uid when one link has two uids, with the local row moved to the lowest uid.
- **Applying and parsing:** apply each pull in one SQLite transaction, as Store already does for
  bulk writes. Parse PROPFIND with QXmlStreamReader, which does not expand external entities.

## Assumptions made in this spike

- Read Later items are identified by `saved_items.uid` and grouped by their exact link, which is
  how Store deduplicates saves (`guid = url`).
- RILL-55's highlight schema (`uid`, quote, prefix, suffix, offsets, `text_hash`, note) is what
  syncs. PR #23 is still in review.
- One person's own devices share a location; there is no sharing between people.
- No client-side encryption in the first version. A passphrase-based encryption layer could wrap
  the envelope body later without changing the layout.
