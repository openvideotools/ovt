# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Cross-checks of the mp4ff_senc oracle (tests/oracles/mp4ff_senc, #1376, WI-1.571b).

1. The committed senc golden of the fragmented CENC file equals what `mp4ff-info -l senc:1` prints for every
   sample: the two programs read the same boxes through the same mp4ff module, so this shows that the dump
   adds and drops nothing.
2. The same for the constant-IV path (per-sample IV size 0, cbcs) of syn_mp4_cenc_cbcs. mp4ff-info v0.48.0 parses
   a senc only inside moof/traf; the file's senc is in the trak ("NOT YET PARSED"), so mp4ff-info is run on a copy
   that the pinned MP4Box fragments (`-frag 1000`). Its samples, in order, must equal the golden, and mp4ff_senc
   must print the same samples for the copy.
3. Every committed senc golden is what `mp4ff_senc` prints today (determinism and reproducibility).

Both run only where the oracle tools (on PATH, or OVT_MP4FF_INFO / OVT_MP4FF_SENC) and the corpus files
(OVT_CORPORA_DIR, default ~/.cache/ovt/corpora; MP4Box for test 2) exist, as in the oracle image; elsewhere they skip.
"""

from __future__ import annotations

import json
import os
import re
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
GOLDENS = ROOT / "tests" / "golden" / "cenc"
# Golden id -> the file of the corpus entry it was made from.
FILES = {
    "mpegff_video_cenc_128iv": ("mpegff_video_cenc_128iv", "video_cenc_128iv.mp4"),
    "mpegff_video_cenc_roll_frag1s": ("mpegff_video_cenc_roll_frag1s", "video_cenc_roll_frag1s.mp4"),
    "syn_mp4_cenc_cbcs": ("syn_mp4_edit_list_frag_cenc", "syn_mp4_cenc_cbcs.mp4"),
}

SAMPLE_RE = re.compile(r"^\s*- sample\[(\d+)\]:(?: iv=([0-9a-f]*))?\s*$")
SUBSAMPLE_RE = re.compile(r"^\s*- subSample\[\d+\]: nrBytesClear=(\d+) nrBytesProtected=(\d+)\s*$")


def tool(name: str, env: str) -> str:
    exe = os.environ.get(env) or shutil.which(name)
    if not exe:
        pytest.skip(f"{name} is not installed (oracle image only)")
    assert exe is not None
    return exe


def corpus_file(golden_id: str) -> Path:
    entry, name = FILES[golden_id]
    cache = Path(os.environ.get("OVT_CORPORA_DIR") or Path.home() / ".cache" / "ovt" / "corpora")
    path = cache / entry / name
    if not path.is_file():
        pytest.skip(f"corpus file {entry}/{name} is not in the cache")
    return path


def mp4ff_info_samples(text: str) -> list[dict]:
    """Every senc sample that mp4ff-info prints, in file order, in the golden's form."""
    samples: list[dict] = []
    in_senc = False
    for line in text.splitlines():
        if line.lstrip().startswith("["):
            in_senc = line.lstrip().startswith("[senc]")
            continue
        if not in_senc:
            continue
        if m := SAMPLE_RE.match(line):
            samples.append({"iv": m.group(2) or "", "subsamples": []})
        elif m := SUBSAMPLE_RE.match(line):
            samples[-1]["subsamples"].append({"clear": int(m.group(1)), "protected": int(m.group(2))})
    return samples


def test_mp4ff_info_parser_reads_samples_and_subsamples() -> None:
    text = """[moof] size=1
  [traf] size=1
    [senc] size=1966 version=0 flags=000002
     - sampleCount: 2
     - perSampleIVSize: 16
     - sample[1]: iv=0a61
       - subSample[1]: nrBytesClear=185 nrBytesProtected=16
       - subSample[2]: nrBytesClear=18 nrBytesProtected=64
     - sample[2]: iv=0a62
    [trun] size=1
     - sample[1]: dur=512
"""
    assert mp4ff_info_samples(text) == [
        {"iv": "0a61", "subsamples": [{"clear": 185, "protected": 16}, {"clear": 18, "protected": 64}]},
        {"iv": "0a62", "subsamples": []},
    ]


def test_senc_golden_of_the_fragmented_file_equals_mp4ff_info() -> None:
    exe = tool("mp4ff-info", "OVT_MP4FF_INFO")
    path = corpus_file("mpegff_video_cenc_roll_frag1s")
    out = subprocess.run([exe, "-l", "senc:1", str(path)], capture_output=True, text=True, check=True).stdout  # noqa: S603
    golden = json.loads((GOLDENS / "mpegff_video_cenc_roll_frag1s.mp4ff-senc.json").read_text(encoding="utf-8"))
    golden_samples = [s for track in golden["tracks"] for s in track["samples"]]
    info_samples = mp4ff_info_samples(out)
    assert len(info_samples) == len(golden_samples) > 0
    assert info_samples == golden_samples


def test_constant_iv_golden_equals_mp4ff_info_on_a_fragmented_copy(tmp_path: Path) -> None:
    info_exe = tool("mp4ff-info", "OVT_MP4FF_INFO")
    mp4box = tool("MP4Box", "OVT_MP4BOX")
    path = corpus_file("syn_mp4_cenc_cbcs")
    golden = json.loads((GOLDENS / "syn_mp4_cenc_cbcs.mp4ff-senc.json").read_text(encoding="utf-8"))
    golden_samples = [s for track in golden["tracks"] for s in track["samples"]]
    assert golden["tracks"][0]["per_sample_iv_size"] == 0 and all(s["iv"] == "" for s in golden_samples)
    # On the file itself mp4ff-info gives only the count of the trak-level senc.
    plain = subprocess.run([info_exe, "-l", "senc:1", str(path)], capture_output=True, text=True, check=True).stdout  # noqa: S603
    assert f"sampleCount: {len(golden_samples)}" in plain and "NOT YET PARSED" in plain
    copy = tmp_path / "cbcs_frag.mp4"
    subprocess.run([mp4box, "-noprog", "-frag", "1000", str(path), "-out", str(copy)], capture_output=True, check=True)  # noqa: S603
    out = subprocess.run([info_exe, "-l", "senc:1", str(copy)], capture_output=True, text=True, check=True).stdout  # noqa: S603
    assert "perSampleIVSize: 0" in out
    info_samples = mp4ff_info_samples(out)
    assert len(info_samples) == len(golden_samples) > 0
    assert info_samples == golden_samples
    senc_exe = os.environ.get("OVT_MP4FF_SENC") or shutil.which("mp4ff_senc")
    if senc_exe:
        dump = json.loads(subprocess.run([senc_exe, str(copy)], capture_output=True, check=True).stdout)  # noqa: S603
        assert [s for track in dump["tracks"] for s in track["samples"]] == info_samples
        assert dump["tracks"][0]["default_constant_iv"] == golden["tracks"][0]["default_constant_iv"]


@pytest.mark.parametrize("golden_id", sorted(FILES))
def test_senc_golden_is_what_mp4ff_senc_prints(golden_id: str) -> None:
    exe = tool("mp4ff_senc", "OVT_MP4FF_SENC")
    path = corpus_file(golden_id)
    out = subprocess.run([exe, str(path)], capture_output=True, check=True).stdout  # noqa: S603
    assert out == (GOLDENS / f"{golden_id}.mp4ff-senc.json").read_bytes()
