"""Read Later sync prototype for RILL-56: the library model, the sync format and the device.

This is research code, not product code. It shows that one on-storage layout works over both
transports the spike compares (a WebDAV location and a synchronized folder), and that the merge
rules keep the promises in docs/superpowers/specs/read-later-sync.md. RILL-57 reimplements the
model in C++ against the real Store; nothing here is linked into Rill.

Layout on the shared storage (the same for both transports):

    devices/<device>/seg-<first>-<last>.json   immutable journal segments, created once, never edited
    devices/<device>/snap-<seq>.json           the device's compacted library (written by compaction)
    devices/<device>/head.json                 the device's progress; only that device writes it

No two devices ever write the same path, so a synchronized folder never makes conflict copies of
sync data and a WebDAV server never sees two writers race for one resource.

The library is a state-based CRDT keyed by the saved item's uid (Rill's saved_items.uid):

- every component of an item (a save, a value of read, starred, title or a tag, a delete, a
  highlight, a note version, a highlight removal) carries the dot (device:seq) of the op that made
  it, and the state carries the dots it has applied (its context). A join keeps a component both
  sides hold, and one that only one side holds unless the other side has already seen its dot:
  then the other side replaced or removed it. Compaction can therefore drop a tombstone, and what
  it saw, without any of it coming back from a device that was away;
- read, starred, title and each tag keep every value no later write saw; a reader shows the latest
  by hybrid logical clock (HLC), so a device whose clock runs behind still orders its edit after
  everything it has seen, and removing the latest value never leaves devices disagreeing;
- each note keeps every concurrent text: one shown, the rest as conflict copies;
- a delete records what its device had seen. It removes only the saves it saw: a save it never saw
  (an explicit re-save, or the same link saved elsewhere) keeps the item. Edits never revive it,
  and annotations it never saw stay recoverable.
"""

from __future__ import annotations

import copy
import hashlib
import json
import os
import random
import unicodedata

FORMAT = "rill-readlater-sync"
VERSION = 1
EXPORT_FORMAT = "rill-readlater-export"

DAY_MS = 24 * 60 * 60 * 1000
RETENTION_MS = 180 * DAY_MS          # tombstones, and how long a silent device still holds back compaction
SEGMENT_MAX_OPS = 500                # ops per journal segment
COMPACT_AFTER_SEGMENTS = 8           # own segments before a device writes a snapshot


class SyncError(Exception):
    """A transport or format problem that leaves the local library as it was."""


class DuplicateDevice(SyncError):
    """Two installations share a device id. Publishing stops until one takes a new id."""


class NewerFormat(SyncError):
    """Data written by a newer Rill. Applying none of it keeps the library intact."""


# ---------------------------------------------------------------------------------------------
# Small helpers


def canonical(obj) -> bytes:
    return json.dumps(obj, sort_keys=True, separators=(",", ":"), ensure_ascii=False).encode()


def sha256(obj) -> str:
    return hashlib.sha256(canonical(obj)).hexdigest()


def tag_key(label: str) -> str:
    """Approximates Store::tagKey: compatibility-folded, case-folded, whitespace collapsed."""
    text = unicodedata.normalize("NFKC", label).casefold()
    text = "".join(ch for ch in text if unicodedata.category(ch) != "Cf")
    return " ".join(text.split())


def tag_label(label: str) -> str:
    return " ".join(unicodedata.normalize("NFC", label).split())


def dot_parts(dot: str):
    dev, seq = dot.rsplit(":", 1)
    return dev, int(seq)


def covered(dot: str, ctx: dict) -> bool:
    dev, seq = dot_parts(dot)
    return seq <= ctx.get(dev, 0)


def vmax(a: dict, b: dict) -> dict:
    out = dict(a)
    for k, v in b.items():
        if v > out.get(k, 0):
            out[k] = v
    return out


def hlc_key(h):
    return (h[0], h[1], h[2])


def lww(a, b):
    """A register is [value, hlc, dot]. The later HLC wins; equal HLCs are the same op."""
    if a is None:
        return b
    if b is None:
        return a
    return a if hlc_key(a[1]) >= hlc_key(b[1]) else b


