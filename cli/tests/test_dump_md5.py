# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""`ovt dump --md5` against the decoded-picture MD5 suite (chapter 14 §14.5.3, WI-1.574b, #1086).

Run by CTest as `cli_dump_md5` (labels fast;cli;needs-corpus) with
  OVT_CLI             the built `ovt` executable
  OVT_DECODE_MD5_RUN  the built `ovt_decode_md5_run` of WI-1.574 (core/tests/decode)
  OVT_CORPORA_DIR     the corpus cache (tools/fetch_corpora.py); else OVT_CORPORA_DIR_DEFAULT, the build's default

For every `fast` manifest entry whose `tests` list `md5`:
  AT1  `ovt dump <in> --md5` (text) prints, per `<decode_index>`, the MD5 that `ovt_decode_md5_run --list` prints for
       the same picture, and the same `sequence,<md5>` digest;
  AT2  `--format json` gives the same normalised list as `text`.
Step 3 of the work item: `--bitdepth 16` equals the native picture bytes left-shifted to 16 bits (hashed here from the
Y4M `ovt dump` writes), and `--no-film-grain` changes the hashes of the AOM film-grain vectors but not their FrameIds.

WI-1.507a's cli_dump_md5_vs_ffmpeg compares one stream with `ffmpeg -f framemd5`; this file compares the CLI with
the library reference run over the whole fast `md5` set, so the two do not overlap.

