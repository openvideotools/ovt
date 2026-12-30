#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Rebuild the raw syn_metrics_* pairs where the oracle image cannot run (the Mini's corpora-macos job, #1026).

    rebuild_metrics_pairs.py --handover DIR --corpora DIR --work DIR --out DIR [--ids ID[,ID...]]

The metrics pairs are several GB of Y4M, too large to hand from corpora-linux to corpora-macos as an artifact. Every
Y4M in them comes from a lavfi source, a decode of a small encoded file, a copy or tools/y4m_poke.py. So corpora-linux
hands over only the encoded files its encoder steps made (``--handover``), plus the one lavfi source whose bytes
depend on the FFmpeg version (src_1080p_10bit.y4m, xz-compressed), and this script runs the remaining steps of the
same recipes in tests/corpora/synthetic/recipes.json with the local ffmpeg. A recipe input that is another
corpus id (syn_h265_main10_pq_hdr) is copied from ``--corpora`` after its hash is checked. Every file of every
rebuilt entry is checked against its sha256 in tests/corpora/manifest.json before the entry is written, so a local
ffmpeg that writes different bytes fails here, with the file named, and no test runs on the wrong data.

The pins of recipes.json are not checked (the Mini's ffmpeg is not the image's): the manifest hashes are the check.
Entries are written to ``--out/<id>/`` in the fetcher's layout (files plus ``.ok``), like generate.py.