# ---------------------------------------------------------------------------------------------
# Records and join
#
# Every component of a record (a save, a register value, a tag value, a delete, a highlight, a
# note version, a highlight removal) carries the dot of the op that made it, and every state
# carries the dots it has applied (its context). A join keeps a component both sides hold, and a
# component one side holds unless the other side has already seen its dot: then the other side
# replaced or removed it. That one rule lets compaction drop a tombstone without anything it saw
# coming back from a device that was away.


def empty_state() -> dict:
    return {"items": {}, "labels": {}, "ctx": {}}


def empty_item() -> dict:
    return {"url": None, "origin": [], "saves": {}, "title": {}, "read": {}, "starred": {},
            "tags": {}, "replaced": [], "deletes": {}, "highlights": {}}


def empty_highlight() -> dict:
    return {"made": None, "note_quote": None, "notes": {}, "superseded": [], "removals": {}}


def join_components(a: dict, a_ctx: dict, b: dict, b_ctx: dict) -> dict:
    out = {}
    for dot in set(a) | set(b):
        if dot in a and dot in b:
            out[dot] = copy.deepcopy(a[dot])
        elif dot in a:
            if not covered(dot, b_ctx):
                out[dot] = copy.deepcopy(a[dot])
        elif not covered(dot, a_ctx):
            out[dot] = copy.deepcopy(b[dot])
    return out


def register_value(components: dict, replaced, register: str):
    """A register keeps every value no later write saw; a reader shows the latest by HLC.
    `replaced` holds "<register>|<dot>" entries: one op's dot can make values in two registers."""
    live = [v for d, v in components.items() if f"{register}|{d}" not in replaced]
    if not live:
        return None
    return max(live, key=lambda v: hlc_key(v[1]))[0]


def live_dots(components: dict, replaced, register: str) -> list:
    return sorted(f"{register}|{d}" for d in components if f"{register}|{d}" not in replaced)


def join_highlight(a, a_ctx: dict, b, b_ctx: dict):
    a, b = a or empty_highlight(), b or empty_highlight()
    out = empty_highlight()
    ma, mb = a["made"], b["made"]
    if ma and mb:
        out["made"] = copy.deepcopy(ma)
    elif ma and not covered(ma["dot"], b_ctx):
        out["made"] = copy.deepcopy(ma)
    elif mb and not covered(mb["dot"], a_ctx):
        out["made"] = copy.deepcopy(mb)
    out["note_quote"] = a["note_quote"] or b["note_quote"]
    out["notes"] = join_components(a["notes"], a_ctx, b["notes"], b_ctx)
    out["removals"] = join_components(a["removals"], a_ctx, b["removals"], b_ctx)
    out["superseded"] = sorted(set(a["superseded"]) | set(b["superseded"]))
    if not (out["made"] or out["notes"] or out["removals"]):
        return None
    return out


def join_item(a, a_ctx: dict, b, b_ctx: dict):
    a, b = a or empty_item(), b or empty_item()
    out = empty_item()
    out["url"] = a["url"] or b["url"]
    out["origin"] = sorted(set(a["origin"]) | set(b["origin"]) | set(a["saves"]) | set(b["saves"]))
    out["saves"] = join_components(a["saves"], a_ctx, b["saves"], b_ctx)
    for field in ("title", "read", "starred"):
        out[field] = join_components(a[field], a_ctx, b[field], b_ctx)
    for key in set(a["tags"]) | set(b["tags"]):
        value = join_components(a["tags"].get(key, {}), a_ctx, b["tags"].get(key, {}), b_ctx)
        if value:
            out["tags"][key] = value
    out["replaced"] = sorted(set(a["replaced"]) | set(b["replaced"]))
    out["deletes"] = join_components(a["deletes"], a_ctx, b["deletes"], b_ctx)
    for hid in set(a["highlights"]) | set(b["highlights"]):
        h = join_highlight(a["highlights"].get(hid), a_ctx, b["highlights"].get(hid), b_ctx)
        if h:
            out["highlights"][hid] = h
    if not (out["saves"] or out["title"] or out["read"] or out["starred"] or out["tags"] or out["deletes"]
            or out["highlights"]):
        return None
    return out


