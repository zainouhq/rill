"""A stand-in for a synchronization tool between two local folders, one per simulated device.

It behaves the way Syncthing documents (and Nextcloud's and Dropbox's clients behave similarly):

- a file changed on one side only is copied to the other through a temporary name and a rename;
- a file changed on both sides since the last run keeps the newer copy (ties: the first folder) and
  renames the other to <name>.sync-conflict-<n>-<side><ext> on both sides;
- a deletion propagates unless the other side changed the file meanwhile;
- every file is synchronized, the devices' own temporary files included, as Syncthing does
  without an ignore pattern.

`truncate` imitates a tool or network file system that exposes a file before it has fully
arrived, and `hold` one that delivers files in a different order than they were written.
Nothing here talks to a network.
"""

from __future__ import annotations

import hashlib
import os
import shutil


def _digest(path):
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


def _walk(root):
    out = {}
    for base, _, files in os.walk(root):
        for name in files:
            full = os.path.join(base, name)
            out[os.path.relpath(full, root)] = full
    return out


class FolderSync:
    def __init__(self, a: str, b: str):
        self.sides = (a, b)
        self.base = {}          # path -> digest both sides agreed on at the last run
        self.partial = {}       # path -> (side, digest) of a copy still arriving
        self.conflicts = 0
        self.copied = 0

    def _copy(self, src, dst, truncate=None):
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        if truncate is not None:
            with open(src, "rb") as f, open(dst, "wb") as g:
                g.write(f.read()[:truncate])
            return
        tmp = os.path.join(os.path.dirname(dst), ".syncthing." + os.path.basename(dst) + ".tmp")
        shutil.copy2(src, tmp)
        os.replace(tmp, dst)
        self.copied += 1

    def run(self, truncate=None, hold=()):
        """One pass in both directions. `truncate` maps a relative path to the byte count to expose;
        paths in `hold` wait for a later pass."""
        truncate = truncate or {}
        a_root, b_root = self.sides
        a_files, b_files = _walk(a_root), _walk(b_root)
        for rel in sorted(set(a_files) | set(b_files) | set(self.base)):
            if os.path.basename(rel).startswith(".syncthing.") or rel.replace(os.sep, "/") in hold:
                continue
            pa, pb = os.path.join(a_root, rel), os.path.join(b_root, rel)
            da = _digest(pa) if os.path.exists(pa) else None
            db = _digest(pb) if os.path.exists(pb) else None
            base = self.base.get(rel)
            if rel in self.partial:
                side, digest = self.partial.pop(rel)
                if side == 0 and da == digest:
                    da = base          # still the incomplete copy: not a local change
                elif side == 1 and db == digest:
                    db = base
            if da == db:
                if da is None:
                    self.base.pop(rel, None)
                else:
                    self.base[rel] = da
                continue
            changed_a, changed_b = da != base, db != base
            if changed_a and not changed_b:
                self._propagate(pa, pb, 1, da, rel, truncate)
            elif changed_b and not changed_a:
                self._propagate(pb, pa, 0, db, rel, truncate)
            elif da is None or db is None:
                # deleted on one side, changed on the other: the change wins
                src, dst = (pb, pa) if da is None else (pa, pb)
                self._copy(src, dst)
                self.base[rel] = da or db
            else:
                self.conflicts += 1
                newer_a = os.stat(pa).st_mtime_ns >= os.stat(pb).st_mtime_ns
                winner, loser = (pa, pb) if newer_a else (pb, pa)
                stem, ext = os.path.splitext(rel)
                conflict_rel = f"{stem}.sync-conflict-{self.conflicts}-{'b' if newer_a else 'a'}{ext}"
                for root in self.sides:
                    os.makedirs(os.path.dirname(os.path.join(root, conflict_rel)), exist_ok=True)
                with open(loser, "rb") as f:
                    lost = f.read()
                for root in self.sides:
                    with open(os.path.join(root, conflict_rel), "wb") as f:
                        f.write(lost)
                self._copy(winner, loser)
                self.base[rel] = _digest(winner)

    def _propagate(self, src, dst, dst_side, digest, rel, truncate):
        if digest is None:
            os.unlink(dst)
            self.base.pop(rel, None)
            return
        cut = truncate.get(rel.replace(os.sep, "/"))
        self._copy(src, dst, truncate=cut)
        if cut is None:
            self.base[rel] = digest
        else:           # not agreed yet: the next run finishes the copy
            self.partial[rel] = (dst_side, _digest(dst))
