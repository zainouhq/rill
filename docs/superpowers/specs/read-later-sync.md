# Read Later sync

> **Status: decided and built.** Peter chose the WebDAV location on 22 December 2026. The
> merge is in Rill since RILL-57, the sync engine and the interface since RILL-58. "RILL-57", "RILL-58,
> part 1" and "RILL-58, part 2" at the end describe what was built and where it differs from the text
> before them. For the people who use it there is [Read Later sync](../../read-later-sync.md).
>
> The sections up to "Assumptions made in this spike" are the transport spike (RILL-56) as it was
> written, with its evidence and open points of that time.
>
> **Prototyped and tested** in `tests/fixtures/readlater-sync/`: the storage layout, both
> transports against local stand-ins, the merge, compaction and retention, and the export format
> (generated and compared, not imported).
>
> **Designed but not prototyped** (RILL-57 and RILL-58 built all of it but the importer, with the
> differences noted there):
> - gzip snapshots, the polling and batching intervals, and the compaction trigger;
> - disconnect, recovered-note dismissal, and refusing ops from the far future;
> - tag rename and merge;
> - the export command and an importer.

## Recommendation in one paragraph

Use a **user-controlled WebDAV location** as the transport for RILL-58. Use one storage layout
that works unchanged in a **synchronized folder**, so a folder option can be added later at low
cost. Each device writes only its own files: immutable journal segments, a head file and a
snapshot. Neither transport ever has two writers on one file. Merging is a state-based CRDT with
one record per saved link (each save carries its `uid`), with these rules:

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
| Saved item: link, each save's `uid`, first-saved time | yes | The link is the record's identity, as `guid = url` is for Store. `uid` is `saved_items.uid` (RILL-54). A link saved on two devices before they met becomes one item with both uids. |
| Read and starred | yes | Last writer wins. Saving again marks it unread, as locally. Each save's time travels, so both the first-saved time and the last save (Rill's list order) follow. |
| Title | yes | From the save or a later extraction. Last writer wins. Author is re-extracted locally. |
| Deletion | yes | A tombstone, kept for the retention period. |
| Tags | yes | Label per tag key plus the item's membership. The sender computes the key (`Store::tagKey`), so devices with different Unicode tables never split a tag. Last writer wins per item and tag. A rename travels as a tag-on with the new label for each item that has the tag (labels are last writer wins per key); a merge travels as untag and tag. |
| Highlights and notes (RILL-55) | yes | Highlight `uid`, quote, prefix, suffix, offsets, `text_hash` and the note text, including conflicting versions. The synced anchor is the one the highlight was made with and is never rewritten. RILL-55's re-anchoring after re-extraction (`Store::moveHighlights`) changes only a local placement stored beside it; otherwise one dot would carry different content on different devices. Created and updated times come from the ops' HLCs. |
| Article body (`content_html`, `reader_html`, `body_text`) | **no** | Each device extracts the page itself. |
| Offline image copies (RILL-53) | no | Local cache. |
| Feed articles, Local, FreshRSS and Miniflux accounts, subscriptions, folders | no | Sync is scoped to Read Later only. |
| Credentials, settings, filter rules, pending actions, local row ids, search index | no | |

