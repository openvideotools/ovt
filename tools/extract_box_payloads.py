#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Seed corpora of the per-box ISOBMFF decoder fuzz targets (chapter 08 §8.9.4, chapter 14 §14.7.2; WI-1.238).

    extract_box_payloads.py [--out core/tests/fuzz/corpus] [--check]
        Split the committed seeds of the multiplexed target (corpus/isobmff_box_decoders/, byte 0 = case row) into
        corpus/box_<name>/<seed file>, one directory per generated target of tools/gen_fuzz_targets.py with the selector
        byte removed. Byte-identical on every run; --check writes nothing and exits 1 when the corpora differ.

    extract_box_payloads.py FILE... --out DIR [--max-per-box 4] [--max-bytes 65536]
        Walk the ISOBMFF files, and write the payload of every box that has a case row (the box types of
        core/tests/fuzz/fuzz_box_cases.inc) to DIR/box_<name>/<sha1>.bin in the input layout of fuzz_box_decoder.h:
        version, flags[3], context bits (track handler from the sample entry type), payload. For merging into a local
        or CI-cache corpus. A seed committed to the repository MUST be OVT-generated or cut from a file whose licence
        allows redistribution, never from the ITU-T / AOM conformance vectors (chapter 14 §14.7.2, #742).

Sample entries are walked past their fixed header (78 bytes visual, 28 audio) to reach their child boxes; boxes the walker
cannot place (a `uuid` box, a decoder whose context this tool does not model) are skipped. Run with `python -I`; the
standard library only.
"""

from __future__ import annotations

import argparse
import hashlib
import importlib.util
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FUZZ = ROOT / "core/tests/fuzz"

# Container boxes whose payload is a plain box list; (name -> bytes before the first child).
CONTAINERS = {
    b"moov": 0, b"trak": 0, b"mdia": 0, b"minf": 0, b"stbl": 0, b"dinf": 0, b"edts": 0, b"mvex": 0, b"moof": 0,
    b"traf": 0, b"sinf": 0, b"schi": 0, b"udta": 0, b"tref": 0, b"trgr": 0, b"meta": 4, b"stsd": 8, b"dref": 8,
}  # fmt: skip
VISUAL = {
    b"avc1",
    b"avc3",
    b"hvc1",
    b"hev1",
    b"av01",
    b"vp09",
    b"encv",
    b"dvh1",
    b"dvhe",
    b"dav1",
}
AUDIO = {b"mp4a", b"enca", b"Opus", b"ac-3", b"ec-3", b"fLaC"}
HANDLER_BITS = {"visual": 1, "audio": 2}


def load_gen():
    spec = importlib.util.spec_from_file_location("gen_fuzz_targets", ROOT / "tools/gen_fuzz_targets.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def split_multiplexed(gen, out: Path) -> dict[Path, bytes]:
    cases = gen.read_cases()
    result: dict[Path, bytes] = {}
    for seed in sorted((FUZZ / "corpus/isobmff_box_decoders").glob("*.bin")):
        raw = seed.read_bytes()
        if len(raw) < 1:
            continue
        case = cases[raw[0] % len(cases)]
        result[out / f"box_{case.name}" / seed.name] = raw[1:]
    return result


def boxes(data: bytes, start: int, end: int):
    """Yield (type, payload_start, payload_end) of the boxes in data[start:end]."""
    pos = start
    while pos + 8 <= end:
        size, typ = struct.unpack_from(">I4s", data, pos)
        header = 8
        if size == 1 and pos + 16 <= end:
            size = struct.unpack_from(">Q", data, pos + 8)[0]
            header = 16
        elif size == 0:
            size = end - pos
        if size < header or pos + size > end:
            return
        yield typ, pos + header, pos + size
        pos += size


def walk(data: bytes, start: int, end: int, chain: list[bytes], handler: str):
    for typ, ps, pe in boxes(data, start, end):
        yield typ, chain, handler, ps, pe
        if typ in CONTAINERS:
            yield from walk(data, ps + CONTAINERS[typ], pe, chain + [typ], handler)
        elif chain and chain[-1] == b"stsd" and (typ in VISUAL or typ in AUDIO):
            skip = 78 if typ in VISUAL else 28
            yield from walk(
                data,
                ps + skip,
                pe,
                chain + [typ],
                "visual" if typ in VISUAL else "audio",
            )


def row_for(cases, typ: bytes, chain: list[bytes]):
    name = typ.decode("latin-1")
    parent = chain[-1].decode("latin-1") if chain else ""
    outer = chain[-2].decode("latin-1") if len(chain) > 1 else ""
    for c in cases:
        if c.fourcc == name and c.parent == parent and c.outer in ("", outer):
            return c
    return None


def extract_files(gen, files: list[str], out: Path, per_box: int, max_bytes: int) -> int:
    cases = gen.read_cases()
    counts: dict[str, int] = {}
    written = 0
    for f in files:
        data = Path(f).read_bytes()
        for typ, chain, handler, ps, pe in walk(data, 0, len(data), [], ""):
            case = row_for(cases, typ, chain)
            if case is None or counts.get(case.name, 0) >= per_box:
                continue
            payload = data[ps:pe]
            if case.fullbox:
                if len(payload) < 4:
                    continue
                prefix = payload[:4]
                payload = payload[4:]
            else:
                prefix = b"\0\0\0\0"
            ctx = HANDLER_BITS.get(handler, 0) << 2
            seed = prefix + bytes([ctx]) + payload
            if len(seed) > max_bytes:
                continue
            path = out / f"box_{case.name}" / (hashlib.sha1(seed).hexdigest()[:12] + ".bin")
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(seed)
            counts[case.name] = counts.get(case.name, 0) + 1
            written += 1
    print(f"extract_box_payloads: {written} seeds for {len(counts)} boxes in {out}")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument(
        "files",
        nargs="*",
        help="ISOBMFF files to extract from (default: split the committed seeds)",
    )
    ap.add_argument("--out", type=Path, default=FUZZ / "corpus")
    ap.add_argument(
        "--check",
        action="store_true",
        help="split mode: write nothing, exit 1 when the corpora differ",
    )
    ap.add_argument("--max-per-box", type=int, default=4)
    ap.add_argument("--max-bytes", type=int, default=65536)
    args = ap.parse_args()
    gen = load_gen()
    if args.files:
        return extract_files(gen, args.files, args.out, args.max_per_box, args.max_bytes)
    wanted = split_multiplexed(gen, args.out)
    have = {p: p.read_bytes() for d in args.out.glob("box_*") for p in d.glob("*.bin")}
    stale = sorted(p for p in wanted if have.get(p) != wanted[p]) + sorted(p for p in have if p not in wanted)
    if args.check:
        for p in stale:
            print(f"extract_box_payloads: {p.relative_to(ROOT)} is stale", file=sys.stderr)
        return 1 if stale else 0
    for p in stale:
        if p in wanted:
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(wanted[p])
        else:
            p.unlink()
    print(
        f"extract_box_payloads: {len(wanted)} seeds for {len({p.parent for p in wanted})} targets, {len(stale)} changed"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