An entry whose stream is not in the cache is skipped; OVT_REQUIRE_CORPORA=1 turns that into a failure.
"""

from __future__ import annotations

import hashlib
import json
import os
import re
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
MANIFEST = ROOT / "tests" / "corpora" / "manifest.json"
FILM_GRAIN = ("aom_av1_1_b8_23_film_grain_50", "aom_av1_1_b10_23_film_grain_50")
SKIP = 77
# Corpus ids the reference comparison actually ran on; test_dump_md5_ran_in_ci reads it last.
COMPARED: set[str] = set()

# (display_index, decode_index, md5) per output picture, and the sequence MD5.
Frames = list[tuple[int, int, str]]


def fast_md5_ids() -> list[str]:
    entries = json.loads(MANIFEST.read_text(encoding="utf-8"))["entries"]
    return [e["id"] for e in entries if "md5" in e.get("tests", []) and "fast" in e.get("tags", [])]


def tool(name: str) -> Path:
    value = os.environ.get(name, "")
    if not value or not Path(value).is_file():
        pytest.skip(f"{name} is not set to a built executable")
    return Path(value)


def require_corpora() -> bool:
    return os.environ.get("OVT_REQUIRE_CORPORA", "") == "1"


def corpus_file(corpus_id: str) -> Path:
    """The verified file of a cache entry, as core/tests/test_support/corpus.cpp finds it."""
    cache = Path(
        os.environ.get("OVT_CORPORA_DIR") or os.environ.get("OVT_CORPORA_DIR_DEFAULT") or ROOT / "build" / "corpora"
    )
    entry = cache / corpus_id
    ok = entry / ".ok"
    found: Path | None = None
    if ok.is_file():
        text = ok.read_text(encoding="utf-8").strip()
        try:
            primary = json.loads(text).get("primary") if text else None
        except json.JSONDecodeError:
            primary = None
        if primary:
            found = entry / primary
        else:
            files = [p for p in entry.iterdir() if p.is_file() and p.name != ".ok"]
            found = files[0] if len(files) == 1 else None
    if found is None or not found.is_file():
        if require_corpora():
            pytest.fail(f"corpus file missing: {corpus_id}")
        pytest.skip(f"corpus file missing: {corpus_id}")
    return found


def run(args: list[str | Path]) -> subprocess.CompletedProcess[str]:
    return subprocess.run([str(a) for a in args], capture_output=True, text=True, timeout=600, check=False)


def reference(corpus_id: str, tmp: Path) -> tuple[dict[int, str], str, bool]:
    """`ovt_decode_md5_run --list`: `<md5>  <decode_index>` per picture, then the sequence MD5.

    The flag is true when the library decode returned OVT_E_CORRUPT (no picture came out); the suite counts that as
    equal only for a stream this libavcodec cannot decode either, e.g. 12-bit luma with 8-bit chroma.
    """
    listing = tmp / "reference.txt"
    r = run([tool("OVT_DECODE_MD5_RUN"), "--corpus", corpus_id, "--list", listing])
    if r.returncode == SKIP:
        pytest.skip(f"ovt_decode_md5_run skipped {corpus_id}: {r.stdout.strip()}")
    # Exit 1 is a mismatch with the package hash, which decode_md5_<id> reports; the list is written before it.
    assert listing.is_file(), r.stdout + r.stderr
    lines = listing.read_text(encoding="utf-8").split()
    *pairs, sequence = lines
    frames = {int(pairs[i + 1]): pairs[i] for i in range(0, len(pairs), 2)}
    assert len(frames) * 2 == len(pairs), "duplicate decode_index in the reference list"
    corrupt = "returned OVT_E_CORRUPT" in r.stdout
    # The suite counts a corrupt decode as equal only when FFmpeg decodes nothing either; exit 0 is that verdict.
    assert not corrupt or r.returncode == 0, r.stdout
    return frames, sequence, corrupt


def dump_text(path: Path, *extra: str) -> tuple[Frames, str]:
    r = run([tool("OVT_CLI"), "dump", path, "--md5", "--format", "text", *extra])
    assert r.returncode == 0, r.stderr
    frames: Frames = []
    sequence = ""
    for line in r.stdout.splitlines():
        fields = line.split(",")
        if fields[0] == "sequence":
            sequence = fields[1]
        elif len(fields) == 3:
            frames.append((int(fields[0]), int(fields[1]), fields[2]))
    assert sequence, r.stdout
    return frames, sequence


def dump_json(path: Path) -> tuple[Frames, str]:
    r = run([tool("OVT_CLI"), "dump", path, "--md5", "--format", "json"])
    assert r.returncode == 0, r.stderr
    output = json.loads(r.stdout)["result"]["outputs"][0]
    frames = [(h["frame"].get("display_index", 0), h["frame"].get("decode_index", 0), h["md5"]) for h in output["md5"]]
    return frames, output["sequence_md5"]


@pytest.mark.parametrize("corpus_id", fast_md5_ids())
def test_dump_md5_equals_reference(corpus_id: str, tmp_path: Path) -> None:
    path = corpus_file(corpus_id)
    want, want_sequence, corrupt = reference(corpus_id, tmp_path)
    if corrupt:
        # The library decode yields no picture: the CLI must print no MD5 and fail with the same status, in both
        # formats, rather than invent hashes.
        assert not want
        COMPARED.add(corpus_id)
        for fmt in ("text", "json"):
            r = run([tool("OVT_CLI"), "dump", path, "--md5", "--format", fmt])
            assert r.returncode != 0, r.stdout
            assert "OVT_E_CORRUPT" in r.stdout + r.stderr, r.stdout + r.stderr
            if fmt == "text":
                assert not [ln for ln in r.stdout.splitlines() if ln.count(",") == 2], r.stdout
        return
    frames, sequence = dump_text(path)
    got = {decode: md5 for _, decode, md5 in frames}
    assert len(got) == len(frames), "duplicate decode_index in ovt dump --md5"
    # AT1: matched by decode_index, then the sequence digest.
    assert got == want
    assert sequence == want_sequence
    # AT2: the json output normalises to the text output.
    assert dump_json(path) == (frames, sequence)
    COMPARED.add(corpus_id)


def y4m_frames(data: bytes) -> tuple[int, list[bytes]]:
    """(bit depth, the frame payloads) of a Y4M file with a constant frame size."""
    header, _, rest = data.partition(b"\n")
    tags = {t[:1]: t[1:] for t in header.split()[1:]}
    w, h = int(tags[b"W"]), int(tags[b"H"])
    m = re.fullmatch(r"(mono|420|422|444)(?:jpeg|mpeg2|paldv)?(?:p?(\d+))?", tags.get(b"C", b"420jpeg").decode())
    assert m, header
    layout, depth = m.group(1), int(m.group(2) or 8)
    sample = 2 if depth > 8 else 1
    chroma = {"mono": 0, "444": 2 * w * h, "422": 2 * ((w + 1) // 2) * h, "420": 2 * ((w + 1) // 2) * ((h + 1) // 2)}
    size = (w * h + chroma[layout]) * sample
    frames = []
    while rest:
        marker, _, rest = rest.partition(b"\n")
        assert marker.startswith(b"FRAME"), marker[:16]
        frames.append(rest[:size])
        rest = rest[size:]
    return depth, frames


def to16(payload: bytes, depth: int) -> bytes:
    shift = 16 - depth
    if depth == 8:
        return b"".join(((v << shift) & 0xFFFF).to_bytes(2, "little") for v in payload)
    words = memoryview(payload).cast("H")
    return b"".join(((v << shift) & 0xFFFF).to_bytes(2, "little") for v in words)


def first_present(ids: list[str], depth: int) -> str | None:
    for corpus_id in ids:
        if ("b10" in corpus_id or "MAIN10" in corpus_id or "Main10" in corpus_id) == (depth > 8):
            try:
                corpus_file(corpus_id)
            except pytest.skip.Exception:
                continue
            return corpus_id
    return None


@pytest.mark.parametrize("depth", [8, 10])
def test_dump_md5_bitdepth16(depth: int, tmp_path: Path) -> None:
    # The smallest fixed-size AOM vectors of each depth keep the Python shift cheap.
    candidates = [i for i in fast_md5_ids() if i.startswith("aom_") and ("size_" in i or "quantizer" in i)]
    corpus_id = first_present(candidates, depth)
    if corpus_id is None:
        if require_corpora():
            pytest.fail(f"no fast {depth}-bit AOM md5 entry in the cache")
        pytest.skip(f"no fast {depth}-bit AOM md5 entry in the cache")
    path = corpus_file(corpus_id)
    y4m = tmp_path / "native.y4m"
    r = run([tool("OVT_CLI"), "dump", path, "-o", y4m])
    assert r.returncode == 0, r.stderr
    native_depth, payloads = y4m_frames(y4m.read_bytes())
    assert native_depth == depth
    frames, sequence = dump_text(path, "--bitdepth", "16")
    want = [hashlib.md5(to16(p, depth)).hexdigest() for p in payloads]
    assert [md5 for _, _, md5 in frames] == want
    assert sequence == hashlib.md5(b"".join(to16(p, depth) for p in payloads)).hexdigest()


@pytest.mark.parametrize("corpus_id", FILM_GRAIN)
def test_dump_md5_no_film_grain(corpus_id: str) -> None:
    path = corpus_file(corpus_id)
    grain, _ = dump_text(path)
    plain, _ = dump_text(path, "--no-film-grain")
    assert [f[:2] for f in plain] == [f[:2] for f in grain]  # the same pictures, in the same order
    assert [f[2] for f in plain] != [f[2] for f in grain]  # the AOM reference lists are grain-applied


def test_dump_md5_ran_in_ci() -> None:
    """CI fetches the fast corpora (setup-ovt `corpora: fast`), so there a run that compared nothing is a failure.

    Defined last so that pytest runs it after the parametrized comparisons.
    """
    if not os.environ.get("CI"):
        pytest.skip("CI is not set: an all-skipped local run is allowed")
    assert COMPARED, "no fast md5 entry was compared: corpus cache or tool paths missing"