**Article bodies stay local.** A saved page is 50–500 KB of HTML and an item's synced record is
under 1 KB (about 80 bytes gzipped). Bodies also expose more of what someone reads to the storage operator, and a device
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
<sync root>/devices/<device-id>/snap-<seq>-<hash>.json    the device's compacted library and its HLC
<sync root>/devices/<device-id>/head.json                 progress: last sequence, what it has applied, when
```

Every file is a JSON envelope with these fields:

- `format`: `rill-readlater-sync`
- `version`: 1
- `kind`
- `device`
- `body`: the content as JSON text (keys sorted, no whitespace, UTF-8)
- `sha256` of that text's UTF-8 bytes, exactly as stored

A reader hashes the bytes it received and never re-serializes, so a C++ writer and a Python or
other reader agree. The checksum detects damage, not forgery: anyone who can write to the location
can write ops, including deletes. Apply re-validates what arrives anyway:
- links must be http or https (`normalizeWebUrl`'s rule; the prototype refuses any other scheme);
- titles are shown as plain text;
- RILL-57 caps the lengths of tags, notes, quotes and titles (see "RILL-57: the merge in Rill" for
  why the number of conflicting copies is not capped).

A snapshot's name includes a hash of its bytes, so a rewritten snapshot never reuses a name.

A reader applies nothing from a file that:

- fails to parse;
- fails its checksum;
- names another device;
- does not match its file name;
- has a newer `version`;
- contains an op this version cannot apply: an unknown type, a missing field, a field of the
  wrong type, a dot that does not match its place, or a link that is not http or https;
- is a snapshot whose library does not have the expected shape.

Anything that still fails while it is applied is treated the same way: the segment or snapshot is
left out as a whole.

In those cases the reader also stops reading that device's later files, reports why, and retries
on the next sync. Other devices' files still apply. This is the only place an interrupted or corrupted write can surface, and it surfaces as
"not yet".

### Ops

An op is one user action. Each carries:

- a `dot` (`device:seq`) and a hybrid logical clock (`[ms, counter, device]`, milliseconds;
  Rill's own columns use seconds, so RILL-57 converts at the boundary);
- the link, and for a save its `uid`;
- the saves it saw (`origin`).

Op types are `save`, `set` (read, starred, title), `tag` (on/off, with the sender's tag key),
`highlight`, `note`, `unhighlight` and `delete`. A save, set or tag names the values it replaces.
A note edit names every version it saw, so editing a note also resolves its conflicting copies.
Delete and unhighlight ops carry what the device had applied (`seen`).

### Publishing

A device writes its unsent ops as one new segment with a create-only write:

- WebDAV: `PUT` with `If-None-Match: *`.
- Folder: a temporary file, then `link()`.

Then it updates its head. The segment's name and bytes depend only on its ops, so a retry after
a crash writes the same file. If the file is already there and identical, the retry has no
effect. A head write that fails after its segment landed is remembered with the outbox and retried
on the next sync. Until then, readers that cached the old head would not look for the segment.
Compaction does the same for the head that announces its snapshot, and so does a pull for the
head that reports what it applied; a pull saves that flag with the library it applied.

Compaction records the snapshot's name before uploading it. If the upload lands but the device
stops, or the reply is lost, before the compaction is recorded, other devices may already have
joined that snapshot. On its next sync the device adopts it: it joins the snapshot into its own
library, which drops the same parts, and announces it. A snapshot that never landed is forgotten.
A damaged snapshot under the device's own name (a non-atomic server cut it short) is removed and
written again on the retry; the name is a hash of the intended bytes, so different bytes there can
only be a failed upload. A reader joins only the snapshot a head announces, and takes the newest
file only when it cannot read the head: an upload that lands after its writer gave up on it is
never joined.

Files under the device's own id in a format newer than it understands (a newer Rill on this
installation, then a restored backup run with the older one) stop it, as a second installation
would. It never removes, replaces or overwrites them. A request that fails while a device settles this leaves it pending.

When a reply is lost after a segment landed, another device may read the segment before the
writer retries. So before it publishes or pulls, a device counts as published the unsent ops
whose segment is already on the storage with exactly those ops; it does not take the other
device's progress for a second installation. When another device reports more of its dots than
it published, it first re-reads its own directory. If that read fails, it skips that device until
the next pull instead of reaching a verdict.

A damaged file at the device's own name, or under another range starting at the same sequence,
is its own earlier attempt: it is replaced or removed, so readers never stop at it.

Another installation using the same device id (a copied profile or a restored backup) would reuse
dots, and edits would be lost. A device stops with an error, instead of publishing or pulling,
when it finds:

- its own head on the storage ahead of what it has published;
- a valid segment of its own whose ops differ from its outbox;
- another device's head, or a snapshot, that has seen more of its dots than it published.

It must then take a new device id and send its unsent edits again under that id (RILL-58).

### Pulling

For each other device, read `head.json`:

- WebDAV: a conditional `GET`, which answers 304 when nothing changed.
- Folder: compare the stat-based ETag.

Then list the directory and apply new segments in sequence order. The library, the clock, the
joined snapshots and the heads marked seen are committed together at the end. A crash mid-pull
leaves the previous library. A request that fails (a timeout, a 5xx) stops that device's files
for this pull and marks nothing seen, so the next pull fetches them again. That includes a
failing head request or directory listing. A 401 aborts the pull.

A head is only treated as "seen" once everything it announces has been applied, its snapshot
included. A synchronized folder may deliver a head before its files.

Joining a snapshot also advances the device's HLC to the snapshot writer's. Otherwise a device
whose clock runs behind, and which learned the library from a snapshot alone, would order its
next edits before what it had already seen.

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
  names the values it replaces. A reader shows the latest by HLC. A replaced value is dropped at
  once. Its entry in the replaced list stays only until the library has applied the value's dot;
  after that the join drops any late copy. Toggling a value 1,000 times leaves one value and no
  history (measured).
  - A device whose clock runs behind still orders an edit after everything it has already
    applied.
  - Concurrent add and remove of the same tag: the later HLC wins.
  - Keeping only the winning value is not enough. When compaction later removes the winner,
    devices that had discarded different losers disagree; the property test found this too.
  - Labels: last writer wins per key.
- **Notes:** a multi-value register. Each edit names every version it saw, and those are dropped
  the same way. A note edit also carries its highlight's own dot. If compaction dropped the
  highlight (with a delete the note never saw) while a save the delete never saw kept the item,
  the note is listed with the recovered notes instead of disappearing. A note whose highlight has
  not arrived yet waits. Notes a highlight removal saw stay removed in every list. Compaction keeps
  such a removal while it covers a note that stays, or while the compacting device lacks something
  the removal saw, so a removed note that arrives late stays removed. Concurrent edits of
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
- **Same link, two uids** (both devices saved it offline) are one record: the link is the identity
  and each save carries its uid. The lowest uid is the one shown; saved-at is the earliest save.
  An earlier version keyed records by uid. A replaced value could then sit in a sibling record
  that the replacing write never touched, and the property found devices disagreeing about a note
  conflict.
- **Compaction** expires a tombstone only when the compacting device has applied everything the
  delete saw. Otherwise a write the delete covered could arrive after the tombstone is gone and
  bring the item back on that device alone; the property found this too. Expiry drops the
  tombstone and every component the delete saw. It keeps replaced-value and replaced-note
  entries until they are covered: a version the delete never saw may still arrive, and it must
  stay replaced. On a record left with no saves, compaction also drops read, starred, title and tag
  values from devices that were away, which can never show again. Only notes remain, as recovered
  notes.
- **Compaction and a concurrent re-save:** a re-save the delete never saw, arriving after the
  tombstone expired, keeps the link and the changes the deleting device never saw. What the
  delete saw stays deleted on every device: tags, title and notes from before. Before expiry, the
  same re-save restores everything. A third device's read, star or tag change that reaches the
  compacting device while the item has no saves is dropped there (it can never show). If it
  arrives after the re-save, it stays. All devices still agree; which happens depends on timing.
- **Stale devices** never publish their old library: they send only their unsent ops. When they
  return after compaction they join the snapshot first. Each record carries the dots that created
  it, and the library carries the dots it has applied. So a record the snapshot's writer saw and
  dropped is removed on join, not resurrected. Unsent notes on such an item are kept as recovered
  notes; unsent read, star and tag changes to it are dropped.

## Transports compared

| | WebDAV location | Synchronized folder |
| --- | --- | --- |
| **Availability, Linux** | Any WebDAV server: Nextcloud and ownCloud (app passwords), Fastmail Files, Koofr, Apache `mod_dav`, nginx with the `dav-ext` module (plain nginx dav lacks `PROPFIND`), `rclone serve webdav` (which also fronts Google Drive, S3, Dropbox and more). Qt Network supports custom verbs (`PROPFIND`, `MKCOL`); no new dependency. | Any tool that syncs a folder: Syncthing, the Nextcloud client, Dropbox, Insync, `rclone bisync`. The user installs and configures it on every device. |
| **Availability, macOS** | Same code path (QNetworkAccessManager). *Unverified.* | iCloud Drive, Dropbox, Google Drive, Syncthing. iCloud and Dropbox "online-only" placeholders may block or fail reads; Rill would need to handle them. *Unverified.* |
| **Data exposure** | The server operator, and anyone holding the credential, sees links, titles, read and starred state with times, tags, highlighted quotes with their context, and notes. Requires HTTPS except on loopback (Rill's Miniflux rule). | Whatever the tool's provider sees: Syncthing only the user's devices; Dropbox, iCloud and Google their own servers. Any local process can read the folder. |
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
| Independent offline edits (`offline_edits`) | Star on one device and read on the other both apply. A tag added on one and removed on the other both apply. Concurrent note edits keep both texts (one shown, one as a conflict); an edit made after seeing both replaces both and leaves one version on each device. Device b's clock is 2 h behind: its unstar, made after seeing a's star, still wins (HLC). Re-applying every segment from the start changes nothing. |
| Interrupted writes (`interrupted_writes`) | A publish stopped mid-write changes nothing elsewhere; the retry lands once. A truncated copy (folder) or truncated upload at the final name (non-atomic WebDAV) is skipped with a reason, then applied once complete. A head delivered before its segment applies nothing until the segment arrives. A crash after the upload but before recording it re-sends the identical segment: applied exactly once. A crash mid-pull leaves the previous library. A newer format version and a checksum mismatch are refused without changes. A copied profile making two edits is stopped from publishing, from pulling and from overwriting the head, and the first writer's segment stays intact. Files of a newer format under the device's own id stop it and are left alone. A pull whose head write fails writes it after a restart. A segment request that times out applies nothing, and the next pull fetches it, after a restart too. A head write that fails after its segment landed is written by the next sync. A segment with an op of an unknown type, or of a known type with a field of the wrong type, stops only its device; other devices' changes still apply and the library stays readable after a restart. A segment whose reply was lost and which another device read first is counted as published, not taken for a second installation, and is not sent again. A compaction whose head write fails is announced by the next sync. |
| Simultaneous saves (`simultaneous_saves`) | Both devices publish at the same moment. The same link saved on both becomes one item with both uids and both tags; different links both arrive; no conflict copies. Control with one shared file: over WebDAV without `If-Match` the second writer silently replaced the first; with `If-Match` it got 412. In a synced folder the tool kept one version and made `library.sync-conflict-1-a.json`. |
| A deleted item (`deleted_item`) | a deletes an item while b, offline, stars, tags and annotates it. The item stays deleted on both, and b's note is listed as recoverable. A delete made after seeing everything leaves nothing to recover. b saving the link again revives it under the same uid with its tags and notes, unread. |
| Re-save after collection (`resave_after_collection`) | a deletes an item while b, offline, saves the link again and tags it. A third device c has read all of a's segments. a's tombstone expires and a compacts. c, missing nothing, still joins the new snapshot. b returns. On all three devices the link stays, with only b's later tag. |
| Repeated compaction (`repeat_compaction`) | a compacts twice at the same sequence, the second time after the tombstone expired. The new snapshot takes a new name. On the folder transport it first reaches c truncated: c joins nothing and does not mark the head seen, then joins it once complete. All three devices drop what the delete saw. |
| Snapshot bootstrap with a slow clock (`skewed_bootstrap`) | c's clock runs 2 h behind and it learns the library from a's snapshot alone. Its HLC catches up with a's, so its relabel and retitle a minute later win on every device. Fifty star toggles leave one value and no replaced entries on every device. |
| A note after collection (`note_after_collection`) | a deletes an item; b, offline, rewrites a note, adds a highlight with a note and saves the link again; a compacts after expiry. The new highlight stays on the kept item, and the rewrite of the highlight the delete removed is listed as a recovered note. |
| Interrupted compaction (`compaction_interrupted`) | a compacts after an expired delete; the snapshot lands but the reply is lost. A failed request while a settles it leaves it pending. a then adopts and announces the snapshot; after a re-save, both libraries export the same. A later snapshot cut to 200 bytes at its final name is removed and written again on the retry, and a new device reads all four items. |
| A late snapshot upload (`late_snapshot_upload`) | a's compaction times out with nothing stored and a forgets it; the server then completes the upload. b does not join the unannounced snapshot, and after b saves the link again both libraries export the same. |
| A removed note arriving late (`removed_note_arrives_late`) | b removes a highlight after seeing a's note on it; x deletes the item seeing the removal but not the note, and c compacts before a's note reaches it. The note stays removed on all four devices. |
| A removed note, three devices (`removed_note_three_devices`) | b removes a highlight after seeing c's note on it; a has b's removal but not c's note when it deletes the item. The note is not listed as recoverable, and it does not come back after the tombstone expires and a compacts. |
| Expiry waits for what the delete saw (`expiry_waits`) | a deletes an item after seeing two saves of it; c, which has not received the second save, compacts after expiry. c keeps the tombstone, and the item stays deleted on all three devices. |
| A removed note after collection (`removed_note_after_collection`) | b, offline, writes a note and removes its highlight, then saves the link again, while a deletes the item and compacts after expiry. The item is kept without the highlight, and the removed note does not come back as a recovered note. |
| Replaced note and compaction (`superseded_after_compaction`) | b replaces a's note while c, which has b's files but not a's, deletes the item and compacts after expiry. a's replaced version does not come back on any device. |
| Stale device reconnect (`stale_reconnect`) | b is away 200 days with unsent edits. Meanwhile a deletes an item, keeps editing and compacts: its segments go, and the expired tombstone goes. b returns: the item does not come back. b's read mark and tag arrive. b's note on the removed item is kept as a recovered note. A third, new device converges from the snapshot, and the export is identical on all three. |
| Lost authorization (`lost_authorization`, WebDAV) | A revoked password gives 401; the edit waits in the outbox and is sent after signing in again. |
| Convergence property | 2,000 random three-device histories in CTest (24,000 run by hand): saves, edits, tags, highlights, notes, removals, deletes and compactions, with clock skew, exchanged in random partial orders. Every device and a join of the whole libraries as snapshots show the same library. A fresh device replaying all journals in another order, twice, does too whenever nothing was compacted. |
| Device property | 300 random three-device histories in CTest, and 600 more in which 15% of requests fail, half of them after taking effect (a lost reply). By hand: 2,400 more, plus 4,200 under Fable's fuzzer (separate folders filled in random order, 10–20% failures) and 2,500 under Opus's (lagging, held and truncated files, crashes). The two reviewers' harnesses are not in the repository; the CTest property with failures is the adapted, repeatable part. All go through the real publish, pull and compaction, with clock skew and expiring tombstones. Every device ends with the same library, and every note version that no edit replaced and no delete saw is shown: on an item, with a deleted item or as a recovered note. Adapted from the stress test the Fable review ran. |

Mutation checks, run by hand on the final version: each rule broken on purpose made the scenarios
or the property fail.

- a join that keeps components the other side has seen;
- letting deletes always win;
- dropping unseen annotations;
- dropping note conflicts;
- ordering by wall clock instead of HLC;
- ignoring checksums;
- snapshot names without the content hash;
- a snapshot join that leaves the HLC behind;
- turning off the duplicate-device checks;
- registers that keep only the winning value (23 of 3,000 histories diverge).

Checking the prototype found thirty-two problems in earlier versions, all fixed with a
regression above.

An adversarial sequence and the randomized property found four:
- registers that kept only the winner;
- joining snapshots only after a gap;
- records keyed by uid;
- expiring a tombstone before having what the delete saw.

The independent review found nine more. Claude Opus 5.5 and Claude Fable 5.2 both reported the
first four; Fable alone reported the last four:
- a snapshot rewritten under the same name was never joined again, and a snapshot that arrived
  after its head was never joined;
- a failed request during a pull hid the other device's edits;
- a copied profile or restored backup went undetected when its segment names differed;
- joining a snapshot did not advance the HLC;
- replaced values and note versions grew without bound (Opus);
- a note on a highlight that compaction dropped vanished from a kept item and from the export;
- compaction lost replaced-note entries, so a replaced version came back on some devices;
- a failed head write left a landed segment unannounced;
- one malformed op stopped all syncing.

A test written for the last two found one more: a head write treated any error as a stale ETag
and overwrote the head after a 503.

The re-check (round 2) found four more. Opus 5.5 reported them:
- a known op with a field of the wrong type still stopped syncing, or broke the library for good;
- a pull before the retry of a publish whose reply was lost was taken for a second installation;
- a failed head write after compaction was never retried;
- a note removed together with its highlight came back as a recovered note.

It also showed that the compaction expiry guard and the head-overwrite refusal had no test; both
now do. Fable 5.2's re-check found two more Important ones and several smaller ones:
- a snapshot that landed while its compaction was not recorded left devices disagreeing;
- a snapshot cut short at its final name was never repaired, and a new device read nothing;
- heads of the wrong shape stopped syncing, a tag key containing `|` was never pruned, and a pull's
  head write was not retried.

Fable's failure-injection fuzzer then found the last two: settling a pending snapshot forgot it
when a request failed, and a duplicate-device verdict could rest on an unreadable own directory.
The device property now injects the same failures.

The final re-check (round 3) found no Critical or Important problems. Opus 5.5 reported three
smaller ones, now fixed:
- malformed ops and snapshot highlights that validation still let through;
- compaction reading other devices' heads without the shape check;
- a note removed with its highlight coming back after compaction when the deleting device had the
  removal but not the note.

Fable 5.2's final re-check also found only smaller ones, now fixed:
- a removed note that reached the compacting device after the compaction came back;
- a snapshot upload that landed after its writer gave up on it was joined by readers;
- an older Rill treated a newer Rill's files under its own id as damage;
- a pull's head flag was saved apart from the library, and had no test.

## Resource limits

Measured with the prototype on 2,000 items (4 tags in rotation, a highlight with a 150-character
note on every other item, 6,000 ops). These are Python numbers; C++ over SQLite will be faster.

| | Measured | Recommended limit |
| --- | --- | --- |
| Segment | 500 ops: 180 KiB, 13 KiB gzipped | At most 500 ops per segment |
| Snapshot | 1,694 KiB, 158 KiB gzipped (about 870 bytes per item raw, 80 gzipped) | Gzip snapshots; one per device |
| Joining a 2,000-item snapshot into an empty library | 56 ms | — |
| One item after 1,000 more read toggles | 963 bytes, then 968 bytes | — |
| Idle poll, 2 devices | 2 requests: one `PROPFIND`, one `GET` that returns 304 | Poll every 5 min while Rill runs, and 10 s after a local change |
| Publishing one edit | 4 requests: `PROPFIND` of its own directory, a conditional `GET` of its own head (the duplicate-device check), and 2 `PUT`s (segment, head); `MKCOL` only the first time | Batch edits made within 10 s |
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
- **Recovered notes:** kept until the person exports or dismisses them. Dismissing needs its own op,
which removes the note versions on a collected record (RILL-57; not prototyped).

## Export path

Proposed for RILL-58, and built in part 2: `rill export --read-later FILE`, and Settings → Read Later →
Export, write `rill-readlater-export` version 1 JSON. There is no importer yet. It contains:

- every saved item with link, title, saved-at, read, starred, tags, highlights and notes,
  including conflicting copies;
- recovered notes.

The export works whether or not sync is on, and is the same on every synced device (tested). It
is the format a person keeps, and the intended import path for a new library. Netscape bookmark HTML for
other apps can follow. Bodies are not exported; the links are.

## Turning it off

- **Default:** sync is off. Read Later stays local-only until a person connects a location in
  Settings.
- **Disconnect:** stops every request at once and keeps the local library as it is. The device's
  files stay at the location. Removing them is not offered: they may hold the only copy of its
  edits that a device joining later could read. A device joining after that would get none of
  them (the review showed this). Removal can come later, once another device has written a
  snapshot that covers this device's edits.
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
- **The prototype's test outside this machine:** only Python 3.14 and 3.12 on Linux ran it. CTest
  also runs it in the AppImage build and in `scripts/check.sh` on macOS when Python 3.9 or later
  is present; without Python, CMake says it was not registered. In the AppImage build it now
  gates the release like every other test. It uses only temporary directories and loopback, and
  its seeds are fixed.
- **File systems without hard links:** the folder transport's create-only write uses `link()`.
  FAT, exFAT, SMB and some FUSE mounts lack it; RILL-58 needs a fallback (an exclusive create of
  the final name with `O_EXCL`, written through a temporary file first where possible).
- **Lost storage:** a location that was wiped (a missing own head while the local library has
  published ops). The intended behavior is that each device writes a fresh snapshot on its next
  sync. Not prototyped (built in RILL-58).

## For RILL-57 and RILL-58

- **No delete yet.** Rill has no way to remove a saved item; saved rows are kept for good. Deletion
  needs a local action and a tombstone before the merge can carry it.
- **Store needs:**
  - the dot and HLC of every component: saves, each value of read, starred, title and each tag,
    deletes, highlights, note versions and removals;
  - the values each write replaced;
  - the applied context, the snapshots already joined, and an outbox journal;
  - the device's current snapshot name, a pending snapshot name, and a "head needs writing" flag,
    saved in the same transaction as the library.
- **Stable identity:**
  - a device id stored in the profile, re-minted when the machine identity changes or when
    another installation is found using it;
  - one link with two uids: keep the local row and record the other uid as an alias, since ops
    and exports from other devices still name it.
- **Enrolling an existing library:** on first connect, each device sends its existing saves,
  tags, highlights and notes as ordinary ops. Two libraries that share links then meet as
  "same link, two uids".
- **Applying and parsing:** apply each pull in one SQLite transaction, as Store already does for
  bulk writes. Parse PROPFIND with QXmlStreamReader, which does not expand external entities.

## Assumptions made in this spike

- Read Later items are identified by `saved_items.uid` and grouped by their exact link, which is
  how Store deduplicates saves (`guid = url`). A save drops a link's `#section` before storing it
  (`readLaterUrl()`, RILL-94). Links stored earlier or received from another device keep theirs,
  and saving exactly such a link revives it.