Exit codes: 0 success; 1 a step failed; 2 usage or a handed-over or corpus input missing; 4 invalid recipes;
5 a hash differs from the manifest.
"""

from __future__ import annotations

import argparse
import json
import lzma
import shutil
import sys
from pathlib import Path
from typing import Any

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "tests" / "corpora" / "synthetic"))

import generate as gen  # noqa: E402  (tests/corpora/synthetic/generate.py)

EXIT_INPUT = 2

# For each rebuilt entry: the files corpora-linux hands over, and the indices of the recipe steps that made them
# (x264 / libx264 encodes and the mp4 remux), which are not run here. Every other step runs as recipes.json has it.
# A handed-over source (HANDED_SOURCES) is listed with the entries that need it, so a missing one skips them.
REBUILT: dict[str, dict[str, list[Any]]] = {
    "syn_metrics_1080p_pair": {
        "handed": ["syn_metrics_1080p_dist.264", "syn_metrics_1080p_dist.mp4"],
        "skip": [0, 1],
    },
    "syn_metrics_scale_range_pair": {"handed": ["syn_metrics_scale_range_dist.264"], "skip": [0]},
    "syn_metrics_pq_1080p_pair": {"handed": ["src_1080p_10bit.y4m.xz"], "skip": []},
    "syn_metrics_1080p_bitflip_f37": {"handed": [], "skip": []},
}

# Sources whose lavfi output depends on the FFmpeg version (mandelbrot: the Mini's 8.0.1 and the image's 7.1.1 differ),
# handed over as the image's bytes, xz-compressed (about 53 MB), instead of being generated here.
HANDED_SOURCES = {"src_1080p_10bit.y4m": "src_1080p_10bit.y4m.xz"}


def parse_args(argv: list[str] | None) -> argparse.Namespace:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--handover", type=Path, required=True, help="the encoded files corpora-linux handed over")
    ap.add_argument("--corpora", type=Path, required=True, help="corpus cache holding the other syn_* inputs")
    ap.add_argument("--work", type=Path, required=True, help="scratch dir (emptied first)")
    ap.add_argument("--out", type=Path, required=True, help="where the rebuilt entries go")
    ap.add_argument("--ids", default=",".join(REBUILT), help="comma-separated subset of the rebuilt ids")
    ap.add_argument("--recipes", type=Path, default=gen.DEFAULT_RECIPES)
    ap.add_argument("--manifest", type=Path, default=gen.DEFAULT_MANIFEST)
    return ap.parse_args(argv)


def copy_checked(src: Path, dest: Path, want: str | None) -> None:
    if not src.is_file():
        raise gen.GenError(EXIT_INPUT, f"input {src} is missing")
    if want is not None and gen.sha256_file(src) != want:
        raise gen.GenError(gen.EXIT_MISMATCH, f"input {src} differs from its manifest sha256 {want}")
    shutil.copyfile(src, dest)


def stage_corpus(cid: str, corpora: Path, work: Path, entries: dict[str, Any]) -> None:
    """Copy the files of an input corpus id into the work dir, as if its recipe had run there."""
    files = entries.get(cid, {}).get("files")
    if not files:
        raise gen.GenError(EXIT_INPUT, f"{cid}: no files recorded in the manifest")
    for name, want in files.items():
        copy_checked(corpora / cid / name, work / name, want)


def run_recipe(runner: gen.Runner, item: dict[str, Any], handover: Path, logf: Any) -> None:
    plan = REBUILT[item["id"]]
    for name in plan["handed"]:
        copy_checked(handover / name, runner.work / name, None)  # the rebuilt files are checked below
    for i, step in enumerate(item["steps"]):
        if i in plan["skip"]:
            named = {a for argv in gen.step_argvs(step) for a in argv}
            if not named & set(plan["handed"]):
                raise gen.GenError(gen.EXIT_INVALID, f"{item['id']}: step {i} no longer makes a handed-over file")
            continue
        runner.run_step(step, logf)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    try:
        ids = [i for i in args.ids.split(",") if i]
        if unknown := sorted(set(ids) - set(REBUILT)):
            raise gen.GenError(EXIT_INPUT, "not a rebuilt id: " + ", ".join(unknown))
        # An id whose handed-over files are missing is left out (and makes the exit code 2); the others still run.
        short = {cid: [n for n in REBUILT[cid]["handed"] if not (args.handover / n).is_file()] for cid in ids}
        for cid, missing in short.items():
            if missing:
                gen.log(f"skip {cid}: not handed over (in {args.handover}): {', '.join(missing)}")
        ids = [cid for cid in ids if not short[cid]]
        if not ids:
            raise gen.GenError(EXIT_INPUT, "nothing to rebuild")
        doc = gen.load_recipes(args.recipes)
        manifest = json.loads(args.manifest.read_text(encoding="utf-8"))
        entries = {e["id"]: e for e in manifest["entries"]}
        shutil.rmtree(args.work, ignore_errors=True)
        args.work.mkdir(parents=True)
        args.out.mkdir(parents=True, exist_ok=True)
        runner = gen.Runner(args.out.resolve(), args.work.resolve())
        results: dict[str, dict[str, Any]] = {}
        with (args.work / "rebuild.log").open("wb") as logf:
            for item in gen.closure(doc, ids):
                name = item.get("id", item.get("file"))
                if name in HANDED_SOURCES:
                    gen.log(f"source {name} from {args.handover}")
                    with lzma.open(args.handover / HANDED_SOURCES[name]) as src, (args.work / name).open("wb") as dst:
                        shutil.copyfileobj(src, dst, 1 << 20)  # checked through the entries that copy it
                elif "file" in item:
                    gen.log(f"source {name}")
                    runner.run_item(item)
                elif name not in REBUILT:
                    gen.log(f"input {name} from {args.corpora}")
                    stage_corpus(name, args.corpora, args.work, entries)
                else:
                    gen.log(f"rebuild {name}")
                    run_recipe(runner, item, args.handover, logf)
                    results[name] = runner.collect(item)
        problems = [
            f"{cid}/{name}: manifest {entries.get(cid, {}).get('files', {}).get(name)}, rebuilt {got}"
            for cid, record in results.items()
            for name, got in record["files"].items()
            if entries.get(cid, {}).get("files", {}).get(name) != got
        ] + gen.compare(manifest, results)
        if problems:
            for cid in results:
                shutil.rmtree(args.out / cid, ignore_errors=True)  # no test may run on bytes the manifest disowns
            gen.log("hash mismatch against the manifest (entries removed):\n  " + "\n  ".join(problems))
            return gen.EXIT_MISMATCH
        for cid, record in results.items():
            print(f"{record['sha256']}  {cid}")
        return EXIT_INPUT if any(short.values()) else gen.EXIT_OK
    except gen.GenError as exc:
        gen.log(f"error: {exc}")
        return exc.code


if __name__ == "__main__":
    sys.exit(main())
