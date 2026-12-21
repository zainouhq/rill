#!/usr/bin/env python3
"""Runs the RILL-56 two-device scenarios over both transports and checks the outcome.

    python3 run_scenarios.py [--transport folder|webdav|both] [--update-expected] [--measure]

Each scenario runs twice, once over a synchronized folder (two local folders and a simulated
synchronization tool) and once over a WebDAV server on 127.0.0.1. Both runs must end with the same
library on both devices, equal to expected/<scenario>.json. Everything lives in a temporary
directory; nothing touches a network beyond loopback or any real Rill profile.
"""

from __future__ import annotations

import argparse
import copy
import gzip
import json
import os
import shutil
import sys
import tempfile
import threading
import time
import traceback

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import rlsync  # noqa: E402
from davserver import DavServer  # noqa: E402
from foldersync import FolderSync  # noqa: E402
from rlsync import DAY_MS, Clock, Device, Interrupted, export_library  # noqa: E402
from transports import AuthError, Conflict, FolderTransport, WebDavTransport  # noqa: E402

EXPECTED = os.path.join(HERE, "expected")
START_MS = 1_797_724_800_000      # 2026-12-20T00:00:00Z
HOUR_MS = 60 * 60 * 1000

with open(os.path.join(HERE, "library.json")) as f:
    LIBRARY = json.load(f)
URLS = [item["url"] for item in LIBRARY["items"]]


class Failure(AssertionError):
    pass


def check(cond, message):
    if not cond:
        raise Failure(message)


class World:
    """Two (or more) device profiles and the storage between them."""

    def __init__(self, kind: str, tmp: str):
        self.kind, self.tmp = kind, tmp
        self.clock = Clock(START_MS)
        self.devices = {}
        self.notes = []
        if kind == "webdav":
            self.server = DavServer(os.path.join(tmp, "webdav-root")).__enter__()
        else:
            self.server = None
            self.syncers = []

    def close(self):
        if self.server:
            self.server.__exit__(None, None, None)

    def transport(self, name):
        if self.kind == "webdav":
            return WebDavTransport(self.server.url, "rill-test", "test-only")
        root = os.path.join(self.tmp, f"synced-folder-{name}")
        os.makedirs(root, exist_ok=True)
        return FolderTransport(root)

    def device(self, name, skew_ms=0, seed=None):
        d = Device(f"dev-{name}", os.path.join(self.tmp, f"profile-{name}"), self.clock, self.transport(name),
                   skew_ms=skew_ms, seed=seed if seed is not None else ord(name))
        self.devices[name] = d
        if self.kind == "folder" and len(self.devices) >= 2:
            hub = self.devices[next(iter(self.devices))].transport.root
            self.syncers.append(FolderSync(hub, d.transport.root))     # the first device's folder is the hub
        return d

    def reload(self, name):
        old = self.devices[name]
        d = Device(old.id, old.profile, self.clock, old.transport, skew_ms=old.skew_ms)
        self.devices[name] = d
        return d

    def carry(self, truncate=None, hold=()):
        """The synchronization tool's turn: copy between the folders (twice through a hub)."""
        if self.kind != "folder":
            return
        for _ in range(1 if truncate else 2):      # a truncated copy stays truncated until the next turn
            for s in self.syncers:
                s.run(truncate=truncate, hold=hold)

    def round(self, *names):
        for n in names:
            self.devices[n].publish()
        self.carry()
        for n in names:
            self.devices[n].pull()
        self.carry()

    def converge(self, *names):
        for order in (names, tuple(reversed(names)), names):
            self.round(*order)
        views = [self.devices[n].view() for n in names]
        for n, v in zip(names[1:], views[1:]):
            check(v == views[0], f"{names[0]} and {n} differ:\n{diff(views[0], v)}")
        return views[0]

    def storage_bytes(self):
        root = os.path.join(self.tmp, "webdav-root") if self.kind == "webdav" else \
            self.devices[next(iter(self.devices))].transport.root
        out = b""
        for base, _, files in os.walk(root):
            for name in files:
                with open(os.path.join(base, name), "rb") as f:
                    out += f.read()
        return out


def diff(a, b):
    import difflib
    sa = json.dumps(a, indent=1, sort_keys=True).splitlines()
    sb = json.dumps(b, indent=1, sort_keys=True).splitlines()
    return "\n".join(difflib.unified_diff(sa, sb, lineterm="", n=2))


def seed(w: World):
    a = w.device("a")
    b = w.device("b", skew_ms=-2 * HOUR_MS)      # b's clock runs two hours behind throughout
    hids = {}
    for i, item in enumerate(LIBRARY["items"]):
        a.save(item["url"], item["title"])
        for t in item["tags"]:
            a.tag(item["url"], t)
        if item.get("starred"):
            a.set_starred(item["url"])
        for h in item["highlights"]:
            hid = a.highlight(item["url"], h["quote"], h["prefix"], h["suffix"], h["start"])
            hids[(i, h["quote"])] = hid
            if h["note"]:
                a.note(hid, h["note"])
        w.clock.advance(60_000)
    view = w.converge("a", "b")
    check(len(view["items"]) == 4, "both devices hold the four saved items")
    stored = w.storage_bytes()
    for item in LIBRARY["items"]:
        marker = item["body"].split()[0].encode()
        check(marker not in stored, f"article body {marker.decode()} reached the sync storage")
    return a, b, hids


def item(view, url):
    for it in view["items"]:
        if it["url"] == url:
            return it
    return None


def hid_of(view, url, quote):
    for h in item(view, url)["highlights"]:
        if h["quote"] == quote:
            return h["id"]
    raise KeyError(quote)


# ---------------------------------------------------------------------------------------------
# Scenarios. Each returns the converged view and appends human-readable evidence to w.notes.


def scenario_offline_edits(w: World):
    a, b, _ = seed(w)
    # Clock skew: b's wall clock is two hours behind, but having seen a's star it orders its unstar after.
    a.set_starred(URLS[3], False)
    w.clock.advance(60_000)
    a.set_starred(URLS[1], True)
    w.converge("a", "b")
    w.clock.advance(60_000)
    b.set_starred(URLS[1], False)
    w.notes.append(f"b unstarred at wall {b.now()} < a's star at {a.hlc[0]}; HLC {b.hlc} orders it later")
    w.converge("a", "b")
    check(not item(a.view(), URLS[1])["starred"], "a later edit from a device whose clock runs behind still wins")

    h1 = hid_of(a.view(), URLS[0], "small text records travel well")
    # Both devices offline, editing independently.
    w.clock.advance(HOUR_MS)
    a.set_starred(URLS[0])
    a.tag(URLS[1], "Rust")
    a.note(h1, "Small records, small conflicts.")
    a.set_read(URLS[2])
    w.clock.advance(5 * 60_000)
    b.set_read(URLS[0])
    b.tag(URLS[1], "later", on=False)
    b.note(h1, "Records should stay human readable.")
    b.tag(URLS[2], "Long read")
    view = w.converge("a", "b")
    first = item(view, URLS[0])
    check(first["starred"] and first["read"], "independent field edits on one item both survive")
    check(item(view, URLS[1])["tags"] == ["Design", "Rust"], "a tag added on one device and removed on the other both apply")
    note = next(h for h in first["highlights"] if h["id"] == h1)
    texts = {note["note"], *note["conflicts"]}
    check(texts == {"Small records, small conflicts.", "Records should stay human readable."},
          f"both concurrent note texts are kept: {note}")
    w.notes.append(f"concurrent note edit: shown {note['note']!r}, kept {note['conflicts']!r}")
    # Editing the note again resolves the conflict on both devices and leaves one version.
    a.note(h1, "Small records, readable records.")
    view = w.converge("a", "b")
    note = next(h for h in item(view, URLS[0])["highlights"] if h["id"] == h1)
    check(note["note"] == "Small records, readable records." and note["conflicts"] == [],
          f"an edit made after seeing both versions replaces both: {note}")
    for d in (a, b):
        h = d.state["items"][URLS[0]]["highlights"][h1]
        check(len(h["notes"]) == 1 and h["superseded"] == [], f"{d.id} keeps one version and no entries: {h}")
    # Every op delivered again (a duplicate delivery, in either device's order) changes nothing.
    ops = []
    for d in (a, b):
        for name in sorted(d.transport.list(f"devices/{d.id}")):
            if rlsync.parse_segment_name(name):
                ops += rlsync.decode(d.transport.get(f"devices/{d.id}/{name}")[0], "segment", d.id)["ops"]
    for order in (ops, list(reversed(ops))):
        state = copy.deepcopy(a.state)
        for op in order:
            state = rlsync.apply_op(state, op)
        check(state == a.state, "re-applying every op is a no-op")
    return view


