#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Writes tests/golden/ebml/mkv_test<N>.mkvinfo-spans.txt from `mkvinfo -v -v -z` (WI-4.201, chapter 14 §14.4).

One line per element mkvinfo prints with a size: `E <offset> <size>`; `U <offset>` for an unknown-size element (mkvinfo prints
no size); `X <offset> <size>` for what mkvinfo calls an "Unknown element" or "invalid at this position" and everything
printed under it (its own error recovery of a damaged file: only test7 has any). `Frame` and `EBML void` lines are left out.
Usage: gen_ebml_goldens.py [--check] [--corpora DIR]   (DIR holds mkv_test<N>/test<N>.mkv; default $OVT_CORPORA_DIR)
The oracle is pinned to MKVToolNix 82.0 (tests/oracles/ORACLE_VERSIONS.md); another version is refused.
"""

import argparse
import os
import re
import subprocess
import sys
from pathlib import Path

VERSION = "82.0"
SIZED = re.compile(r"^[|+ ]*\+ (.*) at (\d+) size (\d+) data size (\d+)$")
UNSIZED = re.compile(r"^[|+ ]*\+ .* at (\d+) size is unknown$")
OUT = Path(__file__).resolve().parent.parent / "tests/golden/ebml"


def spans(text):
    out, junk = [], None
    for line in text.splitlines():
        level = line.find("+")
        sized = SIZED.match(line)
        if junk is not None and level > junk:
            if sized:
                out.append(f"X {sized[2]} {sized[3]}")
            continue
        junk = None
        if sized and sized[1].startswith(("(Unknown element", "(Known element, but")):
            junk = level
            out.append(f"X {sized[2]} {sized[3]}")
        elif sized and not sized[1].startswith(("Frame", "EBML void")):
            out.append(f"E {sized[2]} {sized[3]}")
        elif UNSIZED.match(line):
            out.append(f"U {UNSIZED.match(line)[1]}")
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true")
    ap.add_argument(
        "--corpora", default=os.environ.get("OVT_CORPORA_DIR", "build/corpora")
    )
    args = ap.parse_args()
    ver = subprocess.run(
        ["mkvinfo", "--version"], capture_output=True, text=True, check=True
    ).stdout
    if f"v{VERSION} " not in ver:
        sys.exit(f"mkvinfo {VERSION} required, found: {ver.strip()}")
    bad = 0
    for n in range(1, 9):
        src = Path(args.corpora) / f"mkv_test{n}" / f"test{n}.mkv"
        run = subprocess.run(
            ["mkvinfo", "-v", "-v", "-z", str(src)],
            capture_output=True,
            text=True,
            check=False,
        )  # exit 1 = warnings
        body = (
            f"# oracle: mkvinfo v{VERSION} -v -v -z; corpus mkv_test{n}\n"
            + "\n".join(spans(run.stdout))
            + "\n"
        )
        path = OUT / f"mkv_test{n}.mkvinfo-spans.txt"
        if args.check:
            bad += path.read_text() != body
        else:
            path.write_text(body)
    sys.exit(1 if bad else 0)


main()
