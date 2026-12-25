# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Writes hdr10_boxes.mp4: hdr_pq.mp4 with `mdcv` and `clli` boxes in its hvc1 sample entry.

The box values are the ones x265 wrote into the mastering display and content light level SEIs of hdr_pq.mp4
(master-display G(13250,34500)B(7500,3000)R(34000,16000)WP(15635,16450)L(10000000,1), max-cll 1000,400), as recipe 10
of chapter 14 section 14.3.3 has MP4Box write them for syn_h265_main10_pq_hdr.mp4 (tests/corpora/synthetic/
hdr10_recipe10.xml). FFmpeg's mux writes only `colr`, and MP4Box is not a build dependency, so this script adds the
two boxes after `colr` and grows the sizes of the boxes that contain them. `moov` follows `mdat` in hdr_pq.mp4, so no
chunk offset moves. The result has the mastering display volume both in the container and in the bitstream, the small
in-tree stand-in of syn_h265_main10_pq_hdr.mp4 for the PR lane of WI-1.576 script 5 (app/tests/scripts/
test_hdr_panel.py). make_hdr_fixtures.sh runs it:

    python3 -I add_hdr_boxes.py hdr_pq.mp4 hdr10_boxes.mp4
"""

from __future__ import annotations

import struct
import sys
from pathlib import Path

# Primaries in SEI order (G, B, R), 0.00002 units; white point; luminance in 0.0001 cd/m2 (max, min).
MDCV = struct.pack(">6H2H2I", 13250, 34500, 7500, 3000, 34000, 16000, 15635, 16450, 10000000, 1)
CLLI = struct.pack(">2H", 1000, 400)
# The boxes on the way from the file to the sample entry, and the bytes before the first child of each.
PATH = [(b"moov", 0), (b"trak", 0), (b"mdia", 0), (b"minf", 0), (b"stbl", 0), (b"stsd", 8), (b"hvc1", 78)]


def box(kind: bytes, payload: bytes) -> bytes:
    return struct.pack(">I4s", 8 + len(payload), kind) + payload


def children(data: bytearray, start: int, end: int) -> list[tuple[int, int, bytes]]:
    out = []
    pos = start
    while pos + 8 <= end:
        size, kind = struct.unpack_from(">I4s", data, pos)
        if size < 8 or pos + size > end:
            raise ValueError(f"bad box at {pos}")
        out.append((pos, size, kind))
        pos += size
    return out


def main(src: Path, dst: Path) -> int:
    data = bytearray(src.read_bytes())
    parents: list[int] = []  # offsets of the boxes whose size field grows
    start, end = 0, len(data)
    for kind, skip in PATH:
        found = [c for c in children(data, start, end) if c[2] == kind]
        if not found:
            raise ValueError(f"no {kind.decode()} box")
        pos, size, _ = found[0]
        parents.append(pos)
        start, end = pos + 8 + skip, pos + size
    entry = children(data, start, end)
    if any(k in (b"mdcv", b"clli") for _, _, k in entry):
        raise ValueError("the sample entry already has mdcv or clli")
    colr = [c for c in entry if c[2] == b"colr"]
    if not colr:
        raise ValueError("no colr box in the sample entry")
    at = colr[0][0] + colr[0][1]
    extra = box(b"mdcv", MDCV) + box(b"clli", CLLI)
    data[at:at] = extra
    for pos in parents:
        (size,) = struct.unpack_from(">I", data, pos)
        struct.pack_into(">I", data, pos, size + len(extra))
    dst.write_bytes(bytes(data))
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit("usage: add_hdr_boxes.py <hdr_pq.mp4> <out.mp4>")
    sys.exit(main(Path(sys.argv[1]), Path(sys.argv[2])))