- RILL-55's highlight schema (`uid`, quote, prefix, suffix, offsets, `text_hash`, note) is what
  syncs. It merged (schema version 7) while this spike was in review; `Store::moveHighlights`
  rewrites a highlight's anchor in place, so RILL-57 must keep the synced anchor beside it.
- One person's own devices share a location; there is no sharing between people.
- No client-side encryption in the first version. A passphrase-based encryption layer could wrap
  the envelope body later without changing the layout.

## RILL-57: the merge in Rill

The model, the format and the journal are in `src/core/sync/ReadLaterMerge.{h,cpp}` and
`src/core/store/ReadLaterJournal.cpp` (schema version 8). Nothing there depends on the transport:
Store hands out segments and snapshots as bytes with their names and takes other devices' bytes back.

- **Same model as the prototype.** `tst_readlatermerge` replays the prototype's random histories
  (`tests/fixtures/readlater-sync/merge-trace.json`, made by `make_merge_trace.py`) and requires its
  libraries byte for byte after every compaction and at the end, and its views and export.
- **Off until enabled.** `Store::enableReadLaterSync(deviceId)` turns the journal on and sends the
  existing library as ordinary ops. Triggers mark a link when its saved article, tags or highlights
  change on any connection; at the commit the journal sends the difference between the tables and
  the merged record. Applying ops writes the merged view back to the tables in the same transaction,
  so applying never makes ops of its own.
