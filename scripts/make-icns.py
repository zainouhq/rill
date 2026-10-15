#!/usr/bin/env python3
# Regenerates data/macos/rill.icns from data/rill.svg (needs rsvg-convert):
#   scripts/make-icns.py data/rill.svg data/macos/rill.icns "$(mktemp -d)"
# Modern macOS reads PNG payloads for these icon types.
import struct, subprocess, sys, pathlib
svg, out, tmp = sys.argv[1], sys.argv[2], pathlib.Path(sys.argv[3])
entries = [("icp4", 16), ("icp5", 32), ("icp6", 64), ("ic07", 128), ("ic08", 256), ("ic09", 512), ("ic10", 1024),
           ("ic11", 32), ("ic12", 64), ("ic13", 256), ("ic14", 512)]
chunks = b""
for kind, size in entries:
    png = tmp / f"{size}.png"
    if not png.exists():
        subprocess.run(["rsvg-convert", "-w", str(size), "-h", str(size), "-o", str(png), svg], check=True)
    data = png.read_bytes()
    chunks += kind.encode() + struct.pack(">I", 8 + len(data)) + data
open(out, "wb").write(b"icns" + struct.pack(">I", 8 + len(chunks)) + chunks)