def join(left: dict, right: dict) -> dict:
    """Commutative, associative and idempotent: the only way state changes."""
    out = empty_state()
    for uid in set(left["items"]) | set(right["items"]):
        rec = join_item(left["items"].get(uid), left["ctx"], right["items"].get(uid), right["ctx"])
        if rec is not None:
            out["items"][uid] = rec
    for key in set(left["labels"]) | set(right["labels"]):
        out["labels"][key] = copy.deepcopy(lww(left["labels"].get(key), right["labels"].get(key)))
    out["ctx"] = vmax(left["ctx"], right["ctx"])
    return out


# ---------------------------------------------------------------------------------------------
# Ops: each one is a small state (a delta) joined into the library


def op_delta(op: dict) -> dict:
    delta = empty_state()
    kind, dot, hlc = op["type"], op["dot"], op["hlc"]
    uids = op.get("uids") or [op["uid"]]
    for uid in uids:
        item = empty_item()
        item["url"] = op["url"]
        item["origin"] = sorted(op.get("origin", []))
        item["replaced"] = sorted(op.get("replaces", []))
        if kind == "save":
            item["saves"] = {dot: op["saved_at"]}
            item["read"] = {dot: [False, hlc]}
            if op.get("title"):
                item["title"] = {dot: [op["title"], hlc]}
        elif kind == "set":
            item[op["field"]] = {dot: [op["value"], hlc]}
        elif kind == "tag":
            key = tag_key(op["label"])
            item["tags"][key] = {dot: [op["on"], hlc]}
            if op["on"]:
                delta["labels"][key] = [tag_label(op["label"]), hlc, dot]
        elif kind == "highlight":
            h = empty_highlight()
            h["made"] = {"dot": dot, "quote": op["quote"], "prefix": op["prefix"], "suffix": op["suffix"],
                         "start": op["start"], "end": op["end"], "text_hash": op["text_hash"]}
            item["highlights"][op["hid"]] = h
        elif kind == "note":
            h = empty_highlight()
            h["note_quote"] = op.get("quote")
            h["notes"] = {dot: [op["text"], hlc]}
            h["superseded"] = [op["base"]] if op.get("base") else []
            item["highlights"][op["hid"]] = h
        elif kind == "unhighlight":
            h = empty_highlight()
            h["removals"] = {dot: dict(op["seen"])}
            item["highlights"][op["hid"]] = h
        elif kind == "delete":
            item["deletes"] = {dot: {"hlc": hlc, "seen": dict(op["seen"])}}
        else:
            raise SyncError(f"unknown op {kind}")
        delta["items"][uid] = item
    return delta


def apply_op(state: dict, op: dict) -> dict:
    """join(state, op_delta(op)), touching only the op's records: a delta's context is empty, so
    every record it does not name comes through the join unchanged."""
    delta = op_delta(op)
    part = {"items": {uid: state["items"][uid] for uid in delta["items"] if uid in state["items"]},
            "labels": {k: state["labels"][k] for k in delta["labels"] if k in state["labels"]},
            "ctx": state["ctx"]}
    joined = join(part, delta)
    out = {"items": dict(state["items"]), "labels": dict(state["labels"]), "ctx": dict(joined["ctx"])}
    for uid in delta["items"]:
        if uid in joined["items"]:
            out["items"][uid] = joined["items"][uid]
        else:
            out["items"].pop(uid, None)
    out["labels"].update(joined["labels"])
    dev, seq = dot_parts(op["dot"])
    out["ctx"][dev] = max(out["ctx"].get(dev, 0), seq)
    return out


# ---------------------------------------------------------------------------------------------
# What a reader sees


def note_view(h: dict):
    live = {d: v for d, v in h["notes"].items() if d not in set(h["superseded"])}
    if not live:
        return None, None, []
    order = sorted(live.items(), key=lambda kv: hlc_key(kv[1][1]), reverse=True)
    return order[0][0], order[0][1][0], [v[0] for _, v in order[1:]]


def annotation_dots(h: dict):
    return list(h["notes"]) + ([h["made"]["dot"]] if h["made"] else [])


def seen_by(components: dict) -> dict:
    seen = {}
    for c in components.values():
        seen = vmax(seen, c["seen"] if "seen" in c else c)
    return seen


def highlight_alive(h: dict) -> bool:
    if h["made"] is None:
        return False          # a note whose highlight has not arrived yet, or was removed
    if not h["removals"]:
        return True
    seen = seen_by(h["removals"])
    return any(not covered(d, seen) for d in annotation_dots(h))