def scenario_interrupted_writes(w: World):
    a, b, _ = seed(w)
    baseline = b.view()

    # 1. The publishing device stops mid-write.
    a.tag(URLS[0], "draft")
    try:
        a.publish(interrupt_after_bytes=120)
        raise Failure("the interrupted publish should have stopped")
    except Interrupted as e:
        w.notes.append(f"interrupted publish: {e}")
    w.carry()
    b.pull()
    check(b.view() == baseline, "a half-written segment changes nothing on the other device")
    a.publish()
    w.carry()
    b.pull()
    check("draft" in item(b.view(), URLS[0])["tags"], "the retried segment arrives")

    # 2. The storage exposes a segment before it is complete.
    a.tag(URLS[1], "partial")
    if w.kind == "folder":
        a.publish()
        seg = sorted(n for n in a.transport.list(f"devices/{a.id}") if n.startswith("seg-"))[-1]
        w.carry(truncate={f"devices/{a.id}/{seg}": 90})
        b.pull()
        check("partial" not in item(b.view(), URLS[1])["tags"], "a truncated copy is skipped")
        check(any("unreadable" in s or "checksum" in s for s in b.stats["skipped"]), "the skip is recorded")
        w.carry()
        b.pull()
        # The tool delivers a's next head before the segment it announces.
        a.tag(URLS[1], "late segment")
        a.publish()
        seg = sorted(n for n in a.transport.list(f"devices/{a.id}") if n.startswith("seg-"))[-1]
        w.carry(hold={f"devices/{a.id}/{seg}"})
        b.pull()
        check("late segment" not in item(b.view(), URLS[1])["tags"], "a head without its segment applies nothing")
        w.carry()
        b.pull()
        check("late segment" in item(b.view(), URLS[1])["tags"], "the segment that arrives after its head is applied")
    else:
        w.server.atomic_put = False
        try:
            a.publish(interrupt_after_bytes=90)
            raise Failure("the interrupted publish should have stopped")
        except Interrupted as e:
            w.notes.append(f"non-atomic server kept a truncated upload: {e}")
        seg = f"devices/{a.id}/" + rlsync.segment_name(rlsync.dot_parts(a.outbox[0]["dot"])[1],
                                                         rlsync.dot_parts(a.outbox[-1]["dot"])[1])
        w.server.wait_for_file(f"dav/{seg}", 90)
        w.server.atomic_put = True
        # a's head still announces the old segments, so b would not even look; a reader without a
        # cached head (a device joining now) lists the directory and finds the truncated file.
        b.head_cache.clear()
        b.pull()
        check("partial" not in item(b.view(), URLS[1])["tags"], "a truncated upload at the final name is skipped")
        check(any("unreadable" in s or "checksum" in s for s in b.stats["skipped"]), "the skip is recorded")
        a.publish()       # create finds our own damaged file and replaces it with If-Match
        b.pull()
        # One server orders the writes: a head can't arrive before the segment written ahead of it.
        a.tag(URLS[1], "late segment")
        a.publish()
        b.pull()
    check("partial" in item(b.view(), URLS[1])["tags"], "the completed segment is applied once")
    w.notes.append(f"skipped and retried: {b.stats['skipped']}")

    # 3. The device stops after the segment landed but before it recorded that: the retry is a no-op.
    a.tag(URLS[2], "once")
    a.crash_after_upload = True
    try:
        a.publish()
        raise Failure("the publish should have stopped after the upload")
    except Interrupted:
        pass
    a = w.reload("a")
    check(len(a.outbox) == 1, "the restarted device still holds the op it already sent")
    a.publish()
    w.carry()
    segs = [n for n in a.transport.list(f"devices/{a.id}") if n.startswith("seg-")]
    check(len(segs) == len(set(segs)), "no duplicate segment")
    applied = b.stats["applied_ops"]
    b.pull()
    check(b.stats["applied_ops"] - applied == 1, "the op is applied exactly once")

    # 4. The receiving device stops halfway through applying two segments: nothing is half applied.
    a.set_read(URLS[0])
    a.publish()
    a.set_read(URLS[1])
    a.publish()
    w.carry()
    before = b.view()
    b.crash_after_segments = 1
    try:
        b.pull()
        raise Failure("the pull should have stopped")
    except Interrupted:
        pass
    b = w.reload("b")
    check(b.view() == before, "a crash during apply leaves the previous library")
    b.pull()
    check(item(b.view(), URLS[0])["read"] and item(b.view(), URLS[1])["read"], "the retried pull applies both")

    # 5. A newer Rill's data is refused without touching the library.
    newer = rlsync.encode("segment", "dev-z", {}, version=rlsync.VERSION + 1)
    a.transport.ensure_dir("devices/dev-z")
    a.transport.create("devices/dev-z/" + rlsync.segment_name(1, 1), newer)
    w.carry()
    before = b.view()
    b.pull()
    check(b.view() == before, "a newer format leaves the library intact")
    check(any("newer" in s for s in b.stats["skipped"]), "and says why")
    a.transport.delete("devices/dev-z/" + rlsync.segment_name(1, 1))

    # 6. A segment damaged into other valid JSON fails its checksum.
    good = rlsync.encode("segment", "dev-y", {"first": 1, "last": 1, "ops": [
        {"type": "set", "uid": "0" * 32, "url": URLS[0], "origin": [], "field": "starred", "value": True,
         "dot": "dev-y:1", "hlc": [START_MS, 0, "dev-y"]}]})
    a.transport.ensure_dir("devices/dev-y")
    a.transport.create("devices/dev-y/" + rlsync.segment_name(1, 1), good.replace(b'\\"value\\":true', b'\\"value\\":false'))
    w.carry()
    before = b.view()
    b.pull()
    check(b.view() == before and "dev-y" not in b.state["ctx"], "a damaged segment is not applied")
    check(any("checksum" in s for s in b.stats["skipped"]), "and the checksum says why")
    a.transport.delete("devices/dev-y/" + rlsync.segment_name(1, 1))
    w.carry()

    # 8. A segment request fails (a timeout) during a pull: the rest applies, nothing is marked
    #    seen, and the next pull fetches the segment.
    a.tag(URLS[2], "after a timeout")
    a.publish()
    w.carry()
    real_get = b.transport.get

    def flaky_get(path, if_none_match=None):
        if "/seg-" in path:
            b.transport.get = real_get
            raise rlsync.SyncError(f"GET {path}: timed out")
        return real_get(path, if_none_match)
    b.transport.get = flaky_get
    b.pull()
    check("after a timeout" not in item(b.view(), URLS[2])["tags"], "nothing from the failed request")
    b = w.reload("b")
    b.pull()
    check("after a timeout" in item(b.view(), URLS[2])["tags"], "the next pull, after a restart, fetches it")

    # 9. The segment lands but the head that announces it fails to write: the next sync writes it.
    a.tag(URLS[3], "unannounced")
    real_replace = a.transport.replace

    def failing_replace(path, data, etag):
        if path.endswith("head.json"):
            a.transport.replace = real_replace
            raise rlsync.SyncError(f"PUT {path}: 503")
        return real_replace(path, data, etag)
    a.transport.replace = failing_replace
    try:
        a.publish()
        raise Failure("the head write should have failed")
    except rlsync.SyncError:
        pass
    a = w.reload("a")
    check(not a.outbox and a.head_dirty, "the segment is sent; the unwritten head is remembered")
    a.sync()
    w.carry()
    b.pull()
    check("unannounced" in item(b.view(), URLS[3])["tags"], "the next sync announces the segment")

    # 10. A well-formed segment with an op this version cannot apply stops only that device.
    bad = rlsync.encode("segment", "dev-x", {"first": 1, "last": 1, "ops": [
        {"type": "archive", "uid": "0" * 32, "url": URLS[0], "dot": "dev-x:1", "hlc": [START_MS, 0, "dev-x"]}]})
    a.transport.ensure_dir("devices/dev-x")
    a.transport.create("devices/dev-x/" + rlsync.segment_name(1, 1), bad)
    a.tag(URLS[1], "still flowing")
    a.publish()
    w.carry()
    b.pull()
    check("still flowing" in item(b.view(), URLS[1])["tags"], "other devices' changes still apply")
    check(any("unknown type" in s for s in b.stats["skipped"]), "the refused op is reported")
    a.transport.delete("devices/dev-x/" + rlsync.segment_name(1, 1))
    w.carry()

    # 11. A known op with a field of the wrong type is refused the same way, and nothing of it is
    #     kept that could break the library later.
    for i, bad_op in enumerate([{"seen": "abc"}, {"seen": {a.id: "5"}}, {"hlc": ["1", 0, "dev-x"]}, {"replaces": 5},
                                {"type": ["x"]}, {"origin": ["dev-x:\u00b2"]},
                                {"type": "note", "hid": "h-new", "text": "t", "hdot": "abc"}]):
        op = {"type": "delete", "uid": "0" * 32, "url": URLS[0], "origin": [], "seen": {}, "dot": "dev-x:1",
              "hlc": [START_MS, 0, "dev-x"], **bad_op}
        a.transport.create("devices/dev-x/" + rlsync.segment_name(1, 1),
                           rlsync.encode("segment", "dev-x", {"first": 1, "last": 1, "ops": [op]}))
        a.tag(URLS[1], f"typed {i}")
        a.publish()
        w.carry()
        b.pull()
        check(f"typed {i}" in item(b.view(), URLS[1])["tags"], f"a wrong-typed field ({bad_op}) stops only its device")
        b = w.reload("b")
        b.view()
        a.transport.delete("devices/dev-x/" + rlsync.segment_name(1, 1))
        w.carry()

    # 11b. A snapshot whose highlight lacks its anchor, and a head of the wrong shape, are refused the
    #      same way, by pulls and by compaction.
    snap_state = copy.deepcopy(b.state)
    url0 = URLS[0]
    hid0 = next(iter(snap_state["items"][url0]["highlights"]))
    snap_state["items"][url0]["highlights"][hid0]["made"] = {"dot": "dev-x:1"}
    snap_data = rlsync.encode("snapshot", "dev-x", {"state": snap_state, "hlc": [START_MS, 0]})
    a.transport.create("devices/dev-x/" + rlsync.snapshot_name(1, snap_data), snap_data)
    a.transport.create("devices/dev-x/head.json", rlsync.encode("head", "dev-x", {"seq": 0}))
    a.tag(URLS[1], "past a bad snapshot")
    a.publish()
    w.carry()
    b.pull()
    check("past a bad snapshot" in item(b.view(), URLS[1])["tags"] and b.joined.get("dev-x") is None,
          "a malformed snapshot is not joined and other changes still apply")
    b = w.reload("b")
    b.view()
    b.compact()                    # reads dev-x's malformed head without stopping
    for name in list(a.transport.list("devices/dev-x")):
        a.transport.delete(f"devices/dev-x/{name}")
    w.carry()

    # 12. A segment lands but its reply is lost; another device reads it before the writer retries.
    #     The writer's next pull is not mistaken for a second installation, and nothing is sent twice.
    a.tag(URLS[2], "reply lost")
    real_create = a.transport.create

    def lost_reply(path, data, interrupt_after_bytes=None):
        a.transport.create = real_create
        real_create(path, data)
        raise rlsync.SyncError(f"PUT {path}: timed out")
    a.transport.create = lost_reply
    try:
        a.publish()
        raise Failure("the publish should have reported the lost reply")
    except rlsync.SyncError:
        pass
    w.carry()
    c = w.device("c")       # a device joining now lists a's directory and reads the landed segment
    w.carry()
    c.pull()
    check(c.state["ctx"].get(a.id) == a.seq, "c has applied the segment whose reply a lost")
    w.carry()
    real_list = a.transport.list

    def own_dir_fails(path):
        if path == f"devices/{a.id}":
            raise rlsync.SyncError(f"PROPFIND {path}: timed out")
        return real_list(path)
    a.transport.list = own_dir_fails
    try:
        a.pull()            # its own directory cannot be read now: no verdict, b's files wait
    finally:
        a.transport.list = real_list
    check(a.outbox, "with its own directory unreadable, a keeps the op unsent and raises no alarm")
    check(any("own directory unreadable" in x for x in a.stats["skipped"]), "and says why it skipped c")
    a.pull()
    check(not a.outbox, "the landed segment counts as published")
    before = sorted(a.transport.list(f"devices/{a.id}"))
    a.sync()
    check(sorted(a.transport.list(f"devices/{a.id}")) == before, "and is not sent again")

    # 12b. A newer Rill wrote under a's own id (a restored backup run with an older version): a
    #      stops instead of treating those files as damage.
    newer_seg = rlsync.segment_name(a.seq + 1, a.seq + 1)
    a.transport.create(f"devices/{a.id}/{newer_seg}",
                       rlsync.encode("segment", a.id, {"first": a.seq + 1, "last": a.seq + 1, "ops": []}, version=2))
    a.tag(URLS[0], "from the older Rill")
    try:
        a.publish()
        raise Failure("publishing over a newer Rill's files should stop")
    except rlsync.DuplicateDevice as e:
        w.notes.append(f"newer format under the own id: {e}")
    check(newer_seg in a.transport.list(f"devices/{a.id}"), "the newer file is left alone")
    a.transport.delete(f"devices/{a.id}/{newer_seg}")
    a.publish()
    w.carry()

    # 12c. A pull's head write fails: after a restart the next pull writes it.
    b.pull()
    b.set_read(URLS[0], False)
    b.publish()
    w.carry()
    a.tag(URLS[1], "for the head")
    a.publish()
    w.carry()
    real_b_replace = b.transport.replace

    def b_head_fails(path, data, etag):
        if path.endswith("head.json"):
            b.transport.replace = real_b_replace
            raise rlsync.SyncError(f"PUT {path}: 503")
        return real_b_replace(path, data, etag)
    b.transport.replace = b_head_fails
    try:
        b.pull()
        raise Failure("b's head write should have failed")
    except rlsync.SyncError:
        pass
    b = w.reload("b")
    check(b.head_dirty, "b remembers the unwritten head across a restart")
    w.carry()
    b.pull()
    w.carry()
    stored = rlsync.decode_head(b.transport.get(f"devices/{b.id}/head.json")[0], b.id)
    check(stored["ctx"].get(a.id) == a.published(), "the next pull writes the head with what b applied")

    # 13. Compaction writes its snapshot but the head announcing it fails: the next sync writes it.
    real_replace = a.transport.replace

    def failing_head(path, data, etag):
        if path.endswith("head.json"):
            a.transport.replace = real_replace
            raise rlsync.SyncError(f"PUT {path}: 503")
        return real_replace(path, data, etag)
    a.transport.replace = failing_head
    try:
        a.compact()
        raise Failure("the compaction's head write should have failed")
    except rlsync.SyncError:
        pass
    a = w.reload("a")
    check(a.head_dirty, "the unannounced snapshot is remembered")
    a.sync()
    w.carry()
    b.pull()
    check(b.joined.get(a.id) == a.snapshot, "the next sync announces the snapshot and b joins it")

    # 7. A copy of a's profile (a restored backup) publishes as dev-a too: the second one to reach
    #    a segment name stops instead of overwriting the first.
    twin_profile = os.path.join(w.tmp, "profile-a-twin")
    shutil.copytree(a.profile, twin_profile)
    twin = Device(a.id, twin_profile, w.clock, w.transport("a") if w.kind == "webdav" else a.transport)
    a.tag(URLS[3], "from a")
    twin.tag(URLS[3], "from the twin")
    twin.set_starred(URLS[3])          # two edits: its segment's name differs from a's
    a.publish()
    try:
        twin.publish()
        raise Failure("the twin should have stopped")
    except rlsync.DuplicateDevice as e:
        w.notes.append(f"cloned profile detected: {e}")
    check(len(twin.outbox) == 2, "the twin keeps its edits")
    w.carry()
    b.pull()
    check("from a" in item(b.view(), URLS[3])["tags"], "the first writer's segment is intact")
    w.carry()
    try:
        twin.pull()     # b's head has seen a dot of dev-a the twin never published
        raise Failure("the twin should not pull as dev-a either")
    except rlsync.DuplicateDevice:
        pass
    try:
        twin.write_head()   # its cached ETag is stale and the stored head is ahead of it
        raise Failure("the twin should not overwrite dev-a's head")
    except rlsync.DuplicateDevice:
        pass
    return w.converge("a", "b")