- **Local delete.** `Store::removeSavedItem()`; no UI yet.
- **Stricter than the prototype:** device ids are path-safe (`[A-Za-z0-9._-]`, at most 64), every
  field has a length limit (`kMax*` in `ReadLaterMerge.h`), an op's clock must be its own device's,
  and an op or snapshot dated more than a day ahead waits (`Refusal::Ahead`). A segment that starts
  past the next expected op is refused (`Refusal::Gap`), as are ops under the library's own id.
- **Note versions are not capped.** A cap that drops versions cannot agree across devices once an
  edit replaces some of them (the review found the order dependence); growth is bounded by what
  writers send. The limits on each op's fields, lists and segment size still apply.
- **Conflicting copies in the app.** The app shows one note per highlight, so the highlight's note
  holds the latest text and then each conflicting copy under "— Conflicting copy from another device
  —", as long as they fit in a note (10,000 characters). A local edit, clear or removal replaces only
  the versions the note showed, so no text is replaced unseen. A copy too long to show stays in the
  merge and in `readLaterSyncView()`.
- **Dismissing recovered notes** needs no new op: `Store::dismissReadLaterNote()` sends an
  `unhighlight` for the note's highlight, which removes the versions it saw from every list.
- **Links sync cannot carry** (over 8,192 characters; control characters, zero-width spaces or
  direction marks anywhere; zero-width joiners in the host) stay local-only and are never written
  over; no other device can name them. Saved links keep decoded characters such as spaces, and
  joiners in a path or query (Persian, Indic), and those sync.
