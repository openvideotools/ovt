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

An entry whose stream is not in the cache is skipped; OVT_REQUIRE_CORPORA=1 turns that into a failure. When the first
comparison of an entry mismatches, the test still fails, after rerunning the decodes for its report
(dump_md5_diagnose.py, #1427); the report goes to OVT_TEST_DIAGNOSTICS_DIR when set.
"""

from __future__ import annotations

import hashlib
import json
import os
import subprocess
from pathlib import Path

import pytest
import dump_md5_diagnose
from dump_md5_diagnose import (
    DumpRun,
    FirstRun,
    Geometry,
    check_first_run,
    damage_map,
    diagnose,
    read_y4m_pictures,
    y4m_geometry,
)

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


def library_list(corpus_id: str, tmp: Path) -> tuple[subprocess.CompletedProcess[str], dict[int, str], str, int]:
    """`ovt_decode_md5_run --list`: `<md5>  <decode_index>` per picture, then the sequence MD5.

    Returns the run, the MD5 per decode_index, the sequence MD5 and the number of picture lines ({}, "", 0 if none).
    """
    listing = tmp / "reference.txt"
    listing.unlink(missing_ok=True)
    r = run([tool("OVT_DECODE_MD5_RUN"), "--corpus", corpus_id, "--list", listing])
    if not listing.is_file():
        return r, {}, "", 0
    *pairs, sequence = listing.read_text(encoding="utf-8").split()
    return r, {int(pairs[i + 1]): pairs[i] for i in range(0, len(pairs), 2)}, sequence, len(pairs) // 2


def reference(corpus_id: str, tmp: Path) -> tuple[dict[int, str], str, bool]:
    """The library reference of an entry, and whether its decode returned OVT_E_CORRUPT (no picture came out).

    The suite counts a corrupt decode as equal only for a stream this libavcodec cannot decode either, e.g. 12-bit luma
    with 8-bit chroma.
    """
    r, frames, sequence, lines = library_list(corpus_id, tmp)
    if r.returncode == SKIP:
        pytest.skip(f"ovt_decode_md5_run skipped {corpus_id}: {r.stdout.strip()}")
    # Exit 1 is a mismatch with the package hash, which decode_md5_<id> reports; the list is written before it.
    assert sequence, r.stdout + r.stderr
    assert len(frames) == lines, "duplicate decode_index in the reference list"
    corrupt = "returned OVT_E_CORRUPT" in r.stdout
    # The suite counts a corrupt decode as equal only when FFmpeg decodes nothing either; exit 0 is that verdict.
    assert not corrupt or r.returncode == 0, r.stdout
    return frames, sequence, corrupt


def md5_lines(text: str) -> tuple[Frames, str]:
    """The `<display_index>,<decode_index>,<md5>` lines and the `sequence,<md5>` digest of `ovt dump --md5` text."""
    frames: Frames = []
    sequence = ""
    for line in text.splitlines():
        fields = line.split(",")
        if fields[0] == "sequence":
            sequence = fields[1]
        elif len(fields) == 3:
            frames.append((int(fields[0]), int(fields[1]), fields[2]))
    return frames, sequence


def dump_text(path: Path, *extra: str) -> tuple[Frames, str]:
    r = run([tool("OVT_CLI"), "dump", path, "--md5", "--format", "text", *extra])
    assert r.returncode == 0, r.stderr
    frames, sequence = md5_lines(r.stdout)
    assert sequence, r.stdout
    return frames, sequence


def dump_json(path: Path) -> tuple[Frames, str]:
    r = run([tool("OVT_CLI"), "dump", path, "--md5", "--format", "json"])
    assert r.returncode == 0, r.stderr
    return parse_json(r.stdout)


def parse_json(text: str) -> tuple[Frames, str]:
    output = json.loads(text)["result"]["outputs"][0]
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
    json_frames, json_sequence = dump_json(path)
    # AT1: matched by decode_index, then the sequence digest. AT2: the json output normalises to the text output.
    first = FirstRun(
        want=want,
        want_sequence=want_sequence,
        text=got,
        text_sequence=sequence,
        json={decode: md5 for _, decode, md5 in json_frames},
        json_sequence=json_sequence,
        text_order=[(display, decode) for display, decode, _ in frames],
        json_order=[(display, decode) for display, decode, _ in json_frames],
    )
    out_dir = Path(os.environ.get("OVT_TEST_DIAGNOSTICS_DIR") or tmp_path / "diagnostics")
    versions = run([tool("OVT_CLI"), "--version"]).stdout if first.problems() else ""
    check_first_run(
        corpus_id,
        first,
        lambda: rerun_library(corpus_id, tmp_path),
        lambda fmt, wanted: rerun_dump(path, fmt, wanted, tmp_path),
        out_dir,
        versions,
    )
    COMPARED.add(corpus_id)


def rerun_library(corpus_id: str, tmp: Path) -> dict[int, str] | str:
    r, frames, _, _ = library_list(corpus_id, tmp)
    return frames or f"no list (exit {r.returncode})"


def rerun_dump(path: Path, fmt: str, wanted: list[int], tmp: Path) -> DumpRun:
    """`ovt dump --md5` again; the text run also writes the pictures and keeps those whose decode_index is wanted."""
    if fmt == "json":
        r = run([tool("OVT_CLI"), "dump", path, "--md5", "--format", "json"])
        if r.returncode != 0:
            return DumpRun({}, error=f"exit {r.returncode}")
        frames, _ = parse_json(r.stdout)
        return DumpRun({decode: md5 for _, decode, md5 in frames})
    y4m, listing = tmp / "rerun.y4m", tmp / "rerun.md5"
    r = run([tool("OVT_CLI"), "dump", path, "--md5", "--md5-file", listing, "-o", y4m])
    try:
        if r.returncode != 0 or not listing.is_file():
            return DumpRun({}, error=f"exit {r.returncode}")
        frames, _ = md5_lines(listing.read_text(encoding="utf-8"))
        positions = {decode: i for i, (_, decode, _) in enumerate(frames) if decode in wanted}
        geometry, pictures = read_y4m_pictures(y4m, positions)
        return DumpRun({decode: md5 for _, decode, md5 in frames}, pictures, geometry)
    finally:
        y4m.unlink(missing_ok=True)  # a 1080p stream is ~3 MB a picture


def test_diagnose_fails_when_only_the_first_run_mismatched(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    """The failure path itself (#1427): a first mismatch fails even when every rerun agrees with the reference."""
    monkeypatch.setattr(dump_md5_diagnose, "_diagnosed", [])
    want = {0: "a" * 32, 1: "b" * 32}
    bad = {0: "a" * 32, 1: "c" * 32}
    order = [(0, 0), (1, 1)]
    first = FirstRun(want, "s", want, "s", bad, "t", order, order)  # the json run had one wrong picture
    g = Geometry(8, 8, "420", 1)
    with pytest.raises(pytest.fail.Exception) as failed:
        check_first_run("id", first, lambda: dict(want), lambda fmt, wanted: DumpRun(dict(want), {}, g), tmp_path)
    message = str(failed.value)
    assert "json vs text: decode_index [1]" in message
    assert "every rerun agrees with the reference" in message
    record = json.loads((tmp_path / "id.diagnose.json").read_text(encoding="utf-8"))
    assert [p["decode_index"] for p in record["pictures"]] == [1]
    # And a clean first run passes without calling the reruns.
    check_first_run("id", FirstRun(want, "s", want, "s", want, "s", order, order), pytest.fail, pytest.fail, tmp_path)


def test_diagnose_keeps_the_failure_when_capped_or_broken(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    """Past MAX_DIAGNOSED entries no reruns happen, and a diagnose() that raises still fails with the problems."""
    monkeypatch.setattr(dump_md5_diagnose, "_diagnosed", [])
    want = {0: "a" * 32}
    first = FirstRun(want, "s", {0: "b" * 32}, "s", {0: "b" * 32}, "s", [(0, 0)], [(0, 0)])

    def broken() -> dict[int, str]:
        raise OSError("disk full")

    with pytest.raises(pytest.fail.Exception) as failed:
        check_first_run("one", first, broken, pytest.fail, tmp_path)
    assert "text vs reference: decode_index [0]" in str(failed.value)
    assert "diagnostics failed: OSError: disk full" in str(failed.value)
    for corpus_id in ("two", "three"):
        with pytest.raises(pytest.fail.Exception) as failed:
            check_first_run(corpus_id, first, lambda: dict(want), lambda fmt, wanted: DumpRun(dict(want)), tmp_path)
    assert "no reruns: already diagnosed one, two" in str(failed.value)
    assert not (tmp_path / "three.diagnose.json").exists()


def test_diagnose_maps_the_damage_between_a_right_and_a_wrong_copy(tmp_path: Path) -> None:
    g = Geometry(128, 128, "420", 1)
    good = bytes(g.frame_size())
    damaged = bytearray(good)
    damaged[10 * 128 + 70] = 9  # luma (70, 10): block (1, 0)
    damaged[128 * 128 + 40 * 64 + 40] = 3  # Cb (40, 40): luma block (1, 1)
    assert [p.get("blocks") for p in damage_map(good, bytes(damaged), g)] == [[[1, 0]], [[1, 1]], None]
    want = {5: "r" * 32}
    first = FirstRun(want, "s", {5: "w" * 32}, "s", {5: "w" * 32}, "s", [(5, 5)], [(5, 5)])
    copies = iter([DumpRun(dict(want), {5: good}, g), DumpRun({5: "w" * 32}, {5: bytes(damaged)}, g)])
    report = diagnose("id", first, lambda: dict(want), lambda fmt, wanted: next(copies, DumpRun(dict(want))), tmp_path)
    assert "a rerun disagrees with the reference too" in report
    damage = json.loads((tmp_path / "id.decode5.damage.json").read_text(encoding="utf-8"))
    assert damage["planes"][0] == {
        "plane": 0,
        "differing_samples": 1,
        "max_abs_diff": 9,
        "bbox": [70, 10, 70, 10],
        "blocks": [[1, 0]],
        "block_count": 1,
        "byte_span": [10 * 128 + 70, 10 * 128 + 70],
    }


def test_damage_map_reports_a_zeroed_page_as_a_zero_run() -> None:
    # #1427: one 16 KiB page of a 1920x1080 luma plane read back as zeros.
    g = Geometry(1920, 1080, "420", 1)
    good = bytes(range(251)) * (g.frame_size() // 251 + 1)
    good = good[: g.frame_size()].replace(b"\0", b"\1")  # no zero sample in the right copy
    damaged = bytearray(good)
    start = 100 * 16384  # inside the 2,073,600-byte luma plane
    damaged[start : start + 16384] = bytes(16384)
    luma = damage_map(good, bytes(damaged), g)[0]
    assert luma["byte_span"] == [start, start + 16383]
    assert luma["zero_run"] == [start, 16384]
    assert luma["bbox"] == [0, start // 1920, 1919, (start + 16383) // 1920]  # the page spans 9 rows
    # A damaged run that is not all zeros has no zero_run.
    damaged[start] = 7
    assert "zero_run" not in damage_map(good, bytes(damaged), g)[0]


def y4m_frames(data: bytes) -> tuple[int, list[bytes]]:
    """(bit depth, the frame payloads) of a Y4M file with a constant frame size."""
    header, _, rest = data.partition(b"\n")
    geometry, depth = y4m_geometry(header)
    size = geometry.frame_size()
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