def scenario_simultaneous_saves(w: World):
    a, b, _ = seed(w)
    shared = "https://example.org/articles/found-twice"
    a.save(shared, "Found twice")
    a.tag(shared, "from a")
    a.save("https://example.org/articles/only-on-a", "Only on a")
    b.save(shared)
    b.tag(shared, "from b")
    b.save("https://example.org/articles/only-on-b", "Only on b")
    # Both publish at the same moment.
    errors = []

    def go(d):
        try:
            d.publish()
        except Exception as e:      # noqa: BLE001
            errors.append(e)
    threads = [threading.Thread(target=go, args=(d,)) for d in (a, b)]
    for t in threads:
        t.start()
    for t in threads:
        t.join()
    check(not errors, f"simultaneous publishes both succeed: {errors}")
    view = w.converge("a", "b")
    twice = item(view, shared)
    check(twice is not None and len(twice["uids"]) == 2, "the same link saved on both devices is one item with both uids")
    check(twice["tags"] == ["from a", "from b"], "its tags from both devices are kept")
    check(twice["title"] == "Found twice", "the extracted title wins over the bare link")
    check(item(view, "https://example.org/articles/only-on-a") and item(view, "https://example.org/articles/only-on-b"),
          "both other saves arrive")
    check(len(view["items"]) == 7, "seven items")
    check(not a.transport.conflict_copies and not b.transport.conflict_copies, "no conflict copies of sync files")
    w.notes.append(f"same link on both devices -> one item, uids {twice['uids']}")
    w.notes.append(control_shared_file(w))
    return view


