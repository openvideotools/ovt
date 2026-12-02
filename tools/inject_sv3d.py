#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Write spherical-video metadata into an MP4 (§14.3.3 recipe 79; WI-4.214b AT4, #959).

    inject_sv3d.py in.mp4 out.mp4

Appends ``st3d`` (``stereo_mode`` 0, mono) and ``sv3d`` (``svhd``, ``proj`` with ``prhd`` yaw/pitch/roll 0 and an
``equi`` box with fixed ``projection_bounds``) to the first ``avc1``/``avc3``/``hvc1``/``hev1``/``av01`` sample entry,
per the Google Spatial Media specification v2, grows the enclosing ``moov/trak/mdia/minf/stbl/stsd`` sizes, and
shifts every ``stco``/``co64`` chunk offset that lies behind the insertion point. The output is byte-identical on every
run. The values written are printed as JSON on stdout (the AT4 oracle). Exit 0 ok, 2 bad input.
"""

from __future__ import annotations

import argparse
import json
import struct
import sys
from pathlib import Path

PATH = (b"moov", b"trak", b"mdia", b"minf", b"stbl", b"stsd")
ENTRIES = {b"avc1", b"avc3", b"hvc1", b"hev1", b"av01"}
VISUAL_HEADER = 78  # bytes of VisualSampleEntry before the child boxes
METADATA_SOURCE = b"OVT inject_sv3d"
# Fractions of the full range in 0.32 fixed point: distinct per side so a swapped field shows.
BOUNDS = {"top": 0x10000000, "bottom": 0x20000000, "left": 0x08000000, "right": 0x18000000}


class BadInput(Exception):
    pass


def box(fourcc: bytes, payload: bytes) -> bytes:
    return struct.pack(">I4s", 8 + len(payload), fourcc) + payload


def full(fourcc: bytes, payload: bytes) -> bytes:
    return box(fourcc, b"\0\0\0\0" + payload)


def sv3d_boxes() -> bytes:
    st3d = full(b"st3d", b"\0")
    svhd = full(b"svhd", METADATA_SOURCE + b"\0")
    prhd = full(b"prhd", struct.pack(">iii", 0, 0, 0))
    equi = full(b"equi", struct.pack(">IIII", BOUNDS["top"], BOUNDS["bottom"], BOUNDS["left"], BOUNDS["right"]))
    return st3d + box(b"sv3d", svhd + box(b"proj", prhd + equi))


def children(data: bytes, start: int, end: int) -> list[tuple[int, int, bytes]]:
    out = []
    pos = start
    while pos < end:
        if end - pos < 8:
            raise BadInput("truncated box header")
        size, fourcc = struct.unpack_from(">I4s", data, pos)
        if size == 1:
            size = struct.unpack_from(">Q", data, pos + 8)[0]
        elif size == 0:
            size = end - pos
        if size < 8 or pos + size > end:
            raise BadInput(f"bad box size at {pos}")
        out.append((pos, size, fourcc))
        pos += size
    return out


def inject(data: bytes) -> bytes:
    # Walk moov/trak/mdia/minf/stbl/stsd to the first matching sample entry; remember each ancestor's header position.
    chain: list[int] = []
    start, end = 0, len(data)
    moov_pos = -1
    for name in PATH:
        found = None
        for pos, size, cc in children(data, start, end):
            if cc == name:
                # the first video track: skip tracks whose handler is not `vide` by trying them in order
                found = (pos, size)
                if name != b"trak" or is_video(data, pos, size):
                    break
                found = None
        if found is None:
            raise BadInput(f"no {name.decode()} box on the way to a video sample entry")
        pos, size = found
        chain.append(pos)
        if name == b"moov":
            moov_pos = pos
        start = pos + 8 + (8 if name == b"stsd" else 0)
        end = pos + size
    entry = next(((p, s) for p, s, cc in children(data, start, end) if cc in ENTRIES), None)
    if entry is None:
        raise BadInput("no video sample entry in stsd")
    epos, esize = entry
    extra = sv3d_boxes()
    insert_at = epos + esize
    if any(cc in (b"st3d", b"sv3d") for _, _, cc in children(data, epos + 8 + VISUAL_HEADER, insert_at)):
        raise BadInput("the sample entry already carries st3d or sv3d")
    out = bytearray(data[:insert_at] + extra + data[insert_at:])
    for pos in [epos] + chain:
        size = struct.unpack_from(">I", out, pos)[0]
        if size == 1:
            raise BadInput("64-bit box sizes on the path are not supported")
        struct.pack_into(">I", out, pos, size + len(extra))
    shift_chunk_offsets(out, moov_pos, insert_at, len(extra))
    return bytes(out)


def is_video(data: bytes, trak_pos: int, trak_size: int) -> bool:
    """True when the track's ``mdia/hdlr`` has handler type ``vide``."""
    for mpos, msize, mcc in children(data, trak_pos + 8, trak_pos + trak_size):
        if mcc != b"mdia":
            continue
        for hpos, hsize, hcc in children(data, mpos + 8, mpos + msize):
            # hdlr: size, type, version/flags (4), pre_defined (4), handler_type (4)
            if hcc == b"hdlr" and hsize >= 20:
                return data[hpos + 16 : hpos + 20] == b"vide"
    return False


def shift_chunk_offsets(out: bytearray, moov_pos: int, insert_at: int, delta: int) -> None:
    """Offsets that pointed behind the insertion point move by ``delta`` (the media data sits after ``moov``)."""
    moov_size = struct.unpack_from(">I", out, moov_pos)[0]

    def walk(start: int, end: int) -> None:
        for pos, size, cc in children(bytes(out), start, end):
            if cc in (b"trak", b"mdia", b"minf", b"stbl"):
                walk(pos + 8, pos + size)
            elif cc in (b"stco", b"co64"):
                count = struct.unpack_from(">I", out, pos + 12)[0]
                width, fmt = (4, ">I") if cc == b"stco" else (8, ">Q")
                for i in range(count):
                    at = pos + 16 + i * width
                    value = struct.unpack_from(fmt, out, at)[0]
                    if value >= insert_at:
                        struct.pack_into(fmt, out, at, value + delta)

    walk(moov_pos + 8, moov_pos + moov_size)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("input", type=Path)
    ap.add_argument("output", type=Path)
    args = ap.parse_args(argv)
    try:
        out = inject(args.input.read_bytes())
    except (BadInput, OSError, struct.error) as err:
        print(f"inject_sv3d: {err}", file=sys.stderr)
        return 2
    args.output.write_bytes(out)
    print(json.dumps({"stereo_mode": 0, "metadata_source": METADATA_SOURCE.decode(), "yaw": 0, "pitch": 0, "roll": 0,
                      "projection_bounds": BOUNDS}, sort_keys=True))  # fmt: skip
    return 0


if __name__ == "__main__":
    sys.exit(main())