def unseen_annotations(rec: dict, seen: dict) -> dict:
    """The highlights and note versions a device that had applied `seen` never saw."""
    out = {}
    for hid, h in rec["highlights"].items():
        if h["made"] and not covered(h["made"]["dot"], seen):
            out[hid] = copy.deepcopy(h)
            continue
        versions = {d: v for d, v in h["notes"].items() if not covered(d, seen)}
        if versions:
            kept = copy.deepcopy(h)
            kept["notes"] = versions
            out[hid] = kept
    return out


def describe_highlight(hid: str, h: dict) -> dict:
    _, note, conflicts = note_view(h)
    quote = h["made"]["quote"] if h["made"] else h["note_quote"]
    return {"id": hid, "quote": quote, "note": note, "conflicts": sorted(conflicts)}


def groups(state: dict) -> dict:
    """Records of the same link are one item: two devices that saved it offline made two uids."""
    by_url = {}
    for uid, rec in state["items"].items():
        if rec["saves"]:
            by_url.setdefault(rec["url"], []).append(uid)
    return {url: sorted(uids) for url, uids in by_url.items()}


def merged(state: dict, uids) -> dict:
    """The union of a link's records (different uids never remove each other's components)."""
    rec = empty_item()
    for uid in uids:
        rec = join_item(rec, {}, state["items"][uid], {})
    return rec


def is_deleted(rec: dict) -> bool:
    return bool(rec["deletes"]) and all(covered(d, seen_by(rec["deletes"])) for d in rec["saves"])


def view(state: dict) -> dict:
    """The library as a person sees it, in a canonical order, without clocks or dots."""
    items, deleted, recovered = [], [], []
    for url, uids in sorted(groups(state).items()):
        rec = merged(state, uids)
        if is_deleted(rec):
            unseen = unseen_annotations(rec, seen_by(rec["deletes"]))
            deleted.append({"url": url, "recoverable": [describe_highlight(h, v) for h, v in sorted(unseen.items())]})
            continue
        tags = sorted(state["labels"][k][0] for k, v in rec["tags"].items() if register_value(v, rec["replaced"], "tag:" + k))
        highlights = [describe_highlight(hid, h) for hid, h in sorted(rec["highlights"].items(),
                                                                       key=lambda kv: (kv[1]["made"]["start"]
                                                                                       if kv[1]["made"] else 0, kv[0]))
                      if highlight_alive(h)]
        items.append({"uid": uids[0], "uids": uids, "url": url,
                      "title": register_value(rec["title"], rec["replaced"], "title") or url,
                      "saved_at": min(rec["saves"].values()),
                      "read": bool(register_value(rec["read"], rec["replaced"], "read")),
                      "starred": bool(register_value(rec["starred"], rec["replaced"], "starred")),
                      "tags": tags, "highlights": highlights})
    for uid, rec in sorted(state["items"].items()):
        if rec["saves"] or not rec["origin"] or not all(covered(d, state["ctx"]) for d in rec["origin"]):
            continue          # alive, or still waiting for its save to arrive
        notes = [describe_highlight(h, v) for h, v in sorted(rec["highlights"].items()) if v["notes"] or v["made"]]
        if notes:
            recovered.append({"url": rec["url"], "uid": uid, "notes": notes})
    return {"items": items, "deleted": deleted, "recovered": recovered}


def export_library(state: dict) -> dict:
    """The export path: everything a person made, readable without Rill, importable by a new device."""
    v = view(state)
    return {"format": EXPORT_FORMAT, "version": VERSION, "items": v["items"],
            "recovered_notes": v["recovered"] + [{"url": d["url"], "notes": d["recoverable"]}
                                                 for d in v["deleted"] if d["recoverable"]]}