def control_shared_file(w: World) -> str:
    """Why each device writes only its own files: one shared file loses an update or forks."""
    ta, tb = w.devices["a"].transport, w.devices["b"].transport
    ta.ensure_dir("control")
    ta.create("control/library.json", b'{"saved":[]}')
    w.carry()
    got_a, got_b = ta.get("control/library.json"), tb.get("control/library.json")
    if w.kind == "webdav":
        w.server.honor_preconditions = False
        ta.replace("control/library.json", b'{"saved":["from a"]}', got_a[1])
        tb.replace("control/library.json", b'{"saved":["from b"]}', got_b[1])
        lost = tb.get("control/library.json")[0]
        w.server.honor_preconditions = True
        ta.replace("control/library.json", b'{"saved":[]}', tb.get("control/library.json")[1])
        got_a, got_b = ta.get("control/library.json"), tb.get("control/library.json")
        ta.replace("control/library.json", b'{"saved":["from a"]}', got_a[1])
        try:
            tb.replace("control/library.json", b'{"saved":["from b"]}', got_b[1])
            refused = "accepted (lost update)"
        except Conflict:
            refused = "refused with 412"
        ta.delete("control/library.json")
        return (f"control, one shared file over WebDAV: without If-Match the second writer left {lost.decode()} "
                f"(a's save lost); with If-Match the second write was {refused}")
    ta.replace("control/library.json", b'{"saved":["from a"]}', got_a[1])
    w.clock.advance(1000)
    time.sleep(0.01)
    tb.replace("control/library.json", b'{"saved":["from b"]}', got_b[1])
    w.carry()
    copies = sorted(n for n in os.listdir(os.path.join(ta.root, "control")) if "sync-conflict" in n)
    shutil.rmtree(os.path.join(ta.root, "control"))
    shutil.rmtree(os.path.join(tb.root, "control"))
    for s in w.syncers:
        s.base = {k: v for k, v in s.base.items() if not k.startswith("control")}
    return f"control, one shared file in a synced folder: the tool kept one version and made {copies}"


def scenario_deleted_item(w: World):
    a, b, _ = seed(w)
    tomb = URLS[2]
    # b, offline, keeps working on the item a deletes.
    w.clock.advance(HOUR_MS)
    a.delete(tomb)
    b.set_starred(tomb)
    b.tag(tomb, "keep")
    hid = b.highlight(tomb, "disagree", "jump and ", ";", 36)
    b.note(hid, "Written offline on b after a deleted it.")
    view = w.converge("a", "b")
    check(item(view, tomb) is None, "edits from a device that had not seen the delete do not bring the item back")
    gone = next(d for d in view["deleted"] if d["url"] == tomb)
    check([h["note"] for h in gone["recoverable"]] == ["Written offline on b after a deleted it."],
          f"the note a never saw stays recoverable: {gone}")
    w.notes.append(f"deleted with an unseen note: {gone['recoverable'][0]['note']!r} is recoverable, item stays deleted")

    # A delete that saw everything leaves nothing to recover.
    a.delete(URLS[3])
    view = w.converge("a", "b")
    seen_all = next(d for d in view["deleted"] if d["url"] == URLS[3])
    check(seen_all["recoverable"] == [], "a delete made with full knowledge drops its annotations")

    # Saving the link again is an explicit choice: it revives the item with what it carried.
    w.clock.advance(HOUR_MS)
    b.save(tomb)
    view = w.converge("a", "b")
    back = item(view, tomb)
    check(back is not None, "saving the link again revives the item")
    check("keep" in back["tags"] and any(h["note"] == "Written offline on b after a deleted it." for h in back["highlights"]),
          "the revived item keeps its tags and notes")
    check(not back["read"], "a revived item is unread, as a local re-save is")
    w.notes.append(f"re-save revived {tomb} with uid {back['uid']} (same uid as before the delete)")
    return view


def scenario_stale_reconnect(w: World):
    a, b, _ = seed(w)
    tomb = URLS[3]
    h4 = hid_of(a.view(), tomb, "must stay deleted")
    # b goes away for longer than the retention, with unsent edits.
    b.set_read(URLS[1])
    b.tag(URLS[0], "revisit")
    b.note(h4, "Note written on the stale device.")
    # Meanwhile a deletes an item, keeps editing and compacts after the retention has passed.
    w.clock.advance(HOUR_MS)
    a.delete(tomb)
    for i in range(30):
        a.set_read(URLS[i % 3], i % 2 == 0)
        if i % 4 == 3:
            a.publish()
    a.set_read(URLS[2], True)
    a.publish()
    w.carry()
    w.clock.advance(200 * DAY_MS)
    removed = a.compact()
    w.carry()
    remaining = sorted(n for n in a.transport.list(f"devices/{a.id}"))
    check(not [n for n in remaining if n.startswith("seg-")], f"a's segments were compacted away: {remaining}")
    check(tomb not in json.dumps(a.state), "the expired tombstone is gone from a's library")
    w.notes.append(f"a compacted {removed} files after 200 days; storage keeps {remaining}")
    # b comes back.
    b.publish()
    w.carry()
    b.pull()
    view_b = b.view()
    check(item(view_b, tomb) is None and not any(d["url"] == tomb for d in view_b["deleted"]),
          "the stale device does not bring back an item deleted and collected while it was away")
    view = w.converge("a", "b")
    check(item(view, URLS[0]) and "revisit" in item(view, URLS[0])["tags"], "the stale device's tag arrives")
    check(item(view, URLS[1])["read"], "the stale device's read mark arrives")
    rec = [n["note"] for r in view["recovered"] for n in r["notes"]]
    check(rec == ["Note written on the stale device."], f"its note on the removed item is recovered: {view['recovered']}")
    w.notes.append(f"stale device: note on a collected item recovered as {rec}")

    # A brand-new device bootstraps from the snapshot and the remaining segments.
    c = w.device("c")
    w.round("a", "b", "c")
    view_c = w.converge("a", "b", "c")
    check(view_c == view, "a new device converges from the snapshot")
    exported = export_library(c.state)
    check(exported == export_library(a.state), "the export is the same on every device")
    check([n["note"] for r in exported["recovered_notes"] for n in r["notes"]] == rec, "the export carries recovered notes")
    return view


