# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Failure diagnostics for cli/tests/test_dump_md5.py (issue #1427).

When the first comparison of a corpus entry mismatches, the test still fails. Before it does, it decodes the stream
again (the library reference three times, `ovt dump` three times per format) and reports, for every picture that
differed, the MD5 each run produced. That tells a transient decode race (the reruns agree with the reference) from a
deterministic fault (one path is always wrong), and OVT's dump layer from libavcodec (whether the library reruns flip
too). When the text reruns, which also write the pictures, give both a right and a wrong copy of a picture, a damage map
of the two is written next to the report: per plane, the 64x64 blocks (luma units) that differ, their bounding box and
the largest sample difference. The map holds no picture content, so it can be uploaded whatever the stream's licence.

The decode runs are passed in as callables, so tests can drive the failure path without a corpus or a build.
"""

from __future__ import annotations

import json
import re
from collections.abc import Callable
from dataclasses import dataclass, field
from pathlib import Path

import pytest

RERUNS = 3
MAX_DIAGNOSED = 2  # entries that get reruns per session: a broad regression must not turn into a job timeout
_diagnosed: list[str] = []
BLOCK = 64  # luma samples per damage-map block side: the largest HEVC CTB and the AV1 superblock
MAX_BLOCKS = 256  # blocks listed per plane; the count is always given

# decode_index -> md5
Hashes = dict[int, str]


@dataclass
class DumpRun:
    """One `ovt dump --md5` run: the MD5 per decode_index, and the written bytes of the pictures asked for."""

    hashes: Hashes
    pictures: dict[int, bytes] = field(default_factory=dict)
    geometry: Geometry | None = None
    error: str = ""


@dataclass
class Geometry:
    width: int
    height: int
    layout: str  # mono, 420, 422, 444
    sample_bytes: int

    def planes(self) -> list[tuple[int, int, int, int]]:
        """(width, height, horizontal subsampling shift, vertical subsampling shift) per plane."""
        w, h = self.width, self.height
        if self.layout == "mono":
            return [(w, h, 0, 0)]
        sx, sy = {"444": (0, 0), "422": (1, 0), "420": (1, 1)}[self.layout]
        cw, ch = (w + (1 << sx) - 1) >> sx, (h + (1 << sy) - 1) >> sy
        return [(w, h, 0, 0), (cw, ch, sx, sy), (cw, ch, sx, sy)]

    def frame_size(self) -> int:
        return sum(pw * ph for pw, ph, _, _ in self.planes()) * self.sample_bytes


def y4m_geometry(header: bytes) -> tuple[Geometry, int]:
    """The geometry and bit depth of a Y4M stream header line (without its newline)."""
    tags = {t[:1]: t[1:] for t in header.split()[1:]}
    m = re.fullmatch(r"(mono|420|422|444)(?:jpeg|mpeg2|paldv)?(?:p?(\d+))?", tags.get(b"C", b"420jpeg").decode())
    if m is None:
        raise ValueError(f"unsupported Y4M colour tag in {header[:80]!r}")
    depth = int(m.group(2) or 8)
    return Geometry(int(tags[b"W"]), int(tags[b"H"]), m.group(1), 2 if depth > 8 else 1), depth


def read_y4m_pictures(path: Path, positions: dict[int, int]) -> tuple[Geometry, dict[int, bytes]]:
    """The payloads at the given 0-based output positions of a Y4M file, keyed as `positions` maps them."""
    with path.open("rb") as f:
        header = f.readline().rstrip(b"\n")
        geometry, _ = y4m_geometry(header)
        size = geometry.frame_size()
        start = f.tell()
        marker = len(b"FRAME\n")  # ovt dump writes bare FRAME markers
        out = {}
        for key, pos in positions.items():
            f.seek(start + pos * (marker + size) + marker)
            data = f.read(size)
            if len(data) == size:
                out[key] = data
        return geometry, out


def damage_map(good: bytes, bad: bytes, g: Geometry) -> list[dict[str, object]]:
    """Per plane: differing samples, the largest difference, the bounding box, the differing BLOCK-sized blocks and
    the byte span of the differences in the plane. When the wrong copy holds only zero bytes over that span, zero_run
    gives the whole run of zero bytes around it (#1427: a lost 16 KiB page reads as 16384 zero bytes)."""
    planes = []
    offset = 0
    for index, (pw, ph, sx, sy) in enumerate(g.planes()):
        bw, bh = BLOCK >> sx, BLOCK >> sy  # one luma block in this plane's samples
        stride = pw * g.sample_bytes
        count = 0
        worst = 0
        blocks: set[tuple[int, int]] = set()
        x0, y0, x1, y1 = pw, ph, -1, -1
        first_byte, last_byte = -1, -1
        for y in range(ph):
            row = offset + y * stride
            a, b = good[row : row + stride], bad[row : row + stride]
            if a == b:
                continue
            for x in range(pw):
                i = x * g.sample_bytes
                va = int.from_bytes(a[i : i + g.sample_bytes], "little")
                vb = int.from_bytes(b[i : i + g.sample_bytes], "little")
                if va != vb:
                    if first_byte < 0:
                        first_byte = y * stride + i
                    last_byte = y * stride + i + g.sample_bytes - 1
                    count += 1
                    worst = max(worst, abs(va - vb))
                    blocks.add((x // bw, y // bh))
                    x0, y0, x1, y1 = min(x0, x), min(y0, y), max(x1, x), max(y1, y)
        plane: dict[str, object] = {"plane": index, "differing_samples": count, "max_abs_diff": worst}
        if count:
            plane["bbox"] = [x0, y0, x1, y1]
            plane["blocks"] = [list(blk) for blk in sorted(blocks, key=lambda b: (b[1], b[0]))[:MAX_BLOCKS]]
            plane["block_count"] = len(blocks)
            plane["byte_span"] = [first_byte, last_byte]
            if not any(bad[offset + first_byte : offset + last_byte + 1]):
                start, end = first_byte, last_byte + 1
                while start > 0 and bad[offset + start - 1] == 0:
                    start -= 1
                while end < stride * ph and bad[offset + end] == 0:
                    end += 1
                plane["zero_run"] = [start, end - start]
        planes.append(plane)
        offset += stride * ph
    return planes


def differing(a: Hashes, b: Hashes) -> list[int]:
    """decode_index values whose MD5 differs or that only one side has."""
    return sorted(k for k in a.keys() | b.keys() if a.get(k) != b.get(k))


@dataclass
class FirstRun:
    """What the test compared: the reference and the first text and json runs."""

    want: Hashes
    want_sequence: str
    text: Hashes
    text_sequence: str
    json: Hashes
    json_sequence: str
    text_order: list[tuple[int, int]]  # (display_index, decode_index) per line of the text run
    json_order: list[tuple[int, int]]

    def problems(self) -> list[str]:
        out = []
        if self.text != self.want:
            out.append(f"text vs reference: decode_index {differing(self.text, self.want)}")
        if self.text_sequence != self.want_sequence:
            out.append(f"text sequence {self.text_sequence} vs reference {self.want_sequence}")
        if self.json != self.text or self.json_order != self.text_order:
            out.append(f"json vs text: decode_index {differing(self.json, self.text)}")
        if self.json_sequence != self.text_sequence:
            out.append(f"json sequence {self.json_sequence} vs text {self.text_sequence}")
        return out

    def suspects(self) -> list[int]:
        return sorted(set(differing(self.text, self.want)) | set(differing(self.json, self.text)))


def diagnose(
    corpus_id: str,
    first: FirstRun,
    library: Callable[[], Hashes | str],
    dump: Callable[[str, list[int]], DumpRun],
    out_dir: Path,
    versions: str = "",
) -> str:
    """Reruns the decodes and returns the report; writes <corpus_id>.diagnose.json (and damage maps) to out_dir."""
    suspects = first.suspects()
    runs: list[tuple[str, Hashes | str]] = [(f"library rerun {i + 1}", library()) for i in range(RERUNS)]
    text_runs = []
    for i in range(RERUNS):
        r = dump("text", suspects)
        text_runs.append(r)
        runs.append((f"text rerun {i + 1}", r.error or r.hashes))
    runs += [(f"json rerun {i + 1}", (r := dump("json", [])).error or r.hashes) for i in range(RERUNS)]

    lines = [f"{corpus_id}: first comparison failed: " + "; ".join(first.problems())]
    if versions:
        lines.append(versions.strip())
    record: dict[str, object] = {"corpus_id": corpus_id, "problems": first.problems(), "pictures": []}
    for d in suspects:
        want = first.want.get(d, "-")
        row = {"decode_index": d, "reference": want, "text": first.text.get(d, "-"), "json": first.json.get(d, "-")}
        cells = [f"ref {want}", f"text {_mark(first.text.get(d), want)}", f"json {_mark(first.json.get(d), want)}"]
        for name, result in runs:
            value = result if isinstance(result, str) else result.get(d, "-")
            row[name] = value
            cells.append(f"{name} {value if isinstance(result, str) else _mark(result.get(d), want)}")
        record["pictures"].append(row)  # type: ignore[union-attr]
        lines.append(f"  decode_index {d}: " + ", ".join(cells))
        lines += _damage(corpus_id, d, want, text_runs, out_dir, row)
    reruns_right = all(not isinstance(r, str) and all(r.get(d) == first.want.get(d) for d in suspects) for _, r in runs)
    verdict = (
        "every rerun agrees with the reference: a transient fault (a race in the decode or the machine)"
        if reruns_right
        else "a rerun disagrees with the reference too: see the table"
    )
    lines.append("  " + verdict)
    record["verdict"] = verdict
    out_dir.mkdir(parents=True, exist_ok=True)
    report = out_dir / f"{corpus_id}.diagnose.json"
    report.write_text(json.dumps(record, indent=1) + "\n", encoding="utf-8")
    lines.append(f"  written: {report}")
    return "\n".join(lines)


def check_first_run(
    corpus_id: str,
    first: FirstRun,
    library: Callable[[], Hashes | str],
    dump: Callable[[str, list[int]], DumpRun],
    out_dir: Path,
    versions: str = "",
) -> None:
    """Fails the test when the first comparison mismatched, whatever the reruns give; they only add to the message.

    Only the first MAX_DIAGNOSED failing entries of a session are rerun; later ones, and a diagnose() that raises,
    still fail with the comparison's own problems.
    """
    problems = first.problems()
    if not problems:
        return
    summary = f"{corpus_id}: first comparison failed: " + "; ".join(problems)
    if len(_diagnosed) >= MAX_DIAGNOSED:
        pytest.fail(f"{summary}\n  (no reruns: already diagnosed {', '.join(_diagnosed)})", pytrace=False)
    _diagnosed.append(corpus_id)
    try:
        report = diagnose(corpus_id, first, library, dump, out_dir, versions)
    except Exception as e:  # noqa: BLE001 - the comparison's failure must survive any fault in the diagnostics
        pytest.fail(f"{summary}\n  (diagnostics failed: {type(e).__name__}: {e})", pytrace=False)
    pytest.fail(report, pytrace=False)


def _mark(value: str | None, want: str) -> str:
    if value is None:
        return "missing"
    return "= ref" if value == want else value


def _damage(corpus_id: str, d: int, want: str, runs: list[DumpRun], out_dir: Path, row: dict[str, object]) -> list[str]:
    """A damage map for picture d when the text reruns captured a right and a wrong copy of it."""
    good = next((r for r in runs if r.hashes.get(d) == want and d in r.pictures), None)
    bad = next((r for r in runs if r.hashes.get(d) not in (None, want) and d in r.pictures), None)
    if good is None or bad is None or good.geometry is None:
        row["damage_map"] = "not captured: the reruns did not give both a right and a wrong copy"
        return []
    planes = damage_map(good.pictures[d], bad.pictures[d], good.geometry)
    path = out_dir / f"{corpus_id}.decode{d}.damage.json"
    out_dir.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps({"decode_index": d, "block": BLOCK, "planes": planes}, indent=1) + "\n", "utf-8")
    row["damage_map"] = str(path)
    summary = ", ".join(f"plane {p['plane']}: {p['differing_samples']} samples" for p in planes)
    return [f"    damage map ({summary}): {path}"]