def strip_seen(rec: dict, seen: dict):
    """The record without its deletes and without every component `seen` covers."""
    def unseen(components):
        return {d: v for d, v in components.items() if not covered(d, seen)}
    out = empty_item()
    out["url"], out["origin"] = rec["url"], sorted(set(rec["origin"]) | set(rec["saves"]))
    out["saves"] = unseen(rec["saves"])
    for field in ("title", "read", "starred"):
        out[field] = unseen(rec[field])
    out["tags"] = {k: unseen(v) for k, v in rec["tags"].items() if unseen(v)}
    out["replaced"] = rec["replaced"]
    for hid, h in rec["highlights"].items():
        kept = empty_highlight()
        kept["made"] = h["made"] if h["made"] and not covered(h["made"]["dot"], seen) else None
        kept["note_quote"] = h["note_quote"] or (h["made"]["quote"] if h["made"] else None)
        kept["notes"], kept["removals"] = unseen(h["notes"]), unseen(h["removals"])
        kept["superseded"] = h["superseded"]
        if kept["made"] or kept["notes"] or kept["removals"]:
            out["highlights"][hid] = kept
    if not (out["saves"] or out["title"] or out["read"] or out["starred"] or out["tags"] or out["highlights"]):
        return None
    return copy.deepcopy(out)


def compact(state: dict, now_ms: int, retention_ms: int = RETENTION_MS) -> dict:
    """A snapshot of the state with tombstones older than the retention dropped, together with
    everything the deleting devices had seen. What they never saw stays: notes as recovered notes."""
    out = copy.deepcopy(state)
    for url, uids in groups(state).items():
        rec = merged(state, uids)
        if not is_deleted(rec) or max(d["hlc"][0] for d in rec["deletes"].values()) >= now_ms - retention_ms:
            continue
        seen = seen_by(rec["deletes"])
        for uid in uids:
            kept = strip_seen(state["items"][uid], seen)
            if kept:
                out["items"][uid] = kept
            else:
                del out["items"][uid]
    return out


# ---------------------------------------------------------------------------------------------
# Files on the shared storage


def segment_name(first: int, last: int) -> str:
    return f"seg-{first:012d}-{last:012d}.json"


def parse_segment_name(name: str):
    if not (name.startswith("seg-") and name.endswith(".json")):
        return None
    try:
        first, last = name[4:-5].split("-")
        return int(first), int(last)
    except ValueError:
        return None


def snapshot_name(seq: int) -> str:
    return f"snap-{seq:012d}.json"


def check_envelope(doc, kind: str, device: str):
    if not isinstance(doc, dict) or doc.get("format") != FORMAT or doc.get("kind") != kind:
        raise SyncError(f"not a {kind}")
    if not isinstance(doc.get("version"), int):
        raise SyncError("no version")
    if doc["version"] > VERSION:
        raise NewerFormat(f"{kind} version {doc['version']} is newer than {VERSION}")
    if doc.get("device") != device:
        raise SyncError(f"{kind} belongs to {doc.get('device')}, found under {device}")
    if sha256(doc.get("body")) != doc.get("sha256"):
        raise SyncError(f"{kind} checksum mismatch")


def encode(kind: str, device: str, body) -> bytes:
    return canonical({"format": FORMAT, "version": VERSION, "kind": kind, "device": device,
                      "body": body, "sha256": sha256(body)})


def decode(data: bytes, kind: str, device: str):
    try:
        doc = json.loads(data.decode())
    except (UnicodeDecodeError, json.JSONDecodeError) as e:
        raise SyncError(f"unreadable {kind}: {e}") from None
    check_envelope(doc, kind, device)
    return doc["body"]


# ---------------------------------------------------------------------------------------------
# A device: one Rill profile with its own library, clock and outbox


class Clock:
    """The wall clock a scenario controls. A device's skew is added to it."""

    def __init__(self, ms: int):
        self.ms = ms

    def advance(self, ms: int):
        self.ms += ms


class Interrupted(Exception):
    """A test hook stopped a device in the middle of an operation, as a crash would."""


