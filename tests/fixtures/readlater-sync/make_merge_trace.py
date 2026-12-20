"""Records the prototype's random three-device histories as a trace the C++ merge replays (RILL-57).

Each trial is property_trial's history (run_scenarios.py) with every step written down: an op a
device made, an op a device applied, a compaction and a snapshot join. For each compaction and at
the end it records the SHA-256 of the prototype's library in its canonical JSON, and at the end
every device's view, so tst_readlatermerge can check that src/core/sync/ReadLaterMerge does exactly
what rlsync.py does: the same libraries byte for byte, the same views.

    python3 make_merge_trace.py [--trials N] [--seed S] [--out FILE]

The committed trace is merge-trace.json (the defaults). Regenerate it only after an intended change
to the model, and review the C++ side with it.
"""

from __future__ import annotations

import argparse
import copy
import json
import os
import random
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rlsync  # noqa: E402
from rlsync import DAY_MS, Clock, Device  # noqa: E402

START_MS = 1_797_724_800_000      # 2026-12-20T00:00:00Z, as run_scenarios.py
HOUR_MS = 60 * 60 * 1000


def digest(state) -> str:
    return rlsync.sha256(state)


def trial(seed: int, tmp: str) -> dict:
    rng = random.Random(seed)
    urls = [f"https://example.org/p/{i}" for i in range(5)]
    clock = Clock(START_MS)
    devs = []
    for i, name in enumerate("pqr"):
        d = Device(f"dev-{name}", os.path.join(tmp, f"{seed}-{name}"), clock, None,
                   skew_ms=rng.randint(-3, 3) * HOUR_MS, seed=seed * 10 + i)
        d.save_profile = lambda: None
        devs.append(d)
    events = []
    journal = {d.id: [] for d in devs}
    applied = {(d.id, e.id): 0 for d in devs for e in devs}
    snapshots = {}
    joined = set()
    compacted = False

    def exchange(d, e, upto=None):
        if e.id in snapshots and (d.id, e.id, snapshots[e.id][0]) not in joined:
            d.state = rlsync.join(d.state, snapshots[e.id][1])
            d.observe(snapshots[e.id][2])
            joined.add((d.id, e.id, snapshots[e.id][0]))
            events.append({"join": d.id, "from": e.id, "snap": snapshots[e.id][0]})
        ops = journal[e.id]
        n = len(ops) if upto is None else rng.randint(applied[(d.id, e.id)], len(ops))
        for op in ops[applied[(d.id, e.id)]:n]:
            d.state = rlsync.apply_op(d.state, op)
            d.observe(op["hlc"])
            events.append({"apply": d.id, "dot": op["dot"]})
        applied[(d.id, e.id)] = max(applied[(d.id, e.id)], n)

    for _ in range(rng.randint(10, 40)):
        d = rng.choice(devs)
        clock.advance(rng.randint(1, 600) * 1000)
        live = [u for u in urls if rlsync.groups(d.state).get(u)]
        # Sorted: the prototype builds these from sets, whose order follows the hash seed.
        hls = sorted((u, h) for u in live for h, hv in rlsync.merged(d.state, rlsync.groups(d.state)[u])["highlights"].items()
                     if hv["made"])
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
                now = clock.ms + 1000 * DAY_MS
                d.state = rlsync.compact(d.state, now)
                version = snapshots[d.id][0] + 1 if d.id in snapshots else 1
                snapshots[d.id] = (version, copy.deepcopy(d.state), list(d.hlc))
                compacted = True
                events.append({"compact": d.id, "now": now, "snap": version, "state": digest(d.state)})
            else:
                d.delete(rng.choice(live))
        except KeyError:
            pass
        for op in d.outbox:
            events.append({"make": d.id, "op": op})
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
    out = {"seed": seed, "compacted": compacted, "events": events,
           "views": {d.id: d.view() for d in devs}, "states": {d.id: digest(d.state) for d in devs},
           "exports": {d.id: rlsync.export_library(d.state) for d in devs[:1]}}
    if not compacted:
        fresh = rlsync.empty_state()
        for d in devs:
            for op in journal[d.id]:
                fresh = rlsync.apply_op(fresh, op)
        out["replay"] = rlsync.view(fresh)
    return out


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--trials", type=int, default=40)
    parser.add_argument("--seed", type=int, default=57)
    parser.add_argument("--out", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "merge-trace.json"))
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="rill-57-trace-") as tmp:
        trials = [trial(args.seed * 100_000 + i, tmp) for i in range(args.trials)]
    with open(args.out, "w", encoding="utf-8") as f:
        json.dump({"format": "rill-readlater-merge-trace", "version": 1, "trials": trials}, f,
                  sort_keys=True, separators=(",", ":"), ensure_ascii=False)
        f.write("\n")
    print(f"{args.out}: {args.trials} trials, {sum(len(t['events']) for t in trials)} events, "
          f"{sum(t['compacted'] for t in trials)} with compaction")


if __name__ == "__main__":
    main()