- **A change no op can carry** is left out on its own: a highlight stays local with its note (the
  write-back keeps highlights the merge has never known, before or after the write) and the rest of
  its link syncs. Such a highlight goes with its link when another device deletes the link (logged).
  A link whose save no op can carry stays as it is until another device changes the same link,
  which then writes over it. Any other change no op can carry is reverted by the write-back. No
  writer in the app makes one (hashes are SHA-1, uids 32 hex digits, titles are cut, saves dated at
  most now); RILL-58 should show the warning these log. A save
  dated past the device's clock (saved while it ran ahead) is sent dated now. Nothing waits, so a
  link never sends stale values back over what other devices changed.
- **Stored sync state this version cannot read** keeps only that link marked: the user's write
  commits, the journal tries the link again at every commit, and applying, joining and compacting
  never write the merged view over it. An incoming segment that touches that link waits as a whole
  (`Refusal::Unreadable`, "not yet"), and so does a snapshot join or a compaction, which read the
  whole library.
- **Labels** travel and are merged as their sender wrote them; each device's tags table shows them
  through its own `Store::tagLabel`.
- **Created times** of highlights that arrive from another device are the time they arrived: a
  highlight op carries no clock of its own in format version 1.
- **Refused as another installation:** a segment or snapshot that has seen ops of this library it
  never made. The rest of the duplicate-device checks need the storage (RILL-58).
