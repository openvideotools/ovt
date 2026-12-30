#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Compare the goldens gen_h26x.py wrote with the committed ones (goldens-h26x.yml, #1916).

The generated h26x-index.json must equal the committed one, and every golden file it names (plus the EPB golden)
must be byte-identical to the committed file; a committed golden of a gen_h26x.py kind that no index row names fails
too. With ``--manifest`` only the ids tagged ``fast`` are compared (rows and ``skipped_entries``): goldens-h26x.yml
fetches only those, so the generator never writes the others. An id in ``EXPECTED`` may differ (its row and the goldens
only it names), and must: once it matches, remove it. With ``--print`` the files that differ or are new are written to
stdout as ``== <path> <size> <sha256>``, base64 lines and ``== end``, so they can be committed by hand when the artifact
cannot be fetched.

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
# Ids whose generated row and goldens are known not to be committed yet, each with the issue that commits them.
EXPECTED = {
    "syn_h264_lazy_10100": "#1954: committed once its manifest entry has files and a sha256",
}


def golden_files(index: dict, ids: set[str] | None = None) -> list[str]:
    files = {
        g["file"]
        for i, e in index.get("entries", {}).items()
        if ids is None or i in ids
        for g in e.get("goldens", {}).values()
    }
    return sorted(files)


def fast_ids(manifest: Path) -> set[str]:
    entries = json.loads(manifest.read_text(encoding="utf-8"))["entries"]
    return {e["id"] for e in entries if "fast" in e.get("tags", [])}


def scoped(table: dict, scope: set[str] | None) -> dict:
    return {k: v for k, v in table.items() if scope is None or k in scope}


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


def compare(
    committed: Path, generated: Path, scope: set[str] | None = None
) -> tuple[list[str], list[str], list[str], list[str]]:
    """(index ids that differ, golden files that differ, golden files that are new, EXPECTED ids that now match).

    Only ids in ``scope`` count (all when it is None); differences of an ``EXPECTED`` id are left out.
    """
    gen = json.loads((generated / INDEX).read_text(encoding="utf-8"))
    com = json.loads((committed / INDEX).read_text(encoding="utf-8"))
    gen_rows, com_rows = scoped(gen.get("entries", {}), scope), scoped(com.get("entries", {}), scope)
    ids = sorted(set(gen_rows) | set(com_rows))
    differing = {i for i in ids if gen_rows.get(i) != com_rows.get(i)}
    bad_ids = sorted(differing - set(EXPECTED))
    if scoped(gen.get("skipped_entries", {}), scope) != scoped(com.get("skipped_entries", {}), scope):
        bad_ids.append("(skipped_entries)")
    expected_only = set(golden_files(gen, set(EXPECTED))) - set(golden_files(gen, set(gen_rows) - set(EXPECTED)))
    differ: list[str] = []
    new: list[str] = []
    names = golden_files(gen, set(gen_rows)) + ([EPB] if (generated / EPB).is_file() else [])
    for name in sorted(set(names) - expected_only):
        c = committed / name
        if not c.is_file():
            new.append(name)
        elif c.read_bytes() != (generated / name).read_bytes():
            differ.append(name)
    stale = sorted(i for i in EXPECTED if i in gen_rows and i not in differing)
    return bad_ids, differ, new, stale


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--committed", type=Path, required=True, help="tests/golden")
    ap.add_argument("--generated", type=Path, required=True, help="the --out directory of gen_h26x.py")
    ap.add_argument("--manifest", type=Path, help="tests/corpora/manifest.json: compare only the ids tagged fast")
    ap.add_argument("--print", action="store_true", help="print the rows and files that differ or are new")
    args = ap.parse_args(argv)
    scope = fast_ids(args.manifest) if args.manifest else None
    bad_ids, differ, new, stale = compare(args.committed, args.generated, scope)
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
        ("EXPECTED ids now match the generator (remove them from EXPECTED)", stale),
    ):
        if items:
            print(f"{len(items)} {label}: {' '.join(items)}", file=sys.stderr)
    for corpus_id, why in sorted(EXPECTED.items()):
        print(f"expected difference: {corpus_id} ({why})", file=sys.stderr)
    return 1 if bad_ids or differ or new or unnamed or stale else 0


if __name__ == "__main__":
    sys.exit(main())
