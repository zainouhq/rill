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

The library is a state-based CRDT with one record per saved link, the identity Rill already
deduplicates saves by (guid = url); each save carries its uid (Rill's saved_items.uid):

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


class Conflict(SyncError):
    """A conditional write found a different version than expected."""


class AuthError(SyncError):
    """The storage refused the credentials. Nothing was written; the edits wait in the outbox."""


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
    return {"made": None, "hdot": None, "note_quote": None, "notes": {}, "superseded": [], "removals": {}}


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
    out["hdot"] = a["hdot"] or b["hdot"]
    ctx = vmax(a_ctx, b_ctx)
    superseded = set(a["superseded"]) | set(b["superseded"])
    # A note version an edit replaced is gone for good; its entry is kept only until the context
    # covers its dot, after which any copy that turns up is dropped by the join itself.
    out["notes"] = {d: v for d, v in join_components(a["notes"], a_ctx, b["notes"], b_ctx).items()
                    if d not in superseded}
    out["removals"] = join_components(a["removals"], a_ctx, b["removals"], b_ctx)
    out["superseded"] = sorted(d for d in superseded if not covered(d, ctx))
    # Kept while a superseded entry is not yet covered: that version may still arrive.
    if not (out["made"] or out["notes"] or out["removals"] or out["superseded"]):
        return None
    return out


def join_item(a, a_ctx: dict, b, b_ctx: dict):
    a, b = a or empty_item(), b or empty_item()
    out = empty_item()
    out["url"] = a["url"] or b["url"]
    out["origin"] = sorted(set(a["origin"]) | set(b["origin"]) | set(a["saves"]) | set(b["saves"]))
    out["saves"] = join_components(a["saves"], a_ctx, b["saves"], b_ctx)
    ctx = vmax(a_ctx, b_ctx)
    replaced = set(a["replaced"]) | set(b["replaced"])

    def live(register, components):
        return {d: v for d, v in components.items() if f"{register}|{d}" not in replaced}
    for field in ("title", "read", "starred"):
        out[field] = live(field, join_components(a[field], a_ctx, b[field], b_ctx))
    for key in set(a["tags"]) | set(b["tags"]):
        value = live("tag:" + key, join_components(a["tags"].get(key, {}), a_ctx, b["tags"].get(key, {}), b_ctx))
        if value:
            out["tags"][key] = value
    # A replaced value is dropped at once. Its entry stays only until the context covers the value's
    # dot: from then on a late copy of it is dropped by the join, so the list does not grow.
    out["replaced"] = sorted(e for e in replaced if not covered(e.rsplit("|", 1)[1], ctx))
    out["deletes"] = join_components(a["deletes"], a_ctx, b["deletes"], b_ctx)
    for hid in set(a["highlights"]) | set(b["highlights"]):
        h = join_highlight(a["highlights"].get(hid), a_ctx, b["highlights"].get(hid), b_ctx)
        if h:
            out["highlights"][hid] = h
    if not (out["saves"] or out["title"] or out["read"] or out["starred"] or out["tags"] or out["deletes"]
            or out["highlights"] or out["replaced"]):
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
    # A record per link, the identity Rill already deduplicates saves by (guid = url). Each save
    # carries its uid: a link saved on two devices before they met has two, in one record.
    for link in [op["url"]]:
        item = empty_item()
        item["url"] = op["url"]
        item["origin"] = sorted(op.get("origin", []))
        item["replaced"] = sorted(op.get("replaces", []))
        if kind == "save":
            item["saves"] = {dot: [op["saved_at"], op["uid"]]}
            item["read"] = {dot: [False, hlc]}
            if op.get("title"):
                item["title"] = {dot: [op["title"], hlc]}
        elif kind == "set":
            item[op["field"]] = {dot: [op["value"], hlc]}
        elif kind == "tag":
            key = op.get("key") or tag_key(op["label"])     # the sender's key: Unicode tables differ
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
            h["hdot"] = op.get("hdot")          # the highlight's own dot: tells pending from collected
            h["notes"] = {dot: [op["text"], hlc]}
            h["superseded"] = sorted(op.get("bases", []))
            item["highlights"][op["hid"]] = h
        elif kind == "unhighlight":
            h = empty_highlight()
            h["removals"] = {dot: dict(op["seen"])}
            item["highlights"][op["hid"]] = h
        elif kind == "delete":
            item["deletes"] = {dot: {"hlc": hlc, "seen": dict(op["seen"])}}
        else:
            raise SyncError(f"unknown op {kind}")
        delta["items"][link] = item
    return delta


OP_FIELDS = {"save": ("uid", "saved_at"), "set": ("field", "value"), "tag": ("label", "on"),
             "highlight": ("hid", "quote", "prefix", "suffix", "start", "end", "text_hash"),
             "note": ("hid", "text"), "unhighlight": ("hid", "seen"), "delete": ("seen",)}


def _is_dot(d) -> bool:
    if not isinstance(d, str) or ":" not in d:
        return False
    seq = d.rsplit(":", 1)[1]
    return seq.isascii() and seq.isdecimal()


def _is_dots(v) -> bool:
    return isinstance(v, list) and all(_is_dot(d) for d in v)


def _is_ctx(v) -> bool:
    return isinstance(v, dict) and all(isinstance(k, str) and type(n) is int and n >= 0 for k, n in v.items())


def _is_hlc(v) -> bool:
    return isinstance(v, list) and len(v) == 3 and type(v[0]) is int and type(v[1]) is int and isinstance(v[2], str)


FIELD_TYPES = {
    "uid": str, "saved_at": int, "label": str, "key": str, "on": bool, "hid": str, "quote": str,
    "prefix": str, "suffix": str, "start": int, "end": int, "text_hash": str, "text": str,
    "title": (str, type(None)), "hdot": (str, type(None)),
}


def check_op(op, device: str, seq: int):
    """Refuses an op this version cannot apply exactly, before anything is applied: an unknown type,
    a missing field or a field of the wrong type. Any surprise while checking is a refusal too."""
    try:
        _check_op(op, device, seq)
    except SyncError:
        raise
    except Exception as e:      # noqa: BLE001 (malformed input must never escape as a crash)
        raise SyncError(f"op {seq} is malformed: {e!r}") from None


def _check_op(op, device: str, seq: int):
    if not isinstance(op, dict) or not isinstance(op.get("type"), str) or op["type"] not in OP_FIELDS:
        raise SyncError(f"op {seq} has an unknown type {op.get('type') if isinstance(op, dict) else op!r}")
    if op.get("dot") != f"{device}:{seq}" or not isinstance(op.get("url"), str) or not _is_hlc(op.get("hlc")):
        raise SyncError(f"op {seq} is malformed")
    if not op["url"].startswith(("https://", "http://")):
        raise SyncError(f"op {seq} has a link that is not http or https")
    missing = [f for f in OP_FIELDS[op["type"]] if f not in op]
    if missing or (op["type"] == "set" and op["field"] not in ("read", "starred", "title")):
        raise SyncError(f"op {seq} ({op['type']}) lacks {missing or 'a known field'}")
    wrong = [f for f, t in FIELD_TYPES.items() if f in op and not (isinstance(op[f], t) and
                                                                    not (t is int and isinstance(op[f], bool)))]
    wrong += [f for f in ("origin", "bases") if f in op and not _is_dots(op[f])]
    wrong += [f for f in ("replaces",) if f in op and not
              (isinstance(op[f], list) and all(isinstance(x, str) and "|" in x for x in op[f]))]
    wrong += [f for f in ("seen",) if f in op and not _is_ctx(op[f])]
    wrong += [f for f in ("hdot",) if op.get(f) is not None and not _is_dot(op[f])]
    if op["type"] == "set":
        want = str if op["field"] == "title" else bool
        if not isinstance(op["value"], want):
            wrong.append("value")
    if wrong:
        raise SyncError(f"op {seq} ({op['type']}) has fields of the wrong type: {sorted(set(wrong))}")


def check_state(state):
    """The shape of a snapshot's library, checked before it is joined."""
    try:
        _check_state(state)
    except SyncError:
        raise
    except Exception as e:      # noqa: BLE001
        raise SyncError(f"snapshot is malformed: {e!r}") from None


MADE_TYPES = {"dot": str, "quote": str, "prefix": str, "suffix": str, "start": int, "end": int, "text_hash": str}


def _check_state(state):
    def bad(what):
        raise SyncError(f"snapshot is malformed: {what}")
    if not isinstance(state, dict) or not isinstance(state.get("items"), dict) or \
            not isinstance(state.get("labels"), dict) or not _is_ctx(state.get("ctx")):
        bad("top level")
    for url, rec in state["items"].items():
        if not isinstance(rec, dict) or set(rec) != set(empty_item()) or rec["url"] != url:
            bad("record")
        if not _is_dots(rec["origin"]) or not isinstance(rec["replaced"], list) or \
                not all(isinstance(e, str) and "|" in e for e in rec["replaced"]):
            bad("record metadata")
        if not isinstance(rec["saves"], dict) or not all(
                isinstance(v, list) and len(v) == 2 and type(v[0]) is int and isinstance(v[1], str)
                for v in rec["saves"].values()):
            bad("saves")
        for register in [rec["title"], rec["read"], rec["starred"], *(rec["tags"].values() if isinstance(rec["tags"], dict) else [None])]:
            if not isinstance(register, dict) or not all(isinstance(v, list) and len(v) == 2 and _is_hlc(v[1])
                                                         for v in register.values()):
                bad("register")
        if not isinstance(rec["deletes"], dict) or not all(isinstance(v, dict) and _is_hlc(v.get("hlc")) and
                                                           _is_ctx(v.get("seen")) for v in rec["deletes"].values()):
            bad("deletes")
        if not isinstance(rec["highlights"], dict):
            bad("highlights")
        for h in rec["highlights"].values():
            if not isinstance(h, dict) or set(h) != set(empty_highlight()) or not _is_dots(h["superseded"]) or \
                    not isinstance(h["notes"], dict) or not all(isinstance(v, list) and len(v) == 2 and
                                                                isinstance(v[0], str) and _is_hlc(v[1])
                                                                for v in h["notes"].values()) or \
                    not isinstance(h["removals"], dict) or not all(_is_ctx(v) for v in h["removals"].values()) or \
                    not (h["hdot"] is None or _is_dot(h["hdot"])) or \
                    not (h["note_quote"] is None or isinstance(h["note_quote"], str)) or \
                    not (h["made"] is None or (isinstance(h["made"], dict) and set(h["made"]) == set(MADE_TYPES) and
                                               _is_dot(h["made"]["dot"]) and
                                               all(type(h["made"][k]) is t for k, t in MADE_TYPES.items()))):
                bad("highlight")
    for v in state["labels"].values():
        if not (isinstance(v, list) and len(v) == 3 and isinstance(v[0], str) and _is_hlc(v[1])):
            bad("label")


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


def without_removed(h: dict) -> dict:
    """The highlight without the parts a removal saw: what a recovered or recoverable list shows."""
    if not h["removals"]:
        return h
    seen = seen_by(h["removals"])
    out = dict(h)
    out["notes"] = {d: v for d, v in h["notes"].items() if not covered(d, seen)}
    out["made"] = h["made"] if h["made"] and not covered(h["made"]["dot"], seen) else None
    return out


def describe_highlight(hid: str, h: dict) -> dict:
    _, note, conflicts = note_view(h)
    quote = h["made"]["quote"] if h["made"] else h["note_quote"]
    return {"id": hid, "quote": quote, "note": note, "conflicts": sorted(conflicts)}


def groups(state: dict) -> dict:
    """The saved links, each as a one-record group (records are keyed by link)."""
    by_url = {}
    for uid, rec in state["items"].items():
        if rec["saves"]:
            by_url.setdefault(rec["url"], []).append(uid)
    return {url: sorted(uids) for url, uids in by_url.items()}


def merged(state: dict, uids) -> dict:
    """The union of a group's records."""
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
            unseen = {h: without_removed(v) for h, v in unseen_annotations(rec, seen_by(rec["deletes"])).items()}
            deleted.append({"url": url, "recoverable": [describe_highlight(h, v) for h, v in sorted(unseen.items())
                                                        if v["made"] or v["notes"]]})
            continue
        tags = sorted(state["labels"].get(k, [k])[0] for k, v in rec["tags"].items()
                      if register_value(v, rec["replaced"], "tag:" + k))
        highlights = [describe_highlight(hid, h) for hid, h in sorted(rec["highlights"].items(),
                                                                       key=lambda kv: (kv[1]["made"]["start"]
                                                                                       if kv[1]["made"] else 0, kv[0]))
                      if highlight_alive(h)]
        saved_uids = sorted({v[1] for v in rec["saves"].values()})
        # A note whose highlight's creation is gone (compaction dropped it with a delete the note
        # never saw, before a save the delete never saw kept the item) has nowhere to be shown on the
        # item: list it with the recovered notes. A note whose highlight has not arrived yet waits.
        orphans = [describe_highlight(hid, without_removed(h)) for hid, h in sorted(rec["highlights"].items())
                   if not h["made"] and without_removed(h)["notes"] and (not h["hdot"] or covered(h["hdot"], state["ctx"]))]
        orphans = [o for o in orphans if o["note"] is not None]
        if orphans:
            recovered.append({"url": url, "notes": orphans})
        items.append({"uid": saved_uids[0], "uids": saved_uids, "url": url,
                      "title": register_value(rec["title"], rec["replaced"], "title") or url,
                      "saved_at": min(v[0] for v in rec["saves"].values()),
                      "read": bool(register_value(rec["read"], rec["replaced"], "read")),
                      "starred": bool(register_value(rec["starred"], rec["replaced"], "starred")),
                      "tags": tags, "highlights": highlights})
    for uid, rec in sorted(state["items"].items()):
        if rec["saves"] or not rec["origin"] or not all(covered(d, state["ctx"]) for d in rec["origin"]):
            continue          # alive, or still waiting for its save to arrive
        notes = [describe_highlight(h, without_removed(v)) for h, v in sorted(rec["highlights"].items())
                 if without_removed(v)["notes"] or without_removed(v)["made"]]
        if notes:
            recovered.append({"url": rec["url"], "notes": notes})
    recovered.sort(key=lambda r: r["url"])
    return {"items": items, "deleted": deleted, "recovered": recovered}


def export_library(state: dict) -> dict:
    """The export path: everything a person made, readable without Rill, importable by a new device."""
    v = view(state)
    return {"format": EXPORT_FORMAT, "version": VERSION, "items": v["items"],
            "recovered_notes": v["recovered"] + [{"url": d["url"], "notes": d["recoverable"]}
                                                 for d in v["deleted"] if d["recoverable"]]}


def strip_seen(rec: dict, seen: dict, ctx: dict = None):
    """The record without its deletes and without every component `seen` covers."""
    def unseen(components):
        return {d: v for d, v in components.items() if not covered(d, seen)}
    out = empty_item()
    out["url"], out["origin"] = rec["url"], sorted(set(rec["origin"]) | set(rec["saves"]))
    out["saves"] = unseen(rec["saves"])
    for field in ("title", "read", "starred"):
        out[field] = unseen(rec[field])
    out["tags"] = {k: unseen(v) for k, v in rec["tags"].items() if unseen(v)}
    out["replaced"] = rec["replaced"]        # until covered: a replaced value may still arrive
    for hid, h in rec["highlights"].items():
        kept = empty_highlight()
        kept["made"] = h["made"] if h["made"] and not covered(h["made"]["dot"], seen) else None
        kept["note_quote"] = h["note_quote"] or (h["made"]["quote"] if h["made"] else None)
        kept["notes"] = unseen(h["notes"])
        # A removal the delete saw still goes, unless it covers a note or highlight that stays: then
        # it stays too, or the removed note would come back with the recovered notes.
        kept_dots = list(kept["notes"]) + ([kept["made"]["dot"]] if kept["made"] else [])
        # A removal also stays while this device lacks something it saw: that note may still arrive.
        kept["removals"] = {d: r for d, r in h["removals"].items()
                            if not covered(d, seen) or any(covered(x, r) for x in kept_dots)
                            or any(n > (ctx or {}).get(dev, 0) for dev, n in r.items())}
        kept["superseded"], kept["hdot"] = h["superseded"], h["hdot"] or (h["made"]["dot"] if h["made"] else None)
        if kept["made"] or kept["notes"] or kept["removals"] or kept["superseded"]:
            out["highlights"][hid] = kept
    if not (out["saves"] or out["title"] or out["read"] or out["starred"] or out["tags"] or out["highlights"]
            or out["replaced"]):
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
        if any(seq > state["ctx"].get(dev, 0) for dev, seq in seen.items()):
            # Something the delete saw has not reached this device yet. Dropped now, the tombstone
            # could not stop that write when it arrives: keep it until this device has it all.
            continue
        for uid in uids:
            kept = strip_seen(state["items"][uid], seen, state["ctx"])
            if kept:
                out["items"][uid] = kept
            else:
                del out["items"][uid]
    # A record whose saves were all collected shows only its notes (as recovered notes). Read,
    # starred, title, tag, delete and removal values left on it by devices that were away can never
    # show again, so they go too; the join drops the same parts on every other device.
    for uid, rec in list(out["items"].items()):
        if rec["saves"] or not rec["origin"] or not all(covered(d, state["ctx"]) for d in rec["origin"]):
            continue
        highlights = {}
        for h, v in rec["highlights"].items():
            # Keep a removal while it covers a note that stays, or while this device lacks something it
            # saw: a note it removed may still arrive, and must stay removed.
            kept_dots = list(v["notes"]) + ([v["made"]["dot"]] if v["made"] else [])
            removals = {d: r for d, r in v["removals"].items()
                        if any(covered(x, r) for x in kept_dots) or any(n > state["ctx"].get(dev, 0) for dev, n in r.items())}
            if v["made"] or v["notes"] or v["superseded"] or removals:
                highlights[h] = {**v, "removals": removals}
        if highlights or rec["replaced"]:
            out["items"][uid] = {**empty_item(), "url": rec["url"], "origin": rec["origin"], "highlights": highlights,
                                 "replaced": rec["replaced"]}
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


def snapshot_name(seq: int, data: bytes) -> str:
    """A rewritten snapshot never reuses a name: a reader that joined one name has joined exactly
    those bytes, so a later compaction at the same sequence still reaches every device."""
    return f"snap-{seq:012d}-{hashlib.sha256(data).hexdigest()[:16]}.json"


def check_envelope(doc, kind: str, device: str):
    if not isinstance(doc, dict) or doc.get("format") != FORMAT or doc.get("kind") != kind:
        raise SyncError(f"not a {kind}")
    if not isinstance(doc.get("version"), int):
        raise SyncError("no version")
    if doc["version"] > VERSION:
        raise NewerFormat(f"{kind} version {doc['version']} is newer than {VERSION}")
    if doc.get("device") != device:
        raise SyncError(f"{kind} belongs to {doc.get('device')}, found under {device}")
    if not isinstance(doc.get("body"), str) or \
            hashlib.sha256(doc["body"].encode()).hexdigest() != doc.get("sha256"):
        raise SyncError(f"{kind} checksum mismatch")


def encode(kind: str, device: str, body, version: int = VERSION) -> bytes:
    """The body travels as a JSON text inside the envelope and the checksum covers that text's
    UTF-8 bytes as written, so a reader never re-serializes to check it."""
    text = canonical(body).decode()
    return canonical({"format": FORMAT, "version": version, "kind": kind, "device": device,
                      "body": text, "sha256": hashlib.sha256(text.encode()).hexdigest()})


def decode(data: bytes, kind: str, device: str):
    try:
        doc = json.loads(data.decode())
        check_envelope(doc, kind, device)
        return json.loads(doc["body"])
    except (UnicodeDecodeError, json.JSONDecodeError) as e:
        raise SyncError(f"unreadable {kind}: {e}") from None


def decode_head(data: bytes, device: str) -> dict:
    head = decode(data, "head", device)
    if not (isinstance(head, dict) and type(head.get("seq")) is int and _is_ctx(head.get("ctx")) and
            type(head.get("updated_ms")) is int and isinstance(head.get("snapshot"), (str, type(None)))):
        raise SyncError("head is malformed")
    return head


# ---------------------------------------------------------------------------------------------
# A device: one Rill profile with its own library, clock and outbox


class Clock:
    """The wall clock a scenario controls. A device's skew is added to it."""

    def __init__(self, ms: int):
        self.ms = ms

    def advance(self, ms: int):
        self.ms += ms


def own_newer(e):
    """A newer Rill wrote under this device's own id: stop rather than treat its files as damage."""
    if isinstance(e, NewerFormat):
        raise DuplicateDevice(f"a newer Rill publishes as this device: {e}") from None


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
        self.crash_after_upload = False       # test hook: stop after the segment landed, before recording it
        os.makedirs(profile_dir, exist_ok=True)
        if not self.load():
            self.state, self.hlc, self.seq, self.outbox = empty_state(), [0, 0], 0, []
            self.head_etag, self.head_cache, self.joined, self.snapshot = None, {}, {}, None
            self.head_dirty = False
            self.pending_snapshot = None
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
        self.snapshot, self.head_dirty, self.pending_snapshot = p["snapshot"], p["head_dirty"], p["pending_snapshot"]
        self.rng.setstate(tuple(p["rng"][0:1]) + (tuple(p["rng"][1]),) + tuple(p["rng"][2:]))
        return True

    def save_profile(self):
        p = {"state": self.state, "hlc": self.hlc, "seq": self.seq, "outbox": self.outbox,
             "head_etag": self.head_etag, "head_cache": self.head_cache, "joined": self.joined,
             "snapshot": self.snapshot, "head_dirty": self.head_dirty, "pending_snapshot": self.pending_snapshot,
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
        if not self._group(url):
            raise KeyError(f"{self.id} has no saved item for {url}")
        return min(v[1] for v in self.state["items"][url]["saves"].values())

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
            key = fields["key"] = tag_key(fields["label"])
            fields["replaces"] = live_dots(rec["tags"].get(key, {}), rec["replaced"], "tag:" + key)
        return self._emit({"uid": uid, "url": url, "origin": sorted(rec["saves"]), **fields})

    def save(self, url: str, title: str = None):
        uids = self._group(url)      # a deleted item keeps its record: saving it again revives the same uid
        uid = self._uid(url) if uids else f"{self.rng.getrandbits(128):032x}"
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
        # Every version shown, the conflicting copies included: editing the note resolves them.
        bases = sorted(d for d in h["notes"] if d not in set(h["superseded"]))
        return self._edit(url, type="note", hid=hid, text=text, bases=bases,
                          hdot=h["made"]["dot"] if h["made"] else h["hdot"],
                          quote=h["made"]["quote"] if h["made"] else h["note_quote"])

    def unhighlight(self, hid):
        url, _ = self._find_highlight(hid)
        return self._edit(url, type="unhighlight", hid=hid, seen=dict(self.state["ctx"]))

    def delete(self, url):
        uids = self._group(url)
        rec = merged(self.state, uids)
        return self._emit({"type": "delete", "uid": self._uid(url), "url": url, "origin": sorted(rec["saves"]),
                           "seen": dict(self.state["ctx"])})

    # --- publishing

    def _dir(self, device=None):
        return f"devices/{device or self.id}"

    def published(self) -> int:
        return self.seq - len(self.outbox)

    def _settle_pending_snapshot(self):
        """A compaction stopped between uploading its snapshot and recording it. If the snapshot is
        on the storage, other devices may already have joined it: adopt it (join it into this
        library, which drops the same parts, and announce it). If it never landed, forget it. A
        request that fails leaves it pending for the next try."""
        name = self.pending_snapshot
        got = self.transport.get(f"{self._dir()}/{name}")      # a transport error propagates
        if got is not None:
            try:
                snap = decode(got[0], "snapshot", self.id)
                check_state(snap["state"])
            except NewerFormat as e:
                own_newer(e)
            except (SyncError, KeyError, TypeError):
                self.transport.delete(f"{self._dir()}/{name}")      # our own damaged upload
            else:
                self.state = join(self.state, snap["state"])
                self.observe(snap["hlc"])
                self.snapshot, self.head_dirty = name, True
        self.pending_snapshot = None
        self.save_profile()

    def _reconcile_outbox(self, names=None, strict=False):
        """Counts as published the outbox ops whose segment already landed (a reply lost after the
        write): otherwise a device that read that segment would look like a second installation."""
        try:
            names = self.transport.list(self._dir()) if names is None else names
            while self.outbox:
                first = self.published() + 1
                mine = sorted((p for p in (parse_segment_name(n) for n in names) if p and p[0] == first),
                              key=lambda p: -p[1])
                if not mine:
                    return
                got = self.transport.get(f"{self._dir()}/{segment_name(*mine[0])}")
                try:
                    ops = decode(got[0], "segment", self.id)["ops"] if got else None
                except NewerFormat as e:
                    own_newer(e)
                if not ops or ops != self.outbox[:len(ops)]:
                    return
                self.outbox = self.outbox[len(ops):]
                self.head_dirty = True
                self.save_profile()
        except (AuthError, DuplicateDevice):
            raise
        except SyncError:
            if strict:
                raise
            return              # unreadable now: the next publish settles it

    def _check_own_dir(self, first: int, names):
        """Stops if another installation publishes as this device: a copied profile or a restored
        backup reuses this id, so its dots would collide with ours and edits would be lost."""
        got = self.transport.get(f"{self._dir()}/head.json", if_none_match=self.head_etag)
        if got not in (None, "not-modified") and got[1] != self.head_etag:
            try:
                head = decode_head(got[0], self.id)
            except SyncError as e:
                own_newer(e)
                head = None
            if head and head["seq"] > self.published():
                raise DuplicateDevice(f"another installation publishes as {self.id} (its head is at {head['seq']})")
        for name in names:
            seg = parse_segment_name(name)
            if not seg or seg[1] < first or name == segment_name(first, first + len(self.outbox[:SEGMENT_MAX_OPS]) - 1):
                continue
            got = self.transport.get(f"{self._dir()}/{name}")
            try:
                ops = decode(got[0], "segment", self.id)["ops"] if got else None
            except SyncError as e:
                own_newer(e)
                # Our own earlier attempt, damaged on the storage, under another range than this
                # retry writes: readers would stop at it for good, so it goes.
                self.transport.delete(f"{self._dir()}/{name}")
                continue
            mine = {o["dot"]: o for o in self.outbox}
            if ops is not None and any(mine.get(o["dot"]) != o for o in ops):
                raise DuplicateDevice(f"another installation publishes as {self.id} ({name})")

    def publish(self, interrupt_after_bytes=None):
        """Writes the outbox as one new segment, then the head. A retry after any failure writes the
        same segment again: the name and bytes depend only on the ops, so it lands once."""
        if self.pending_snapshot:
            self._settle_pending_snapshot()
        if self.head_dirty:
            self.write_head()      # an earlier publish landed its segment but not the head announcing it
        if not self.outbox:
            return False
        self.transport.ensure_dir(self._dir())
        self.transport.remove_partials(self._dir())     # our own earlier interrupted attempts
        names = self.transport.list(self._dir())
        self._reconcile_outbox(names)
        if not self.outbox:
            self.write_head()
            return True
        ops = self.outbox[:SEGMENT_MAX_OPS]
        first, last = dot_parts(ops[0]["dot"])[1], dot_parts(ops[-1]["dot"])[1]
        path = f"{self._dir()}/{segment_name(first, last)}"
        data = encode("segment", self.id, {"first": first, "last": last, "ops": ops})
        self._check_own_dir(first, names)
        if not self.transport.create(path, data, interrupt_after_bytes=interrupt_after_bytes):
            existing = self.transport.get(path)
            if existing is None or existing[0] != data:
                try:
                    decode(existing[0], "segment", self.id) if existing else None
                except SyncError as e:
                    own_newer(e)
                    # A damaged file at our name is our own interrupted attempt that the storage
                    # kept (no other device writes here): replace it.
                    self.transport.replace(path, data, existing[1])
                else:
                    if existing is not None:
                        # A complete, different segment under our id: a restored backup or a copied
                        # profile is writing as this device too. Stop before either loses data.
                        raise DuplicateDevice(f"another installation publishes as {self.id}")
                    self.transport.replace(path, data, None)
        if self.crash_after_upload:
            self.crash_after_upload = False
            raise Interrupted(f"{self.id} stopped after uploading {path}")
        self.outbox = self.outbox[len(ops):]
        self.head_dirty = True          # saved with the outbox: a failed head write is retried
        self.save_profile()
        self.write_head()
        return True

    def write_head(self):
        body = {"seq": self.published(), "ctx": self.state["ctx"], "hlc": self.hlc,
                "updated_ms": self.now(), "snapshot": self.snapshot}
        path = f"{self._dir()}/head.json"
        self.transport.ensure_dir(self._dir())
        try:
            self.head_etag = self.transport.replace(path, encode("head", self.id, body), self.head_etag)
        except Conflict:
            # Our cached ETag is stale (a lost reply, or a server that rewrote the file). Write over
            # it only if the head there is not ahead of us: then another installation uses our id.
            current = self.transport.get(path)
            if current is not None:
                try:
                    theirs = decode_head(current[0], self.id)
                except SyncError as e:
                    own_newer(e)
                    theirs = None
                if theirs and theirs["seq"] > body["seq"]:
                    raise DuplicateDevice(f"another installation publishes as {self.id}") from None
            self.head_etag = self.transport.replace(path, encode("head", self.id, body), current[1] if current else None)
        self.head_dirty = False
        self.save_profile()

    # --- reading the other devices

    def devices(self):
        return sorted(name for name in self.transport.list("devices") if name != self.id)

    def pull(self):
        """Applies everything new from the other devices in one transaction: the state, the clock,
        the joined snapshots and the cached heads are written together at the end, so a crash or a
        transport error in between leaves the previous library and a retry fetches the same files."""
        if self.pending_snapshot:
            self._settle_pending_snapshot()
        if self.outbox:
            self._reconcile_outbox()
        state, hlc = copy.deepcopy(self.state), list(self.hlc)
        joined = dict(self.joined)
        applied = 0
        plans = {}
        heads = {}
        published = self.published()

        def observe(h):
            nonlocal hlc
            if (hlc[0], hlc[1]) < (h[0], h[1]):
                hlc = [h[0], h[1]]

        for dev in self.devices():
            try:
                status, head, etag = self._read_head(dev)
                if status == "unchanged":
                    continue          # unchanged since everything it announced was applied
                files = self.transport.list(self._dir(dev))
            except (AuthError, DuplicateDevice):
                raise
            except SyncError as e:
                self.stats["skipped"].append(f"{dev}: {e}")     # this device's files wait for the next pull
                continue
            if head and head["ctx"].get(self.id, 0) > published:
                # Before calling it a second installation, make sure our own landed segments are
                # counted (a lost reply). If our directory cannot be read now, wait for the next pull.
                try:
                    self._reconcile_outbox(strict=True)
                except (AuthError, DuplicateDevice):
                    raise
                except SyncError as e:
                    self.stats["skipped"].append(f"{dev}: own directory unreadable: {e}")
                    continue
                published = self.published()
                if head["ctx"].get(self.id, 0) > published:
                    raise DuplicateDevice(f"{dev} has seen {self.id}:{head['ctx'][self.id]}, beyond what this "
                                          f"installation published ({published})")
            heads[dev] = (head, etag)
            segs = sorted(p for p in (parse_segment_name(n) for n in files) if p)
            have = state["ctx"].get(dev, 0)
            plans[dev] = [s for s in segs if s[1] > have]
            # Join every snapshot a device writes, not only after a gap: its compaction dropped
            # what its tombstones had seen, and the join drops the same here. A device that only
            # read the segments would keep those parts and could bring them back later.
            snaps = sorted(n for n in files if n.startswith("snap-") and n.endswith(".json"))
            # The head names the snapshot to join. Only without a readable head does a reader take the
            # newest file: an upload that landed after its writer gave up on it is not announced.
            if head:
                name = head["snapshot"] if head.get("snapshot") in files else None
            else:
                name = snaps[-1] if snaps else None
            if name and joined.get(dev) != name:
                snap = self._read_snapshot(dev, name)
                if snap is not None:
                    if snap["state"]["ctx"].get(self.id, 0) > self.published():
                        try:
                            self._reconcile_outbox(strict=True)
                        except (AuthError, DuplicateDevice):
                            raise
                        except SyncError as e:
                            self.stats["skipped"].append(f"{dev}: own directory unreadable: {e}")
                            continue
                        if snap["state"]["ctx"].get(self.id, 0) > self.published():
                            raise DuplicateDevice(f"{dev}'s snapshot has seen dots of {self.id} this "
                                                  "installation never published")
                    try:
                        state = join(state, snap["state"])
                    except (TypeError, ValueError, KeyError, AttributeError) as e:
                        self.stats["skipped"].append(f"{dev}/{name}: cannot be applied: {e!r}")
                        continue
                    observe(snap["hlc"])
                    joined[dev] = name
        for dev, todo in plans.items():
            for first, last in todo:
                have = state["ctx"].get(dev, 0)
                if last <= have:
                    continue
                if first > have + 1:
                    self.stats["skipped"].append(f"{dev}: gap before {first}")
                    break
                try:
                    got = self.transport.get(f"{self._dir(dev)}/{segment_name(first, last)}")
                    if got is None:
                        raise SyncError("segment vanished")
                    body = decode(got[0], "segment", dev)
                    ops = body.get("ops") if isinstance(body, dict) else None
                    if not isinstance(ops, list) or (body.get("first"), body.get("last")) != (first, last) or \
                            len(ops) != last - first + 1:
                        raise SyncError("segment does not match its name")
                    for i, op in enumerate(ops):
                        check_op(op, dev, first + i)
                except (DuplicateDevice, AuthError):
                    raise
                except SyncError as e:
                    # Unreachable, incomplete, damaged or newer: apply nothing from it or after it.
                    self.stats["skipped"].append(f"{dev}/{segment_name(first, last)}: {e}")
                    break
                # Applied on a copy: an op that still fails leaves the segment out entirely.
                seg_state, seg_applied = state, 0
                try:
                    for op in ops:
                        if dot_parts(op["dot"])[1] <= have:
                            continue
                        seg_state = apply_op(seg_state, op)
                        seg_applied += 1
                except (TypeError, ValueError, KeyError, AttributeError, SyncError) as e:
                    self.stats["skipped"].append(f"{dev}/{segment_name(first, last)}: cannot be applied: {e!r}")
                    break
                state, applied = seg_state, applied + seg_applied
                for op in ops:
                    observe(op["hlc"])
                if self.crash_after_segments is not None:
                    self.crash_after_segments -= 1
                    if self.crash_after_segments <= 0:
                        self.crash_after_segments = None
                        raise Interrupted(f"{self.id} stopped during pull")
        cache = dict(self.head_cache)
        for dev, (head, etag) in heads.items():
            # Skip a device's files on later pulls only once everything its head announces is here,
            # its snapshot included: a synchronized folder can deliver the head before its files.
            done = head is not None and state["ctx"].get(dev, 0) >= head["seq"] and \
                (not head.get("snapshot") or joined.get(dev) == head["snapshot"])
            if done:
                cache[dev] = etag
            else:
                cache.pop(dev, None)
        changed = applied or joined != self.joined or self.head_dirty
        self.state, self.hlc, self.joined, self.head_cache = state, hlc, joined, cache
        self.stats["applied_ops"] += applied
        # Say what this device has applied, even if it never edits: compaction keeps segments until
        # every active device's head covers them. Saved with the library and remembered until written.
        self.head_dirty = bool(changed)
        self.save_profile()
        if changed:
            self.write_head()
        return applied

    def _read_head(self, dev):
        """("unchanged", None, etag), or ("read", head or None, etag). Caches nothing."""
        cached = self.head_cache.get(dev)
        got = self.transport.get(f"{self._dir(dev)}/head.json", if_none_match=cached)
        if got == "not-modified":
            return "unchanged", None, cached
        if got is None:
            return "read", None, None
        try:
            return "read", decode_head(got[0], dev), got[1]
        except SyncError as e:
            self.stats["skipped"].append(f"{dev}/head.json: {e}")
            return "read", None, None

    def _read_snapshot(self, dev, name):
        try:
            got = self.transport.get(f"{self._dir(dev)}/{name}")
            if got is None:
                raise SyncError("snapshot vanished")
            snap = decode(got[0], "snapshot", dev)
            clock = snap.get("hlc") if isinstance(snap, dict) else None
            if not (isinstance(clock, list) and len(clock) == 2 and all(type(x) is int for x in clock)):
                raise SyncError("snapshot is malformed: clock")
            check_state(snap.get("state"))
            return snap
        except AuthError:
            raise
        except SyncError as e:
            self.stats["skipped"].append(f"{dev}/{name}: {e}")
            return None

    # --- compaction

    def compact(self, stale_after_ms=RETENTION_MS):
        """Writes a snapshot, then removes own segments every active device has applied. A device
        silent for longer than stale_after_ms no longer holds them back: it rebases on return."""
        if self.pending_snapshot:
            self._settle_pending_snapshot()
        while self.outbox:
            self.publish()
        snap = compact(self.state, self.now())
        data = encode("snapshot", self.id, {"state": snap, "hlc": self.hlc})
        name = snapshot_name(self.seq, data)
        self.pending_snapshot = name          # saved first: an upload whose recording is lost is adopted later
        self.save_profile()
        path = f"{self._dir()}/{name}"
        if not self.transport.create(path, data):
            existing = self.transport.get(path)
            if existing is None or existing[0] != data:
                # The name is a hash of these bytes, so different bytes there are our own damaged upload.
                self.transport.replace(path, data, existing[1] if existing else None)
        self.state, self.snapshot, self.pending_snapshot = snap, name, None
        self.head_dirty = True          # saved with the new library: a failed head write is retried
        self.save_profile()
        self.write_head()
        lowest = self.seq
        for dev in self.devices():
            got = self.transport.get(f"{self._dir(dev)}/head.json")
            if got is None:
                continue
            try:
                head = decode_head(got[0], dev)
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
        while self.outbox:
            self.publish()
        return self.pull()