- **For RILL-58, before sync runs in the background:** the highlight note editor and its delete must
  compare and set. A local note edit replaces the versions the note showed when it is journaled,
  not when the editor opened, so a version applied while the editor is open could be replaced
  unseen. The editor should pass the text it loaded and be refused, or shown the new text, when the
  note changed meanwhile.
- **Left for RILL-58:** the device protocol around the files (heads, adopting a pending snapshot,
  the remaining duplicate-device checks, removing published segments), the transport, settings,
  turning sync off, the export command, showing recoverable and recovered notes in the app,
  extracting pages for items that arrive from another device, and recovery from a clock once set
  far ahead. The pending snapshot name and the "head needs writing" flag will need schema version 9.
- **Known limit:** a highlight id another link already uses here (only a damaged or hostile peer
  makes one) refuses that segment on this device until it is resolved.

## RILL-58, part 1: the sync engine

| Part | Where |
| --- | --- |
| HTTP: `PROPFIND`, `GET`, `PUT`, `DELETE`, `MKCOL` | `src/core/sync/WebDavClient.{h,cpp}`, behind `ReadLaterTransport.h` |
| The device protocol around the files | `src/core/sync/ReadLaterDevice.{h,cpp}` |
| Connect, preview, timing, sign-in, disconnect | `src/core/sync/ReadLaterSync.{h,cpp}` |
| State (schema version 9) | `src/core/store/ReadLaterJournal.cpp`, `Schema.h` |
| Password | `src/core/sources/Keyring.{h,cpp}`, shared with Miniflux |

`ReadLaterController` creates the `ReadLaterSync` (part 2).

### Behavior

- **Off by default.** Without a stored connection `start()` does nothing. The preview reads the
  location and writes nothing on either side.
- **Timing.** 5 s after the start, then every 5 minutes, and 10 s after a local change. After a
  failure the wait starts at 30 s and doubles up to an hour; a longer `Retry-After` wins, up to a day.
- **Lost authorization.** A 401 stops the timer, because repeating a refused password locks
  accounts. Edits wait until the next `signIn()` or `syncNow()`. A keyring that is locked or has no
  password is looked at again every 5 minutes, without a request.
- **Disconnect** ends the running request, deletes the stored connection and then the password. No
  request starts after the call returns. The library, its unsent edits, its device id and the files at
  the location stay. Connecting again continues as the same device. During a connection attempt it
  cancels the attempt and undoes what was stored. If the library cannot be written, the connection stays
  stored, nothing runs any more in this session, and the call can be repeated.
- **The password** is only in the system keyring. Its slot is a hash of the address, the user name, a
  random id of the connection, the machine and the path of the library. A copy of the library
  therefore finds no password and sends nothing until someone signs in.
- **Addresses.** HTTPS with a valid certificate, or HTTP to this machine. No redirect is followed.
  Only the check while connecting accepts one, to a path on the same server, and stores the new path.
- **Limits.** Listing 8 MB and 20,000 entries, head 1 MB, segment and snapshot 32 MB; 30 s of silence,
  2 minutes per request, 10 minutes per transfer. One sync reads 200 devices, the next one the
  following 200, and it says so.
