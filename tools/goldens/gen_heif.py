#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""MP4Box -diso goldens of the `fast` HEIF corpus files (chapter 08 WI-1.214 acceptance test 1).

    python -I tools/goldens/gen_heif.py [--cache-dir D] [--out tests/golden/heif] [ID ...]

gen_isobmff.py only covers `isobmff` entries; this runs its `mp4box-diso` step on the `heif` ones. Run it in the oracle
image with the corpus fetched (`tools/fetch_corpora.py --sources heif`).
"""

from __future__ import annotations

import argparse
import json
import os
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import gen_isobmff as gen  # noqa: E402

ROOT = gen.ROOT


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("ids", nargs="*", help="corpus ids (default: every fast heif entry)")
    ap.add_argument("--manifest", default=str(ROOT / "tests" / "corpora" / "manifest.json"))
    ap.add_argument("--cache-dir", default=os.environ.get("OVT_CORPUS_CACHE", str(ROOT / ".corpus-cache")))
    ap.add_argument("--out", default=str(ROOT / "tests" / "golden" / "heif"))
    args = ap.parse_args(argv)
    manifest = json.loads(Path(args.manifest).read_text(encoding="utf-8"))
    wanted = [
        e
        for e in manifest["entries"]
        if "heif" in e.get("containers", []) and "fast" in e.get("tags", []) and (not args.ids or e["id"] in args.ids)
    ]
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    done = 0
    for entry in wanted:
        src = gen.corpus_file(Path(args.cache_dir), entry)
        if src is None:
            print(f"skip {entry['id']}: not in the corpus cache", file=sys.stderr)
            continue
        with tempfile.TemporaryDirectory() as tmp:
            raw = Path(tmp) / "diso.xml"
            gen.run(["MP4Box", "-diso", "-std", str(src)], stdout_to=raw)
            gen.write(out / f"{entry['id']}.mp4box-diso.json", gen.normalise("mp4box_diso", raw))
        print(f"ok   {entry['id']}")
        done += 1
    return 0 if done else 2


if __name__ == "__main__":
    sys.exit(main())