def scenario_resave_after_collection(w: World):
    a, b, _ = seed(w)
    c = w.device("c")
    w.converge("a", "b", "c")
    url = URLS[2]
    # a deletes the item while b, offline, saves the link again and tags it. c reads all of a's
    # segments. a's tombstone expires and a compacts before b's save arrives.
    w.clock.advance(HOUR_MS)
    a.delete(url)
    b.save(url)
    b.tag(url, "mine")
    a.publish()
    w.carry()
    c.pull()
    w.clock.advance(200 * DAY_MS)
    a.compact()
    w.carry()
    c.pull()            # nothing is missing here, but c joins a's new snapshot all the same
    b.sync()
    w.carry()
    view = w.converge("a", "b", "c")
    back = item(view, url)
    check(back is not None, "a save the deleting device never saw keeps the link")
    check(back["tags"] == ["mine"] and back["highlights"] == [] and back["title"] == url,
          f"what the delete saw stays deleted on every device; b's later changes stay: {back}")
    w.notes.append(f"re-save unseen by an expired delete: {url} kept with only {back['tags']}")
    return view


def scenario_repeat_compaction(w: World):
    a, b, _ = seed(w)
    c = w.device("c")
    w.converge("a", "b", "c")
    url = URLS[2]
    # a deletes while b, offline, saves the link again. c reads everything a writes.
    w.clock.advance(HOUR_MS)
    a.delete(url)
    b.save(url)
    b.tag(url, "mine")
    a.publish()
    w.carry()
    c.pull()
    w.clock.advance(10 * DAY_MS)
    a.compact()                 # the tombstone has not expired: the snapshot keeps it
    w.carry()
    c.pull()
    first = c.joined.get(a.id)
    w.clock.advance(200 * DAY_MS)
    a.compact()                 # nothing new from a, but the tombstone is gone now
    check(a.snapshot != first, "a rewritten snapshot takes a new name")
    if w.kind == "folder":
        # The new snapshot first reaches c's folder incomplete.
        w.carry(truncate={f"devices/{a.id}/{a.snapshot}": 60})
        c.pull()
        check(c.joined.get(a.id) == first, "an incomplete snapshot is not joined")
        check(a.id not in c.head_cache, "and the head announcing it is not marked seen")
    w.carry()
    c.pull()
    check(c.joined.get(a.id) == a.snapshot, "the complete snapshot is joined")
    b.sync()
    w.carry()
    view = w.converge("a", "b", "c")
    back = item(view, url)
    check(back["tags"] == ["mine"] and back["title"] == url,
          f"every device drops what the expired delete saw, c included: {back}")
    w.notes.append(f"second compaction at one sequence: {first} then {a.snapshot}; c rejoined")
    return view


def scenario_skewed_bootstrap(w: World):
    a, b, _ = seed(w)
    w.clock.advance(HOUR_MS)
    a.compact()
    w.carry()
    # c's clock runs two hours behind and it learns the library from a's snapshot alone.
    c = w.device("c", skew_ms=-2 * HOUR_MS)
    w.carry()
    c.pull()
    check(not [n for n in a.transport.list(f"devices/{a.id}") if n.startswith("seg-")],
          "a's segments were compacted away: the snapshot is all c reads")
    check(tuple(c.hlc) >= tuple(a.hlc), f"joining a snapshot advances the clock: c {c.hlc}, a {a.hlc}")
    w.clock.advance(60_000)
    c.tag(URLS[0], "SYNC")          # the same tag key as "Sync": a relabel
    c.set_title(URLS[0], "Retitled on c")
    view = w.converge("a", "b", "c")
    first = item(view, URLS[0])
    check("SYNC" in first["tags"] and first["title"] == "Retitled on c",
          f"a later edit from a device that bootstrapped from a snapshot wins: {first}")
    # Toggling a value many times leaves one value and no history behind it, for a tag whose
    # name contains the separator the replaced list uses too.
    for i in range(50):
        c.set_starred(URLS[1], i % 2 == 0)
    for i in range(10):
        c.tag(URLS[1], "a|b", on=i % 2 == 0)
    view = w.converge("a", "b", "c")
    for d in w.devices.values():
        rec = d.state["items"][URLS[1]]
        check(len(rec["starred"]) == 1 and len(rec["tags"]["a|b"]) == 1 and not rec["replaced"],
              f"{d.id} keeps one value each and no replaced entries: {len(rec['starred'])}, {rec['replaced']}")
    w.notes.append("a skewed device that bootstrapped from a snapshot relabels and retitles last; 50 toggles leave one value")
    return view


def scenario_note_after_collection(w: World):
    a, b, _ = seed(w)
    url = URLS[0]
    h1 = hid_of(a.view(), url, "small text records travel well")
    # a deletes the item; b, offline, rewrites its note, adds a highlight with a note and saves
    # the link again. a's tombstone expires and a compacts before b returns.
    w.clock.advance(HOUR_MS)
    a.delete(url)
    b.note(h1, "Rewritten offline on b.")
    h2 = b.highlight(url, "Every sync system", start=14)
    b.note(h2, "A new note on b.")
    b.save(url)
    a.publish()
    w.carry()
    w.clock.advance(200 * DAY_MS)
    a.compact()
    w.carry()
    view = w.converge("a", "b")
    kept = item(view, url)
    check(kept and [h["note"] for h in kept["highlights"]] == ["A new note on b."],
          f"the new highlight stays on the kept item: {kept}")
    recovered = [n["note"] for r in view["recovered"] for n in r["notes"]]
    check(recovered == ["Rewritten offline on b."],
          f"the rewrite of a highlight the delete removed is a recovered note, not lost: {view['recovered']}")
    w.notes.append(f"note on a highlight collected with the delete: recovered as {recovered}")
    return view


def scenario_superseded_after_compaction(w: World):
    a, b, _ = seed(w)
    c = w.device("c")
    w.converge("a", "b", "c")
    url = "https://example.org/articles/superseded"
    b.save(url, "Superseded")
    hid = b.highlight(url, "quote", start=1)
    w.round("a", "b", "c")
    a.note(hid, "N1, replaced later")
    a.publish()
    w.carry()
    b.pull()
    b.note(hid, "N2 replaces N1")
    b.publish()
    w.carry()
    # c reads b's files but not yet a's (a's directory is late or unreadable), deletes and compacts.
    devices = c.devices
    c.devices = lambda: [x for x in devices() if x != a.id]
    c.pull()
    c.devices = devices
    w.clock.advance(HOUR_MS)
    c.delete(url)
    c.publish()
    w.clock.advance(200 * DAY_MS)
    c.compact()
    w.carry()
    view = w.converge("a", "b", "c")
    check(not [r for r in view["recovered"] if r["url"] == url],
          f"a note version b replaced does not come back with the compaction: {view['recovered']}")
    w.notes.append("a version replaced before a compaction that never saw it stays replaced on every device")
    return view


def scenario_expiry_waits(w: World):
    a, b, _ = seed(w)
    c = w.device("c")
    w.converge("a", "b", "c")
    url = "https://example.org/articles/saved-twice"
    b.save(url, "Saved twice")
    b.publish()
    w.carry()
    c.pull()
    w.clock.advance(60_000)
    b.save(url, "Saved twice, again")      # a second save: c will not see it in time
    b.publish()
    w.carry()
    a.pull()
    a.delete(url)                          # a saw both saves
    a.publish()
    w.carry()
    real_get = c.transport.get
    late = rlsync.segment_name(b.published(), b.published())

    def lagging(path, if_none_match=None):
        if path.endswith(late):
            raise rlsync.SyncError(f"GET {path}: timed out")
        return real_get(path, if_none_match)
    c.transport.get = lagging
    c.pull()
    w.clock.advance(200 * DAY_MS)
    c.compact()                            # the tombstone has expired, but c lacks a save it covered
    c.transport.get = real_get
    check(url in c.state["items"] and c.state["items"][url]["deletes"],
          "c keeps the tombstone until it has everything the delete saw")
    view = w.converge("a", "b", "c")
    check(item(view, url) is None, f"the item stays deleted on every device: {view['items']}")
    w.notes.append("a tombstone waits for everything its delete saw before it expires")
    return view


