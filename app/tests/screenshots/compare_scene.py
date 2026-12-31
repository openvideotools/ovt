#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""One screenshot test of chapter 14 section 14.10.2 (WI-1.576 part c): render a scene, compare it with its reference.

    compare_scene.py --harness <ovt_studio_screenshots> --scene <name> --theme light|dark
                     --references <dir> --out <dir>

The render goes to ``<out>/<scene>_<theme>.png``; on a mismatch ``<out>/<scene>_<theme>.diff.png`` is written too, so
the CI job can upload both. A missing reference fails: a new scene's first render is looked at and committed by hand,
never taken as its own reference. Exit 0 = match, 1 = mismatch, missing reference or render failure.
"""

from __future__ import annotations

import argparse
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]


HARNESS_TIMEOUT_S = 90
SKIPPED = 4  # the harness's kExitSkipped; CTest SKIP_RETURN_CODE of the overlay scenes


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--harness", required=True, type=Path)
    ap.add_argument("--scene", required=True)
    ap.add_argument("--theme", required=True, choices=("light", "dark"))
    ap.add_argument("--references", required=True, type=Path)
    ap.add_argument("--out", required=True, type=Path)
    args = ap.parse_args()

    name = f"{args.scene}_{args.theme}"
    render = args.out / f"{name}.png"
    render.unlink(missing_ok=True)
    try:
        # Below the CTest TIMEOUT (120 s), so a hung render reports here, by name, instead of as a bare CTest timeout.
        harness = subprocess.run(
            [str(args.harness), "--scene", args.scene, "--theme", args.theme, "--out", str(args.out)],
            check=False,
            timeout=HARNESS_TIMEOUT_S,
        )
    except subprocess.TimeoutExpired:
        print(f"FAIL {name}: the harness did not finish within {HARNESS_TIMEOUT_S} s")
        return 1
    if harness.returncode == SKIPPED:
        print(f"SKIP {name}: the build has no analysis plugin for this scene's codec")
        return SKIPPED
    if harness.returncode != 0 or not render.is_file():
        print(
            f"FAIL {name}: the harness exited {harness.returncode}"
            + (" (render kept in --out)" if render.is_file() else "")
        )
        return 1
    reference = args.references / f"{name}.png"
    if not reference.is_file():
        print(
            f"FAIL {name}: no reference {reference.relative_to(REPO) if reference.is_relative_to(REPO) else reference}"
        )
        print(f"  render kept at {render}: look at it before committing it as the reference")
        return 1
    diff = args.out / f"{name}.diff.png"
    diff.unlink(missing_ok=True)
    result = subprocess.run(
        [sys.executable, "-I", str(REPO / "tools" / "imgdiff.py"), "--mode", "ui", str(reference), str(render),
         "--diff", str(diff)],
        check=False,
    )  # fmt: skip
    print(f"{'ok' if result.returncode == 0 else 'FAIL'} {name}: imgdiff --mode ui exit {result.returncode}")
    return 0 if result.returncode == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