- **Another device's files that cannot be read** (refused, locked, too large, damaged) wait and are
  reported. They do not fail the sync or hold up the other devices, and nothing that device may still
  need is removed.
- **Broken replies.** A listing that is incomplete, or not about the folder asked for, is a failure,
  never an empty folder: "the files are gone" is a decision the protocol acts on.

### After a crash

Every step may be the last one before the process dies.

| Stopped after | Next sync |
| --- | --- |
| A segment landed, not recorded | Finds its own ops in the segment and counts them as sent. |
| The segment is recorded, the head is not written | The "head needs writing" flag is stored with it, and the head is written. |
| A snapshot's name is recorded, nothing uploaded | Forgets the name. |
| The snapshot landed, not adopted | Adopts it: joins it and announces it. |
| The snapshot is adopted, the head is not written | Writes the head. Old segments are still there. |
| The head names the snapshot, old segments remain | Removes them at the next compaction. |
| Another device's ops are applied | They were committed together with the clock and the head marks. |
| The connection is stored, the password is not | Asks to sign in. |
| The connection is deleted, the password is not | Sync is off. An entry nothing points to stays in the keyring. Only a killed process leaves it: quitting normally still removes it. |

### Differences from the design above

- **Snapshots are not gzipped.** Compressed bytes depend on the zlib version, and the name is a hash
  of the bytes.
- **Compaction reads the snapshot back** and compares it before it removes a segment, so a server that
  answered 201 and kept nothing costs no data.
- **Lost files.** At every sync a device checks that its folder still holds everything it published,
  and its own head. When segments or the snapshot are missing it writes a new snapshot of its whole
  library. If the location's folder itself is gone, it reports that and creates nothing.
- **A lost head means a new device id.** The design refilled a wiped location under the same id. That
  loses edits when the library is a restored backup: the head was the only proof that its numbers had
  been used already, so new edits would reuse them and the other devices would skip them as known.
- **A new device id always starts with a snapshot** of the whole library. What was sent under the old id
  may not be at this location: the library may have moved to another one, or its files were deleted.
  The same holds for connecting a library that never wrote a head but has taken edits from others.
- **A library too large for one snapshot file** (32 MB) keeps syncing by segments. If files are missing
  then, sync reports a failure, because only a snapshot could replace them.
- **Two heads of the same length are written at least 1.1 s apart.** Some servers build an ETag from the
  size and the time in seconds, and a reader would never fetch the second one.
- **An idle device checks its own head too.** Otherwise a restored backup without new edits would never
  learn that it is behind.
- **Another installation with the same id** is also recognized before any conflict: the library stores
  a hash of the machine and its path, and takes a new device id when that changes. A home folder shared
  by two systems takes a new id at each change.
- **Shared unsent edits.** When a library is copied, both copies hold the same unsent edits. Those the
  other copy has already sent, with the same content, count as sent before this one takes a new id. Where
  only a snapshot is left to compare with, they count up to the first one that it does not show. (Up to the
  last one it shows was wrong, fixed in part 2: two copies that made different edits and then the same
  removal lost the different ones on every device.) An edit that a later one replaced is no longer shown, so
  it and those after it are sent once more under the new id. That loses nothing and all devices agree, but
  something changed since the first sending can come back once: an older text of a note as a conflicting copy,
  a removed highlight, a deleted page.
- **The same edit under two ids.** It still happens when a copy syncs before its original, and when two
  computers with copies of one library both turn sync on. Two merge rules, not in the prototype, make it
  harmless: the same note text twice is one note, not a conflict, and of a highlight's two origins every
  device keeps the same one (the first by dot). Before, each device kept the one that arrived first, and
  a removal could count on one device and not on another.

  An alternative was built and taken out again: letting the copy keep the original's numbers for the
  shared edits. Nothing in the original's own folder would then show that those numbers are used, and an
  original restored from an older backup would use them again and lose the new edits everywhere.
- **Segments are also cut at 2 MB**, not only by the number of ops.
- **Saving again with a clock that runs behind** (a fault of RILL-57, found by the scenario replay):
  the journal sent a save only when its time was later than the last one. A save made after the clock
  was set back was undone, and a delete elsewhere took the link. It is now sent whenever the time differs.
- **Notes are compared and set.** Editing or deleting a highlight passes the note the person saw. If
  another device changed it meanwhile, Rill refuses, keeps the typed text and shows the message once; the
  second save replaces it knowingly. Deleting a saved article does the same with all its highlights and
  notes.

### Evidence

- `tst_readlaterscenarios` runs the prototype's scenarios through the engine's protocol over HTTP and
  compares them with the same `expected/` files. It also runs random histories with lost requests, lost
  replies, copied and moved libraries and wiped locations. `RILL_SYNC_SEED` and `RILL_SYNC_TRIALS` run
  more of them.
- `tst_readlaterdevice` kills a real process at every request of a sync, and covers full disks, wiped
  locations, damaged and out-of-order files, hostile devices and every listed status.
- `tst_readlatersync` has the acceptance cases of RILL-58 on two profiles. `tst_webdavclient` has
  certificates, redirects, limits, timeouts and malformed listings.
- `scripts/webdav-servers.sh` runs the acceptance cases against real servers in throwaway containers on
  127.0.0.1. It is not part of the normal test run. On 22 December 2026, on Linux, all cases passed on
  all three servers, including a kill at every request:

| Server | `If-None-Match: *` | `If-Match` | ETags |
| --- | --- | --- | --- |
| Nextcloud 35.0.4 (SQLite) | refused with 412 | honored | strong, the same from `PUT`, `GET` and `PROPFIND` |
| Apache 2.4.72 `mod_dav` | refused with 412 | honored | none on `PUT`; weak for the first second or two of a file, then strong |
| rclone 1.76.1 `serve webdav` | **ignored** | **ignored** | strong, but `PUT` returns another one than `GET` |