def scenario_removed_note_three_devices(w: World):
    a, b, _ = seed(w)
    c = w.device("c")
    w.converge("a", "b", "c")
    url = URLS[2]
    hid = hid_of(a.view(), url, "order events by what each device has seen")
    w.clock.advance(60_000)
    c.note(hid, "c's note, removed later by b")
    c.publish()
    w.carry()
    b.pull()
    b.unhighlight(hid)                 # the removal saw c's note
    b.publish()
    w.carry()
    devices = a.devices
    a.devices = lambda: [x for x in devices() if x != c.id]
    a.pull()                           # a has b's removal but not c's note
    a.devices = devices
    a.delete(url)                      # the delete saw the removal, not the note
    a.publish()
    view = w.converge("a", "b", "c")
    gone = next(d for d in view["deleted"] if d["url"] == url)
    check(gone["recoverable"] == [], f"a note a removal saw is not recoverable: {gone}")
    w.clock.advance(200 * DAY_MS)
    a.compact()
    view = w.converge("a", "b", "c")
    check(not [r for r in view["recovered"] if r["url"] == url],
          f"nor does it come back after the tombstone expires: {view['recovered']}")
    w.notes.append("a note removed with its highlight stays removed through a delete and compaction")
    return view


def scenario_removed_note_arrives_late(w: World):
    a, b, _ = seed(w)
    c = w.device("c")
    x = w.device("x")
    w.converge("a", "b", "c", "x")
    url = "https://example.org/articles/late-note"
    b.save(url, "Late note")
    hid = b.highlight(url, "quote", start=1)
    w.converge("a", "b", "c", "x")
    a.note(hid, "Written on a, then removed with its highlight on b")
    a.publish()
    w.carry()
    b.pull()
    b.unhighlight(hid)                 # the removal saw a's note
    b.publish()
    w.carry()
    # x and c read b's files but not a's: x deletes (seeing the removal, not the note), c compacts.
    for d in (x, c):
        d.devices = (lambda real: lambda: [k for k in real() if k != a.id])(d.devices)
    x.pull()
    w.clock.advance(HOUR_MS)
    x.delete(url)
    x.publish()
    w.carry()
    c.pull()
    w.clock.advance(200 * DAY_MS)
    c.compact()
    for d in (x, c):
        del d.devices
    view = w.converge("a", "b", "c", "x")
    check(not [r for r in view["recovered"] if r["url"] == url],
          f"a note that reaches the compacting device after the removal that saw it stays removed: {view['recovered']}")
    return view


def scenario_removed_note_after_collection(w: World):
    a, b, _ = seed(w)
    url = URLS[3]
    hid = hid_of(a.view(), url, "must stay deleted")
    w.clock.advance(HOUR_MS)
    a.delete(url)
    b.note(hid, "Written, then removed with its highlight, offline")
    b.unhighlight(hid)
    b.save(url)
    a.publish()
    w.carry()
    w.clock.advance(200 * DAY_MS)
    a.compact()
    w.carry()
    view = w.converge("a", "b")
    check(item(view, url) is not None and item(view, url)["highlights"] == [], f"the item is kept, without the highlight: {item(view, url)}")
    check(not [r for r in view["recovered"] if r["url"] == url],
          f"a note removed together with its highlight does not come back as a recovered note: {view['recovered']}")
    return view


def scenario_compaction_interrupted(w: World):
    a, b, _ = seed(w)
    url = URLS[0]
    w.clock.advance(HOUR_MS)
    a.delete(url)
    w.converge("a", "b")
    w.clock.advance(200 * DAY_MS)
    real_create = a.transport.create

    # 1. The snapshot lands but the reply is lost: a does not know it compacted, b may join it.
    def lost_reply(path, data, interrupt_after_bytes=None):
        a.transport.create = real_create
        real_create(path, data)
        raise rlsync.SyncError(f"PUT {path}: timed out")
    a.transport.create = lost_reply
    try:
        a.compact()
        raise Failure("the compaction should have reported the lost reply")
    except rlsync.SyncError:
        pass
    a = w.reload("a")
    check(a.pending_snapshot is not None, "the snapshot is recorded as pending")
    real_get = a.transport.get

    def fails_once(path, if_none_match=None):
        a.transport.get = real_get
        raise rlsync.SyncError(f"GET {path}: timed out")
    a.transport.get = fails_once
    try:
        a.sync()
        raise Failure("the first sync should have met the failed request")
    except rlsync.SyncError:
        pass
    check(a.pending_snapshot is not None, "a failed request leaves the snapshot pending")
    a.sync()
    w.carry()
    b.pull()
    check(a.snapshot and b.joined.get(a.id) == a.snapshot, "a adopts its unrecorded snapshot and announces it")
    a.save(url)                    # saving the expired link again
    view = w.converge("a", "b")
    check(export_library(a.state) == export_library(b.state), "both libraries export the same")
    check(item(view, url)["tags"] == [] and item(view, url)["highlights"] == [],
          f"what the expired delete saw stays deleted on both: {item(view, url)}")

    # 2. The next snapshot is cut short at its final name: the retry replaces it.
    a.tag(url, "after")
    w.clock.advance(HOUR_MS)

    def truncated(path, data, interrupt_after_bytes=None):
        if "/snap-" not in path:
            return real_create(path, data, interrupt_after_bytes)
        a.transport.create = real_create
        real_create(path, data[:200])
        raise rlsync.SyncError(f"PUT {path}: connection reset")
    a.transport.create = truncated
    try:
        a.compact()
        raise Failure("the compaction should have stopped")
    except rlsync.SyncError:
        pass
    a = w.reload("a")
    a.compact()
    w.carry()
    c = w.device("c")
    view = w.converge("a", "b", "c")
    check(len(c.view()["items"]) == 4 and not [x for x in c.stats["skipped"] if "snap-" in x],
          f"a new device reads the repaired snapshot: {c.stats['skipped']}")
    w.notes.append("an unrecorded snapshot is adopted; a truncated one is written again")
    return view


def scenario_late_snapshot_upload(w: World):
    a, b, _ = seed(w)
    url = URLS[1]
    real_create = a.transport.create
    a.delete(url)
    w.converge("a", "b")
    w.clock.advance(200 * DAY_MS)
    held = {}

    # a's first compaction times out with nothing stored; the server completes the upload later.
    def gave_up(path, data, interrupt_after_bytes=None):
        if "/snap-" not in path:
            return real_create(path, data, interrupt_after_bytes)
        a.transport.create = real_create
        held[path] = data
        raise rlsync.SyncError(f"PUT {path}: timed out")
    a.transport.create = gave_up
    try:
        a.compact()
        raise Failure("the compaction should have timed out")
    except rlsync.SyncError:
        pass
    a.sync()
    check(a.pending_snapshot is None and a.snapshot is None, "a finds nothing at the pending name and forgets it")
    for path, data in held.items():
        real_create(path, data)
    w.carry()
    b.pull()
    check(a.id not in b.joined, "b does not join a snapshot no head announces")
    b.save(url)                        # saving the expired link again
    view = w.converge("a", "b")
    check(export_library(a.state) == export_library(b.state), "both libraries export the same")
    w.notes.append("a snapshot upload that lands after its writer gave up is not joined by anyone")
    return view


def scenario_lost_authorization(w: World):
    a, b, _ = seed(w)
    a.tag(URLS[0], "while signed out")
    if w.kind == "webdav":
        a.transport = WebDavTransport(w.server.url, "rill-test", "revoked")
        try:
            a.publish()
            raise Failure("a revoked credential must be refused")
        except AuthError:
            pass
        check(len(a.outbox) == 1, "the edit waits in the outbox")
        a.transport = WebDavTransport(w.server.url, "rill-test", "test-only")
        w.notes.append("401 kept the edit queued; signing in again sent it")
    else:
        w.notes.append("folder transport has no credentials of its own: nothing to revoke")
    return w.converge("a", "b")