class Device:
    def __init__(self, device_id: str, profile_dir: str, clock: Clock, transport, skew_ms: int = 0, seed: int = 0):
        self.id = device_id
        self.profile = profile_dir
        self.clock = clock
        self.skew_ms = skew_ms
        self.transport = transport
        self.rng = random.Random(seed)
        self.crash_after_segments = None      # test hook for an interrupted pull
        os.makedirs(profile_dir, exist_ok=True)
        if not self.load():
            self.state, self.hlc, self.seq, self.outbox = empty_state(), [0, 0], 0, []
            self.head_etag, self.head_cache, self.joined = None, {}, {}
            self.save_profile()
        self.stats = {"applied_ops": 0, "skipped": []}

    # --- the local profile, written atomically as Rill's SQLite transaction would be

    def _profile_path(self):
        return os.path.join(self.profile, "profile.json")

    def load(self) -> bool:
        try:
            with open(self._profile_path(), "rb") as f:
                p = json.load(f)
        except FileNotFoundError:
            return False
        self.state, self.hlc, self.seq, self.outbox = p["state"], p["hlc"], p["seq"], p["outbox"]
        self.head_etag, self.head_cache, self.joined = p["head_etag"], p["head_cache"], p["joined"]
        self.rng.setstate(tuple(p["rng"][0:1]) + (tuple(p["rng"][1]),) + tuple(p["rng"][2:]))
        return True

    def save_profile(self):
        p = {"state": self.state, "hlc": self.hlc, "seq": self.seq, "outbox": self.outbox,
             "head_etag": self.head_etag, "head_cache": self.head_cache, "joined": self.joined,
             "rng": list(self.rng.getstate())}
        tmp = self._profile_path() + ".tmp"
        with open(tmp, "w") as f:
            json.dump(p, f)
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp, self._profile_path())

    # --- clock

    def now(self) -> int:
        return self.clock.ms + self.skew_ms

    def tick(self):
        wall = self.now()
        if wall > self.hlc[0]:
            self.hlc = [wall, 0]
        else:
            self.hlc = [self.hlc[0], self.hlc[1] + 1]
        return [self.hlc[0], self.hlc[1], self.id]

    def observe(self, hlc):
        if (hlc[0], hlc[1]) > tuple(self.hlc):
            self.hlc = [hlc[0], hlc[1]]

    # --- local edits, as the UI would make them

    def view(self):
        return view(self.state)

    def _group(self, url):
        return groups(self.state).get(url)

    def _uid(self, url):
        uids = self._group(url)
        if not uids:
            raise KeyError(f"{self.id} has no saved item for {url}")
        return uids[0]

    def _emit(self, op: dict):
        self.seq += 1
        op["dot"] = f"{self.id}:{self.seq}"
        op["hlc"] = self.tick()
        self.state = apply_op(self.state, op)
        self.outbox.append(op)
        self.save_profile()
        return op

    def _edit(self, url, **fields):
        uid = self._uid(url)
        rec = merged(self.state, self._group(url))
        # A register write names the values it replaces, so a reader never has to guess which of
        # two values came later causally, and removing one never brings back what it replaced.
        if fields["type"] == "set":
            fields["replaces"] = live_dots(rec[fields["field"]], rec["replaced"], fields["field"])
        elif fields["type"] == "tag":
            key = tag_key(fields["label"])
            fields["replaces"] = live_dots(rec["tags"].get(key, {}), rec["replaced"], "tag:" + key)
        return self._emit({"uid": uid, "url": url, "origin": sorted(rec["saves"]), **fields})

    def save(self, url: str, title: str = None):
        uids = self._group(url)      # a deleted item keeps its record: saving it again revives the same uid
        uid = uids[0] if uids else f"{self.rng.getrandbits(128):032x}"
        replaces = []
        if uids:
            rec = merged(self.state, uids)
            replaces = live_dots(rec["read"], rec["replaced"], "read") + \
                (live_dots(rec["title"], rec["replaced"], "title") if title else [])
        return self._emit({"type": "save", "uid": uid, "url": url, "title": title, "saved_at": self.now(),
                           "replaces": replaces})

    def set_read(self, url, read=True):
        return self._edit(url, type="set", field="read", value=read)

    def set_starred(self, url, starred=True):
        return self._edit(url, type="set", field="starred", value=starred)

    def set_title(self, url, title):
        return self._edit(url, type="set", field="title", value=title)

    def tag(self, url, label, on=True):
        return self._edit(url, type="tag", label=label, on=on)

    def highlight(self, url, quote, prefix="", suffix="", start=0, text_hash="h1"):
        hid = f"{self.rng.getrandbits(128):032x}"
        self._edit(url, type="highlight", hid=hid, quote=quote, prefix=prefix, suffix=suffix,
                   start=start, end=start + len(quote), text_hash=text_hash)
        return hid

    def _find_highlight(self, hid):
        for url, uids in groups(self.state).items():
            rec = merged(self.state, uids)
            if hid in rec["highlights"]:
                return url, rec["highlights"][hid]
        raise KeyError(hid)

    def note(self, hid, text):
        url, h = self._find_highlight(hid)
        base, _, _ = note_view(h)
        return self._edit(url, type="note", hid=hid, text=text, base=base,
                          quote=h["made"]["quote"] if h["made"] else h["note_quote"])

    def unhighlight(self, hid):
        url, _ = self._find_highlight(hid)
        return self._edit(url, type="unhighlight", hid=hid, seen=dict(self.state["ctx"]))

    def delete(self, url):
        uids = self._group(url)
        rec = merged(self.state, uids)
        return self._emit({"type": "delete", "uids": uids, "uid": uids[0], "url": url, "origin": sorted(rec["saves"]),
                           "seen": dict(self.state["ctx"])})

    # --- publishing

    def _dir(self, device=None):
        return f"devices/{device or self.id}"

    def publish(self, interrupt_after_bytes=None):
        """Writes the outbox as one new segment, then the head. A retry after any failure writes the
        same segment again: the name and bytes depend only on the ops, so it lands once."""
        if not self.outbox:
            return False
        ops = self.outbox[:SEGMENT_MAX_OPS]
        first, last = dot_parts(ops[0]["dot"])[1], dot_parts(ops[-1]["dot"])[1]
        path = f"{self._dir()}/{segment_name(first, last)}"
        data = encode("segment", self.id, {"first": first, "last": last, "ops": ops})
        self.transport.ensure_dir(self._dir())
        self.transport.remove_partials(self._dir())     # our own earlier interrupted attempts
        if not self.transport.create(path, data, interrupt_after_bytes=interrupt_after_bytes):
            existing = self.transport.get(path)
            if existing is None or existing[0] != data:
                try:
                    decode(existing[0], "segment", self.id) if existing else None
                except SyncError:
                    # A damaged file at our name is our own interrupted attempt that the storage
                    # kept (no other device writes here): replace it.
                    self.transport.replace(path, data, existing[1])
                else:
                    if existing is not None:
                        # A complete, different segment under our id: a restored backup or a copied
                        # profile is writing as this device too. Stop before either loses data.
                        raise DuplicateDevice(f"another installation publishes as {self.id}")
                    self.transport.replace(path, data, None)
        self.outbox = self.outbox[len(ops):]
        self.save_profile()
        self.write_head()
        return True

    def write_head(self, snapshot=None):
        body = {"seq": self.seq - len(self.outbox), "ctx": self.state["ctx"], "hlc": self.hlc,
                "updated_ms": self.now(), "snapshot": snapshot}
        path = f"{self._dir()}/head.json"
        self.transport.ensure_dir(self._dir())
        try:
            self.head_etag = self.transport.replace(path, encode("head", self.id, body), self.head_etag)
        except SyncError:
            # Our cached ETag is stale (a restore, or a server that rewrote it): we are still the only
            # writer, so read the current one and write over it.
            current = self.transport.get(path)
            self.head_etag = self.transport.replace(path, encode("head", self.id, body), current[1] if current else None)
        self.save_profile()

    # --- reading the other devices

    def devices(self):
        return sorted(name for name in self.transport.list("devices") if name != self.id)

    def pull(self):
        """Applies everything new from the other devices in one transaction: the profile is
        written once at the end, so a crash in between leaves the previous library."""
        state, hlc = copy.deepcopy(self.state), list(self.hlc)
        joined = dict(self.joined)
        applied = 0
        plans = {}
        heads = {}
        for dev in self.devices():
            head = self._read_head(dev)
            if head is False:
                continue          # unchanged since everything it announced was applied
            heads[dev] = head
            files = self.transport.list(self._dir(dev))
            segs = sorted(p for p in (parse_segment_name(n) for n in files) if p)
            have = state["ctx"].get(dev, 0)
            todo = [s for s in segs if s[1] > have]
            plans[dev] = (files, todo)
            # Join every snapshot a device writes, not only after a gap: its compaction dropped
            # what its tombstones had seen, and the join drops the same here. A device that only
            # read the segments would keep those parts and could bring them back later.
            snaps = sorted(n for n in files if n.startswith("snap-") and n.endswith(".json"))
            if snaps and joined.get(dev) != snaps[-1]:
                snap = self._read_snapshot(dev, snaps[-1])
                if snap is not None:
                    state = join(state, snap)
                    joined[dev] = snaps[-1]
        for dev, (files, todo) in plans.items():
            for first, last in todo:
                have = state["ctx"].get(dev, 0)
                if last <= have:
                    continue
                if first > have + 1:
                    self.stats["skipped"].append(f"{dev}: gap before {first}")
                    break
                got = self.transport.get(f"{self._dir(dev)}/{segment_name(first, last)}")
                try:
                    if got is None:
                        raise SyncError("segment vanished")
                    body = decode(got[0], "segment", dev)
                    ops = body["ops"]
                    if (body["first"], body["last"]) != (first, last) or len(ops) != last - first + 1 or \
                            [dot_parts(o["dot"]) for o in ops] != [(dev, s) for s in range(first, last + 1)]:
                        raise SyncError("segment does not match its name")
                except SyncError as e:
                    # Not yet complete, damaged or newer: apply nothing from it or after it, retry later.
                    self.stats["skipped"].append(f"{dev}/{segment_name(first, last)}: {e}")
                    break
                for op in ops:
                    if dot_parts(op["dot"])[1] <= have:
                        continue
                    state = apply_op(state, op)
                    if (hlc[0], hlc[1]) < (op["hlc"][0], op["hlc"][1]):
                        hlc = [op["hlc"][0], op["hlc"][1]]
                    applied += 1
                if self.crash_after_segments is not None:
                    self.crash_after_segments -= 1
                    if self.crash_after_segments <= 0:
                        self.crash_after_segments = None
                        raise Interrupted(f"{self.id} stopped during pull")
        for dev, head in heads.items():
            # Skip a device's files on later pulls only once everything its head announces is here:
            # a synchronized folder can deliver the head before the segment it describes.
            if head is None or state["ctx"].get(dev, 0) < head["seq"]:
                self.head_cache.pop(dev, None)
        changed = applied or joined != self.joined
        self.state, self.hlc, self.joined = state, hlc, joined
        self.stats["applied_ops"] += applied
        self.save_profile()
        if changed:
            # Say what this device has applied, even if it never edits: compaction keeps segments
            # until every active device's head covers them.
            self.write_head()
        return applied

    def _read_head(self, dev):
        path = f"{self._dir(dev)}/head.json"
        cached = self.head_cache.get(dev)
        got = self.transport.get(path, if_none_match=cached)
        if got == "not-modified":
            return False
        if got is None:
            return None
        self.head_cache[dev] = got[1]
        try:
            return decode(got[0], "head", dev)
        except SyncError as e:
            self.stats["skipped"].append(f"{dev}/head.json: {e}")
            self.head_cache.pop(dev, None)
            return None

    def _read_snapshot(self, dev, name):
        got = self.transport.get(f"{self._dir(dev)}/{name}")
        try:
            if got is None:
                raise SyncError("snapshot vanished")
            return decode(got[0], "snapshot", dev)
        except SyncError as e:
            self.stats["skipped"].append(f"{dev}/{name}: {e}")
            return None

    # --- compaction

    def compact(self, stale_after_ms=RETENTION_MS):
        """Writes a snapshot, then removes own segments every active device has applied. A device
        silent for longer than stale_after_ms no longer holds them back: it rebases on return."""
        while self.outbox:
            self.publish()
        snap = compact(self.state, self.now())
        name = snapshot_name(self.seq)
        path = f"{self._dir()}/{name}"
        if not self.transport.create(path, encode("snapshot", self.id, snap)):
            existing = self.transport.get(path)
            self.transport.replace(path, encode("snapshot", self.id, snap), existing[1] if existing else None)
        self.state = snap
        self.save_profile()
        self.write_head(snapshot=name)
        lowest = self.seq
        for dev in self.devices():
            got = self.transport.get(f"{self._dir(dev)}/head.json")
            if got is None:
                continue
            try:
                head = decode(got[0], "head", dev)
            except SyncError:
                lowest = 0      # can't tell what it has applied: keep everything
                continue
            if self.now() - head["updated_ms"] > stale_after_ms:
                continue
            lowest = min(lowest, head["ctx"].get(self.id, 0))
        removed = 0
        for n in self.transport.list(self._dir()):
            seg = parse_segment_name(n)
            if (seg and seg[1] <= lowest) or (n.startswith("snap-") and n != name):
                self.transport.delete(f"{self._dir()}/{n}")
                removed += 1
        return removed

    def sync(self):
        self.publish()
        return self.pull()
