#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Compare the goldens gen_h26x.py wrote with the committed ones (goldens-h26x.yml, #1916).

The generated h26x-index.json must equal the committed one, and every golden file it names (plus the EPB golden)
must be byte-identical to the committed file; a committed golden of a gen_h26x.py kind that no index row names fails
too. With ``--print`` the files that differ or are new are written to
stdout as ``== <path> <size> <sha256>``, base64 lines and ``== end``, so they can be committed by hand when the artifact cannot be fetched.

Exit 0 when everything matches, 1 when anything differs.
"""

from __future__ import annotations

import argparse
import base64
import hashlib
import json
import sys
from pathlib import Path

INDEX = "h26x-index.json"
EPB = "epb/syn_h264_epb_dense.json"
# The file suffixes gen_h26x.py writes (GOLDEN_SUFFIX); other goldens in h264/ and h265/ come from other generators.
CHUNK = 4096  # base64 characters per printed line
SUFFIXES = ("trace_headers", "gstparse", "jm-trace", "ffmpeg-mvs", "hm-grid")


def golden_files(index: dict) -> list[str]:
    files = {g["file"] for e in index.get("entries", {}).values() for g in e.get("goldens", {}).values()}
    return sorted(files)


def orphans(committed: Path, index: dict) -> list[str]:
    """Committed files of a gen_h26x.py kind that no row of ``index`` names."""
    named = set(golden_files(index))
    found = {
        f"{codec}/{f.name}"
        for codec in ("h264", "h265")
        for suffix in SUFFIXES
        for f in (committed / codec).glob(f"*.{suffix}.json.gz")
    }
    return sorted(found - named)


def compare(committed: Path, generated: Path) -> tuple[list[str], list[str], list[str]]:
    """(index ids that differ, golden files that differ, golden files that are new)."""
    gen = json.loads((generated / INDEX).read_text(encoding="utf-8"))
    com = json.loads((committed / INDEX).read_text(encoding="utf-8"))
    ids = sorted(set(gen.get("entries", {})) | set(com.get("entries", {})))
    bad_ids = [i for i in ids if gen.get("entries", {}).get(i) != com.get("entries", {}).get(i)]
    if gen.get("skipped_entries") != com.get("skipped_entries"):
        bad_ids.append("(skipped_entries)")
    differ: list[str] = []
    new: list[str] = []
    names = golden_files(gen) + ([EPB] if (generated / EPB).is_file() else [])
    for name in names:
        c = committed / name
        if not c.is_file():
            new.append(name)
        elif c.read_bytes() != (generated / name).read_bytes():
            differ.append(name)
    return bad_ids, differ, new


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--committed", type=Path, required=True, help="tests/golden")
    ap.add_argument("--generated", type=Path, required=True, help="the --out directory of gen_h26x.py")
    ap.add_argument("--print", action="store_true", help="print the rows and files that differ or are new")
    args = ap.parse_args(argv)
    bad_ids, differ, new = compare(args.committed, args.generated)
    unnamed = orphans(args.committed, json.loads((args.committed / INDEX).read_text(encoding="utf-8")))
    if args.print and bad_ids:
        gen = json.loads((args.generated / INDEX).read_text(encoding="utf-8"))
        rows = {i: gen.get("entries", {}).get(i) for i in bad_ids if not i.startswith("(")}
        if "(skipped_entries)" in bad_ids:
            rows["(skipped_entries)"] = gen.get("skipped_entries")
        print("== generated index rows that differ")
        print(json.dumps(rows, indent=1, sort_keys=True))
    if args.print:
        for name in differ + new:
            data = (args.generated / name).read_bytes()
            text = base64.b64encode(data).decode()
            # The Actions log cuts long lines: print the base64 in short lines, with the hash to check the decoded file.
            print(f"== {name} {len(data)} {hashlib.sha256(data).hexdigest()}")
            for i in range(0, len(text), CHUNK):
                print(text[i : i + CHUNK])
            print("== end")
    for label, items in (
        ("index rows differ", bad_ids),
        ("goldens differ", differ),
        ("goldens are new", new),
        ("committed goldens no index row names", unnamed),
    ):
        if items:
            print(f"{len(items)} {label}: {' '.join(items)}", file=sys.stderr)
    return 1 if bad_ids or differ or new or unnamed else 0


if __name__ == "__main__":
    sys.exit(main())