def property_trial(seed: int, tmp: str, trace=None):
    """One random history of offline edits on three devices, exchanged in random partial orders.
    Returns None when every device, a fresh replay of all journals (in another order, twice) and a
    join of the whole libraries (as snapshots) show the same library; otherwise what differs."""
    import random
    rng = random.Random(seed)
    urls = [f"https://example.org/p/{i}" for i in range(5)]
    clock = Clock(START_MS)
    devs = []
    for i, name in enumerate("pqr"):
        d = Device(f"dev-{name}", os.path.join(tmp, f"{seed}-{name}"), clock, None,
                   skew_ms=rng.randint(-3, 3) * HOUR_MS, seed=seed * 10 + i)
        d.save_profile = lambda: None
        devs.append(d)
    journal = {d.id: [] for d in devs}
    applied = {(d.id, e.id): 0 for d in devs for e in devs}
    snapshots = {}          # device -> (version, its latest compacted library, its HLC), as on the storage
    joined = set()
    compacted = False
    log = trace if trace is not None else (lambda *a: None)

    def exchange(d, e, upto=None):
        if e.id in snapshots and (d.id, e.id, snapshots[e.id][0]) not in joined:
            log(f"{d.id} joins {e.id}'s snapshot")
            d.state = rlsync.join(d.state, snapshots[e.id][1])      # as pull joins each new snapshot
            d.observe(snapshots[e.id][2])
            joined.add((d.id, e.id, snapshots[e.id][0]))
        ops = journal[e.id]
        n = len(ops) if upto is None else rng.randint(applied[(d.id, e.id)], len(ops))
        for op in ops[applied[(d.id, e.id)]:n]:
            log(f"{d.id} applies {op['dot']} {op['type']} {op.get('field', op.get('label', ''))}")
            d.state = rlsync.apply_op(d.state, op)
            d.observe(op["hlc"])
        applied[(d.id, e.id)] = max(applied[(d.id, e.id)], n)

    for _ in range(rng.randint(10, 40)):
        d = rng.choice(devs)
        clock.advance(rng.randint(1, 600) * 1000)
        live = [u for u in urls if rlsync.groups(d.state).get(u)]
        hls = [(u, h) for u in live for h, hv in rlsync.merged(d.state, rlsync.groups(d.state)[u])["highlights"].items()
               if hv["made"]]
        choice = rng.random()
        try:
            if choice < 0.25 or not live:
                d.save(rng.choice(urls), rng.choice([None, "A title", "Another title"]))
            elif choice < 0.4:
                d.set_read(rng.choice(live), rng.random() < 0.5)
            elif choice < 0.5:
                d.set_starred(rng.choice(live), rng.random() < 0.5)
            elif choice < 0.62:
                d.tag(rng.choice(live), rng.choice(["x", "Y", "z z"]), on=rng.random() < 0.7)
            elif choice < 0.72:
                d.highlight(rng.choice(live), rng.choice(["one", "two"]), start=rng.randint(0, 50))
            elif choice < 0.84 and hls:
                d.note(rng.choice(hls)[1], f"note {rng.randint(0, 999)}")
            elif choice < 0.88 and hls:
                d.unhighlight(rng.choice(hls)[1])
            elif choice < 0.93:
                # compaction with every tombstone past its retention, whatever others have seen
                log(f"{d.id} compacts")
                d.state = rlsync.compact(d.state, clock.ms + 1000 * DAY_MS)
                snapshots[d.id] = (snapshots[d.id][0] + 1 if d.id in snapshots else 1, copy.deepcopy(d.state),
                                   list(d.hlc))
                compacted = True
            else:
                d.delete(rng.choice(live))
        except KeyError:
            pass
        for op in d.outbox:
            log(f"{d.id} makes {op['dot']} {op['type']} {op['url']} {op.get('field', op.get('label', ''))}")
        journal[d.id].extend(d.outbox)
        d.outbox = []
        applied[(d.id, d.id)] = len(journal[d.id])
        if rng.random() < 0.4:
            x, y = rng.sample(devs, 2)
            exchange(x, y, upto=True)
    for d in devs:
        for e in rng.sample(devs, len(devs)):
            if e is not d:
                exchange(d, e)
    views = [d.view() for d in devs]
    fresh = rlsync.empty_state()
    for _ in range(2):          # every journal, interleaved at random, twice
        cursors = {k: 0 for k in journal}
        while any(cursors[k] < len(v) for k, v in journal.items()):
            k = rng.choice([k for k in journal if cursors[k] < len(journal[k])])
            fresh = rlsync.apply_op(fresh, journal[k][cursors[k]])
            cursors[k] += 1
    snap = rlsync.empty_state()
    for d in rng.sample(devs, len(devs)):
        snap = rlsync.join(snap, d.state)
    snap = rlsync.join(snap, devs[0].state)
    # A replay that never compacts legitimately still lists tombstones a compaction dropped.
    others = [(f"device {i}", v) for i, v in enumerate(views[1:], 1)] + [("snapshot join", rlsync.view(snap))]
    if not compacted:
        others.append(("replay", rlsync.view(fresh)))
    bad = [(name, v) for name, v in others if v != views[0]]
    if not bad:
        return None
    return f"{', '.join(n for n, _ in bad)} differ from device 0 (compacted: {compacted})\n{diff(views[0], bad[0][1])}"


class FlakyFolder(FolderTransport):
    """A folder whose requests fail at random, before taking effect or after (a lost reply)."""

    def __init__(self, root, rng, p):
        super().__init__(root)
        self.rng, self.p = rng, p

    def _maybe(self, fn, *args):
        if self.p and self.rng.random() < self.p:
            if self.rng.random() < 0.5:
                raise rlsync.SyncError("timed out (nothing done)")
            fn(*args)
            raise rlsync.SyncError("reply lost")
        return fn(*args)

    def list(self, path):
        return self._maybe(super().list, path)

    def get(self, path, if_none_match=None):
        return self._maybe(super().get, path, if_none_match)

    def create(self, path, data, interrupt_after_bytes=None):
        return self._maybe(super().create, path, data)

    def replace(self, path, data, etag):
        return self._maybe(super().replace, path, data, etag)

    def delete(self, path):
        return self._maybe(super().delete, path)


def device_property_trial(seed: int, tmp: str, failures: float = 0.0):
    """Random histories through the real Device.publish / pull / compact over one shared folder,
    with clock skew and expiring tombstones. Every device must end with the same library, and every
    note version no later edit replaced and no delete saw must be shown somewhere: on an item, with
    a deleted item, or among the recovered notes. (After a stress test the Fable review ran.)"""
    import random
    rng = random.Random(seed)
    clock = Clock(START_MS)
    root = os.path.join(tmp, f"store-{seed}")
    devs = [Device(f"dev-{x}", os.path.join(tmp, f"{seed}-{x}"), clock, FlakyFolder(root, rng, failures),
                   skew_ms=rng.randint(-3, 3) * HOUR_MS, seed=seed * 10 + i) for i, x in enumerate("abc")]
    for d in devs:
        d.save_profile = lambda: None
    urls = [f"https://example.org/p/{i}" for i in range(4)]
    for _ in range(rng.randint(15, 60)):
        d = rng.choice(devs)
        clock.advance(rng.randint(1, 600) * 1000)
        live = [u for u in urls if rlsync.groups(d.state).get(u)]
        hls = [h for u in live for h, hv in d.state["items"][u]["highlights"].items() if hv["made"]]
        r = rng.random()
        try:
            if r < 0.15 or not live:
                d.save(rng.choice(urls), rng.choice([None, "A", "B"]))
            elif r < 0.25:
                d.set_read(rng.choice(live), rng.random() < 0.5)
            elif r < 0.33:
                d.set_starred(rng.choice(live), rng.random() < 0.5)
            elif r < 0.42:
                d.tag(rng.choice(live), rng.choice(["x", "Y", "z z"]), on=rng.random() < 0.7)
            elif r < 0.50:
                d.highlight(rng.choice(live), rng.choice(["one", "two"]), start=rng.randint(0, 50))
            elif r < 0.60 and hls:
                d.note(rng.choice(hls), f"note {rng.randint(0, 999)}")
            elif r < 0.63 and hls:
                d.unhighlight(rng.choice(hls))
            elif r < 0.70:
                d.delete(rng.choice(live))
            elif r < 0.80:
                d.publish()
            elif r < 0.93:
                d.pull()
            else:
                if rng.random() < 0.6:
                    clock.advance(200 * DAY_MS)
                d.compact()
        except KeyError:
            pass
        except rlsync.DuplicateDevice as e:
            return f"a request failure was taken for a second installation: {e}"
        except rlsync.SyncError:
            pass                # a failed request: the device retries on its next sync
    for d in devs:
        d.transport.p = 0
    for _ in range(4):
        for d in devs:
            d.sync()
    views = [d.view() for d in devs]
    if any(v != views[0] for v in views):
        bad = next(v for v in views if v != views[0])
        return f"devices differ\n{diff(views[0], bad)}"
    shown = json.dumps(views[0], ensure_ascii=False)
    st = devs[0].state
    for rec in st["items"].values():
        seen = rlsync.seen_by(rec["deletes"]) if rec["saves"] and rlsync.is_deleted(rec) else {}
        for h in rec["highlights"].values():
            if h["removals"]:
                continue
            for dot, (text, _) in h["notes"].items():
                if dot not in h["superseded"] and not rlsync.covered(dot, seen) and json.dumps(text) not in shown:
                    return f"note {text!r} ({dot}) is kept but shown nowhere"
    return None