### Not verified

- macOS: the Keychain, the machine id and TLS with the system's certificates. The code is shared; nothing
  ran there.
- Real servers over HTTPS. TLS is tested with a local server and made-up certificates.
- Hosted services, proxies in front of a server, and Nextcloud's background jobs over days.

### Known limits

- Two installations with one device id that sync at the same moment can both pass the check once; the
  next sync finds it.
- A highlight made in the shared unsent edits of a copied library can end differently on two devices if
  it was deleted and its deletion expired (180 days) before the copy syncs for the first time.
- Edits made while the clock was more than a day ahead wait until the clock reaches that date. Other
  devices' edits still arrive. Dating them again is open.
- After a library was copied, an edit that both copies send can undo what happened to it in between: a
  link or highlight that a third device deleted can come back, and a note that one copy had replaced can
  return beside the new one as a conflicting copy. Nothing is lost.
- Folders of devices that never return stay at the location, also those of ids a device gave up.
- Quitting waits for a running keyring call, at most half a minute.
- Sync writes in a transaction of its own connection, and an edit in the app waits for it. With 5,000
  links on each side the first sync takes 3 to 7 s, and an edit made meanwhile waited up to 2 s. Rill
  refuses an edit after 5 s, so a first sync of a much larger library can refuse one. Later syncs held
  an edit for less than half a second.

## RILL-58, part 2: sync in the app

| Part | Where |
| --- | --- |
| Status, advice, recovered notes, export for the interface | `src/app/ReadLaterController.{h,cpp}`, `App.readLater` in QML |
| The text of pages that arrive | `src/app/ArrivedPages.{h,cpp}`, `AppController::fetchArrivedPage()` |
| Settings → Read Later sync | `ReadLaterSyncSettings.qml`, `ReadLaterSyncDialog.qml` |
| The notice at the bottom of the window | `syncNotice` in `Main.qml` |
| `rill export --read-later` | `src/app/cli/Commands.cpp`, `Store::readLaterExport()` |

### Behavior

- **Only the window syncs.** `main.cpp` starts it after the window has loaded. Commands open the library for
  a moment and leave their changes for it. Without a stored connection nothing runs: no request, no
  keyring call, no file.
- **Preview first.** The dialog connects only with the address a preview has answered for. Changing a field
  takes the preview back. Closing the dialog cancels the request and undoes a connection being made.
- **A failure in the background** changes the notice at the bottom of the window and nothing else: no
  dialog, no toast, no focus change. It stays until the cause is gone. In order: sign in, no password in the
  keyring, not syncing, a newer Rill needed, files that cannot be read, recovered notes not seen yet.
- **A new device id** is worded as what it means for the person: Rill continues as a new device, after
  connecting to another folder, after a copy or a restore, or because the files in the folder were gone,
  and nothing was lost.
- **Recovered notes** are read from a snapshot on another thread, again after every sync or edit that changed the
  sync state. Listed are notes of deleted pages, and copies that would make a note longer than one can be,
  which no page shows. The latter cannot be dismissed on their own: they go with their highlight. If
  reading fails, the list keeps what it had and says so. Dismissing asks first, and is refused when the note is
  no longer what the list showed: a text another device added meanwhile would go unread. Notes count as
  seen once the person has scrolled to them.
- **Pages that arrive** are found in the library, not in a queue: saved by another device, without a text.
  One at a time, a second apart, the latest first, and only once a sync has gone through in this session.
  An attempt is written down before it starts and then repeated after an hour, a day and a week. Quitting
  takes the running one back, a crash does not. A computer that is offline does not sync, so it asks for no
  pages either, and what fails until the next sync notices is tried again like any other. Dead links
  must not hold up the pages after them. Opening a page gets its text at once. The synced title stays, even when it is only the link, because
  devices that each took the website's title would send them back and forth.
- **Links are not trusted.** Whoever can write to the location can put any link there. By itself Rill therefore
  asks only public addresses, looked up before the request and before every redirect. An address in the local
  network, or in one this computer has a public address in, is asked only when a person opens the page. The
  images of a page are fetched only then too. Nothing a website answers goes to the location, not even its title.
- **The export** merges in memory where sync has ever been on, and lays the Read Later tables over the result, so it
  has the last edits even if they are not journaled yet. Sync data that cannot be read costs recovered
  notes, never links, and the command says how many.

### Differences from the design above

- The export is under Settings → Import & export, beside the OPML export, not in a Read Later page.
- The device has no name. A person sees "another device" and how many there are, never an id.

### Known limits

- A page whose text was tried four times stays a link until someone opens it. So does one in the local network,
  and every page where only a proxy can look names up.
- Images in the text of an arrived page load like those of any other article once the page is open. Turning
  **Keep saved images offline** on fetches those of every saved page, opened or not, but only from public addresses,
  checked like those of the pages (RILL-110). A page someone saves or opens may also store images from its own scheme,
  host and port, wherever that is. The rest are skipped, and so is every other image where only a proxy can look names up.
- The address check asks for the name, and Qt asks again for the request. Both get one answer from Qt's cache unless it
  expires in between, so someone who controls the name's DNS and hits that moment could cause one request to a local
  address. Its answer would only be seen here. Qt cannot be told which address to use.
- The attempts and the notes already seen are kept in the cache directory. Without it Rill tries again and
  announces the notes again.
- A reply that is cut short is recognized by its `Content-Length`. One without that header, a chunked
  one for example, may pass as complete; listings and Rill's own files are also checked by their content.

### Not verified

- macOS and Windows: only the shared code is tested there.
- Hosted services over days, as in part 1.
