#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Shrink an ISOBMFF file into a fuzz seed: drop the ``mdat`` payloads, keep the structure (chapter 14 §14.6).

    mp4_shrink.py [--keep N] [--max-bytes N] -o OUT_DIR INPUT...

The fuzz seed corpus of ``fuzz_container_isobmff`` (WI-1.571c) is made of real files whose box structure the reader
must walk, but whose media bytes it never needs. This tool walks the top level of each input and copies every box
verbatim except ``mdat``, whose payload is cut to its first ``--keep`` bytes (default 0) and whose size field is
rewritten to match. The header form is kept: a 32-bit size stays 32-bit, a ``largesize`` box keeps its 16-byte header,
and a box of size 0 ("to the end of the file") keeps size 0. Sample offsets, ``trun`` data offsets and ``iloc`` extents
then point past the end of the file, which is one more thing the reader has to survive.

Bytes the walk cannot read as a box (a size below the header, a box running past the end of the file, stray trailing
bytes) are copied as they are, so a broken fixture stays broken in the same way. When the result is larger than
``--max-bytes`` (default 64 KiB, the §14.6 seed bound) it is cut after the last whole top-level box that fits, or at
``--max-bytes`` when even the first box is larger.

Output names are ``<input stem>.mp4`` in OUT_DIR; an input whose shrunk bytes equal an earlier input's is skipped. The
tool is deterministic: the same inputs give the same bytes.

Licence gate (§14.7.2: a committed seed MUST be OVT-generated or cut from a corpus entry whose licence allows
redistribution): the tool refuses an input that ``tests/corpora/manifest.json`` (``--manifest``) marks
``"redistributable": false``, matched by its SHA-256 (``sha256`` or ``sha256_post``) or by a path component equal to
the entry id (the layout of the corpus cache, ``<cache>/<id>/<file>``). ``--allow-non-redistributable`` lifts that, for
seeds that are never committed (the nightly corpus cache).

The committed seeds (``core/tests/fuzz/corpus/container_isobmff/``) were made with ``--keep 256`` (enough sample bytes
for the ``Deep`` checks and the HDR probe) from ``tests/corpora/synthetic/isobmff-broken/*.mp4`` only, the
OVT-generated fixtures of ``tools/make_broken.py``, then minimised by coverage with the libFuzzer build::

    ovt_fuzz_container_isobmff -merge=1 -use_counters=0 SEEDS_DIR SHRUNK_DIR

and renamed back to the shrunk file names.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import struct
import sys
from pathlib import Path

DEFAULT_MAX_BYTES = 64 * 1024
DEFAULT_MANIFEST = Path(__file__).resolve().parents[1] / "tests" / "corpora" / "manifest.json"


def _top_level(data: bytes) -> list[tuple[int, int, int, bytes]]:
    """(offset, header length, box length, type) of each top-level box; a tail the walk cannot read is one entry
    with type b'' that runs to the end of the input."""
    boxes: list[tuple[int, int, int, bytes]] = []
    pos = 0
    end = len(data)
    while pos < end:
        if end - pos < 8:
            boxes.append((pos, 0, end - pos, b""))
            break
        size, btype = struct.unpack_from(">I4s", data, pos)
        header = 8
        if size == 1:
            if end - pos < 16:
                boxes.append((pos, 0, end - pos, b""))
                break
            size = struct.unpack_from(">Q", data, pos + 8)[0]
            header = 16
        elif size == 0:
            size = end - pos
        if size < header or size > end - pos:
            boxes.append((pos, 0, end - pos, b""))
            break
        boxes.append((pos, header, size, btype))
        pos += size
    return boxes


def shrink(data: bytes, keep: int = 0, max_bytes: int = DEFAULT_MAX_BYTES) -> bytes:
    """The shrunk copy of `data` (see the module docstring)."""
    parts: list[bytes] = []
    total = 0
    for pos, header, size, btype in _top_level(data):
        if btype == b"mdat":
            payload = data[pos + header : pos + header + min(keep, size - header)]
            raw_size = struct.unpack_from(">I", data, pos)[0]
            if raw_size == 0:
                part = data[pos : pos + 8] + payload
            elif raw_size == 1:
                part = struct.pack(">I4sQ", 1, btype, 16 + len(payload)) + payload
            else:
                part = struct.pack(">I4s", 8 + len(payload), btype) + payload
        else:
            part = data[pos : pos + size]
        if total + len(part) > max_bytes:
            if not parts:
                parts.append(part[:max_bytes])
            break
        parts.append(part)
        total += len(part)
    return b"".join(parts)


def non_redistributable(manifest: Path) -> tuple[set[str], set[str]]:
    """(entry ids, SHA-256 digests) of the manifest entries marked ``"redistributable": false``."""
    ids: set[str] = set()
    digests: set[str] = set()
    for entry in json.loads(manifest.read_text("utf-8"))["entries"]:
        if entry.get("redistributable") is False:
            ids.add(entry["id"])
            digests.update(entry[k] for k in ("sha256", "sha256_post") if entry.get(k))
    return ids, digests


def refusal(path: Path, data: bytes, ids: set[str], digests: set[str]) -> str | None:
    """Why `path` may not become a committed seed, or None."""
    hit = next((part for part in path.resolve().parts if part in ids), None)
    if hit is not None:
        return f"it is in the corpus entry {hit}, which is not redistributable"
    if hashlib.sha256(data).hexdigest() in digests:
        return "its SHA-256 is a corpus entry that is not redistributable"
    return None


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("inputs", nargs="+", type=Path)
    ap.add_argument("-o", "--out", type=Path, required=True, help="output directory")
    ap.add_argument("--keep", type=int, default=0, help="mdat payload bytes to keep (default 0)")
    ap.add_argument("--max-bytes", type=int, default=DEFAULT_MAX_BYTES, help="seed size bound (default 65536)")
    ap.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST, help="corpus manifest (licence gate)")
    ap.add_argument(
        "--allow-non-redistributable",
        action="store_true",
        help=(
            "accept inputs the manifest marks not redistributable; for the non-committed nightly corpus cache only: "
            "never add the output to core/tests/fuzz/corpus/ (test_mp4_shrink checks every committed seed)"
        ),
    )
    args = ap.parse_args(argv)
    if args.keep < 0 or args.max_bytes < 8:
        ap.error("--keep must be >= 0 and --max-bytes >= 8")
    ids, digests = (set(), set()) if args.allow_non_redistributable else non_redistributable(args.manifest)
    inputs = [(path, path.read_bytes()) for path in args.inputs]
    refused = [(path, why) for path, data in inputs if (why := refusal(path, data, ids, digests)) is not None]
    for path, why in refused:
        print(f"{path}: refused, {why} (chapter 14 §14.7.2)", file=sys.stderr)
    if refused:
        return 1
    args.out.mkdir(parents=True, exist_ok=True)
    seen: set[bytes] = set()
    names: set[str] = set()
    for path, data in inputs:
        out = shrink(data, args.keep, args.max_bytes)
        if out in seen:
            print(f"{path}: same bytes as an earlier input, skipped", file=sys.stderr)
            continue
        if path.stem in names:
            print(f"{path}: a different input already wrote {path.stem}.mp4", file=sys.stderr)
            return 1
        seen.add(out)
        names.add(path.stem)
        (args.out / f"{path.stem}.mp4").write_bytes(out)
        print(f"{path} -> {path.stem}.mp4 ({len(out)} bytes)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