def property_devices(trials=300, seed=57, failures_rate=0.0):
    tmp = tempfile.mkdtemp(prefix="rill-56-devices-")
    failures = 0
    try:
        for trial in range(trials):
            problem = device_property_trial(seed * 100_000 + trial, tmp, failures_rate)
            if problem:
                failures += 1
                print(f"FAIL device property seed {seed * 100_000 + trial}: {problem}")
                break
        if not failures:
            print(f"PASS device property: {trials} random three-device histories through publish, pull and "
                  f"compaction converge and show every kept note"
                  + (f" ({failures_rate:.0%} of requests fail, half after taking effect)" if failures_rate else ""))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    return failures


def property_convergence(trials=2000, seed=56):
    """Random histories that must converge; see property_trial."""
    tmp = tempfile.mkdtemp(prefix="rill-56-property-")
    failures = 0
    try:
        for trial in range(trials):
            problem = property_trial(seed * 100_000 + trial, tmp)
            if problem:
                failures += 1
                print(f"FAIL property seed {seed * 100_000 + trial}: {problem}")
                break
        if not failures:
            print(f"PASS convergence property: {trials} random three-device histories converge "
                  "(peers with random compaction, replay in another order twice, joined snapshots)")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    return failures


SCENARIOS = {
    "offline_edits": scenario_offline_edits,
    "interrupted_writes": scenario_interrupted_writes,
    "simultaneous_saves": scenario_simultaneous_saves,
    "deleted_item": scenario_deleted_item,
    "stale_reconnect": scenario_stale_reconnect,
    "resave_after_collection": scenario_resave_after_collection,
    "repeat_compaction": scenario_repeat_compaction,
    "skewed_bootstrap": scenario_skewed_bootstrap,
    "note_after_collection": scenario_note_after_collection,
    "superseded_after_compaction": scenario_superseded_after_compaction,
    "expiry_waits": scenario_expiry_waits,
    "removed_note_after_collection": scenario_removed_note_after_collection,
    "removed_note_three_devices": scenario_removed_note_three_devices,
    "removed_note_arrives_late": scenario_removed_note_arrives_late,
    "compaction_interrupted": scenario_compaction_interrupted,
    "late_snapshot_upload": scenario_late_snapshot_upload,
    "lost_authorization": scenario_lost_authorization,
}


def run(kinds, update, only):
    failures = 0
    results = {}
    for name, fn in SCENARIOS.items():
        if only and name not in only:
            continue
        for kind in kinds:
            tmp = tempfile.mkdtemp(prefix=f"rill-56-{name}-{kind}-")
            w = World(kind, tmp)
            try:
                view = fn(w)
                requests = {n: d.transport.requests for n, d in w.devices.items()}
                results.setdefault(name, {})[kind] = view
                print(f"PASS {name} [{kind}] requests={requests}")
                for note in w.notes:
                    print(f"     {note}")
            except Exception:       # noqa: BLE001
                failures += 1
                print(f"FAIL {name} [{kind}]")
                traceback.print_exc()
            finally:
                w.close()
                shutil.rmtree(tmp, ignore_errors=True)
        views = results.get(name, {})
        if len(views) == 2 and views["folder"] != views["webdav"]:
            failures += 1
            print(f"FAIL {name}: the transports ended differently\n{diff(views['folder'], views['webdav'])}")
        if views:
            path = os.path.join(EXPECTED, f"{name}.json")
            got = next(iter(views.values()))
            if update:
                os.makedirs(EXPECTED, exist_ok=True)
                with open(path, "w") as f:
                    json.dump(got, f, indent=2, sort_keys=True, ensure_ascii=False)
                    f.write("\n")
            else:
                try:
                    with open(path) as f:
                        want = json.load(f)
                except FileNotFoundError:
                    want = None
                if want != got:
                    failures += 1
                    print(f"FAIL {name}: differs from expected/{name}.json\n{diff(want, got)}")
    return failures


def measure():
    """Sizes and times for a large library, to set resource limits."""
    clock = Clock(START_MS)
    tmp = tempfile.mkdtemp(prefix="rill-56-measure-")
    try:
        d = Device("dev-m", os.path.join(tmp, "p"), clock, FolderTransport(os.path.join(tmp, "s")), seed=7)
        d.save_profile = lambda: None           # measuring the model, not the disk
        n = 2000
        t0 = time.perf_counter()
        for i in range(n):
            url = f"https://example.org/articles/{i:05d}-a-reasonably-long-slug-for-an-article"
            d.save(url, f"Article number {i} with an ordinary headline")
            d.tag(url, ["later", "Design", "Rust", "Sync"][i % 4])
            if i % 2 == 0:
                hid = d.highlight(url, "a quoted sentence of moderate length from the article text", "before ", " after", 100)
                d.note(hid, "A note of about one line, written while reading. " * 3)
            clock.advance(1000)
        build_s = time.perf_counter() - t0
        ops = d.outbox
        seg = rlsync.encode("segment", d.id, {"first": 1, "last": rlsync.SEGMENT_MAX_OPS,
                                              "ops": ops[:rlsync.SEGMENT_MAX_OPS]})
        snap = rlsync.encode("snapshot", d.id, {"state": d.state, "hlc": d.hlc})
        t0 = time.perf_counter()
        rlsync.join(rlsync.empty_state(), rlsync.decode(snap, "snapshot", d.id)["state"])
        join_s = time.perf_counter() - t0
        t0 = time.perf_counter()
        rlsync.view(d.state)
        view_s = time.perf_counter() - t0
        print(f"MEASURE {n} items, {len(ops)} ops ({build_s:.1f}s to build in Python)")
        print(f"     segment of {rlsync.SEGMENT_MAX_OPS} ops: {len(seg)/1024:.0f} KiB, gzip {len(gzip.compress(seg))/1024:.0f} KiB")
        print(f"     snapshot: {len(snap)/1024:.0f} KiB, gzip {len(gzip.compress(snap))/1024:.0f} KiB "
              f"({len(snap)/n:.0f} bytes per item)")
        print(f"     join of the snapshot into an empty library: {join_s*1000:.0f} ms; view: {view_s*1000:.0f} ms (Python)")
        url = "https://example.org/articles/00000-a-reasonably-long-slug-for-an-article"
        before = len(rlsync.canonical(d.state["items"][url]))
        for i in range(1000):
            d.set_read(url, i % 2 == 0)
        after = len(rlsync.canonical(d.state["items"][url]))
        print(f"     one item's record: {before} bytes, {after} bytes after 1,000 more read toggles")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--transport", choices=["folder", "webdav", "both"], default="both")
    p.add_argument("--update-expected", action="store_true")
    p.add_argument("--measure", action="store_true")
    p.add_argument("scenario", nargs="*")
    args = p.parse_args()
    kinds = ["folder", "webdav"] if args.transport == "both" else [args.transport]
    failures = run(kinds, args.update_expected, set(args.scenario))
    if not args.scenario:
        failures += property_convergence()
        if "folder" in kinds:  # Both randomized device trials use FlakyFolder.
            failures += property_devices()
            failures += property_devices(trials=600, seed=58, failures_rate=0.15)
    if args.measure:
        measure()
    print("FAILED" if failures else "ALL PASSED", f"({failures} failures)" if failures else "")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
