#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Render parity references (chapter 14 §14.4.15, WI-1.575): mpv captures and the nits reference.

    python -I tools/goldens/gen_render.py [--out tests/golden/render] [--corpora-dir DIR] [--generate-syn]
        [--mpv PATH] [--work-dir DIR]

Runs in the oracle image (pinned mpv/libplacebo, ffmpeg, Xvfb, lavapipe). Captures each reference with
tests/oracles/mpv_capture.py, re-encodes it deterministically (Paeth, zlib 9, no alpha, sRGB or cICP 9,16,0,1 tag),
writes the nits_reference.py output of pq_patches_1000 f0 and the index render-parity.json read by
render/tests/test_render_parity.cpp. Regenerate only when libplacebo is bumped.

Exit status: 0 done; 1 a capture or reference step failed; 2 usage; 4 a needed tool or input is missing.
"""

from __future__ import annotations

import argparse
import contextlib
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib
from collections.abc import Iterator
from dataclasses import dataclass
from pathlib import Path

import numpy as np

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "tools"))
import imgdiff  # noqa: E402

MPV_CAPTURE = REPO / "tests" / "oracles" / "mpv_capture.py"
NITS_REFERENCE = REPO / "tests" / "oracles" / "normalize" / "nits_reference.py"
SYNTH = REPO / "tests" / "corpora" / "synthetic" / "generate.py"
PATTERNS = REPO / "tests" / "corpora" / "patterns"

EXIT_OK, EXIT_STEP, EXIT_USAGE, EXIT_MISSING = 0, 1, 2, 4


@dataclass(frozen=True)
class Ref:
    name: str  # tests/golden/render/<name>
    source: str  # "pattern:<file>" or "corpus:<id>"
    frame: int
    mode: str  # sdr | hdr
    crop: tuple[int, int, int, int] | None = None  # x, y, w, h of the capture that is kept (None = whole frame)


# SPEC-ASSUMPTION(#1117): no Git LFS. The 16-bit PQ capture of the 1080p mandelbrot stream does not compress below the
# 2 MB golden cap (CLAUDE.md §5; about
# 6 MB whole), so its reference keeps an 800x450 centre rectangle; the test compares the same rectangle of OVT's export.
CENTRE_800X450_1080P = (560, 315, 800, 450)
REFS = (
    Ref("syn_pat_pq_patches_1000_f0_sdr.png", "pattern:pq_patches_1000.mp4", 0, "sdr"),
    Ref("syn_pat_pq_patches_1000_f0_hdr.png", "pattern:pq_patches_1000.mp4", 0, "hdr"),
    Ref("syn_h265_main10_pq_hdr_f10_sdr.png", "corpus:syn_h265_main10_pq_hdr", 10, "sdr"),
    Ref("syn_h265_main10_pq_hdr_f10_hdr.png", "corpus:syn_h265_main10_pq_hdr", 10, "hdr", CENTRE_800X450_1080P),
)
NITS_REF = ("syn_pat_pq_patches_1000_f0.nits.json", "pattern:pq_patches_1000.mp4", 0)


class StepError(Exception):
    """A capture or reference step failed."""


class MissingInput(Exception):
    """A tool or an input file is missing."""


# ---- PNG writer -------------------------------------------------------------------------------------------------------


def _paeth_filter(rows: np.ndarray, bpp: int) -> np.ndarray:
    """PNG filter type 4 over every row: (H, row_bytes) uint8 -> (H, row_bytes) uint8."""
    x = rows.astype(np.int16)
    a = np.zeros_like(x)
    a[:, bpp:] = x[:, :-bpp]
    b = np.zeros_like(x)
    b[1:, :] = x[:-1, :]
    c = np.zeros_like(x)
    c[1:, bpp:] = x[:-1, :-bpp]
    p = a + b - c
    pa, pb, pc = np.abs(p - a), np.abs(p - b), np.abs(p - c)
    pred = np.where((pa <= pb) & (pa <= pc), a, np.where(pb <= pc, b, c))
    return ((x - pred) & 0xFF).astype(np.uint8)


def encode_png(rgb: np.ndarray, depth: int, tag: str) -> bytes:
    """(H, W, 3) uint8 (depth 8) or uint16 (depth 16) -> PNG bytes with an sRGB or cICP PQ tag."""
    height, width, _ = rgb.shape
    if depth == 16:
        rows = rgb.astype(">u2").view(np.uint8).reshape(height, width * 6)
    else:
        rows = rgb.astype(np.uint8).reshape(height, width * 3)
    filtered = _paeth_filter(rows, 6 if depth == 16 else 3)
    raw = np.concatenate([np.full((height, 1), 4, dtype=np.uint8), filtered], axis=1).tobytes()

    def chunk(ctype: bytes, body: bytes) -> bytes:
        return struct.pack(">I", len(body)) + ctype + body + struct.pack(">I", zlib.crc32(ctype + body) & 0xFFFFFFFF)

    ihdr = struct.pack(">IIBBBBB", width, height, depth, 2, 0, 0, 0)
    tag_chunk = chunk(b"sRGB", b"\x00") if tag == "srgb" else chunk(b"cICP", bytes([9, 16, 0, 1]))
    return (
        imgdiff.PNG_SIGNATURE
        + chunk(b"IHDR", ihdr)
        + tag_chunk
        + chunk(b"IDAT", zlib.compress(raw, 9))
        + chunk(b"IEND", b"")
    )


def pixel_sha256(rgb: np.ndarray) -> str:
    return hashlib.sha256(
        np.ascontiguousarray(rgb).astype(">u2" if rgb.dtype == np.uint16 else np.uint8).tobytes()
    ).hexdigest()


# ---- steps ------------------------------------------------------------------------------------------------------------


def resolve_input(source: str, corpora: Path | None, generate_syn: bool) -> Path:
    kind, _, name = source.partition(":")
    if kind == "pattern":
        return PATTERNS / name
    if corpora is None:
        raise MissingInput(f"{name}: --corpora-dir is required for corpus inputs")
    entry = corpora / name
    ok = entry / ".ok"
    if not ok.is_file() and generate_syn:
        res = subprocess.run([sys.executable, "-I", str(SYNTH), "--only", name, "--out", str(corpora)], check=False)
        if res.returncode != 0:
            raise StepError(f"generate.py --only {name} exited {res.returncode}")
    if not ok.is_file():
        raise MissingInput(f"{name}: not in {corpora} (fetch or generate it, or pass --generate-syn)")
    record = json.loads(ok.read_text(encoding="utf-8") or "{}") if ok.stat().st_size else {}
    primary = record.get("primary") if isinstance(record, dict) else None
    if primary:
        return entry / primary
    mp4 = sorted(entry.glob("*.mp4"))
    if not mp4:
        raise MissingInput(f"{name}: no .mp4 in {entry}")
    return mp4[0]


def capture(ref: Ref, src: Path, out: Path, mpv: str, work: Path) -> tuple[dict[str, object], dict[str, object]]:
    shot = work / f"{ref.name}.mpv.png"
    cmd = [sys.executable, "-I", str(MPV_CAPTURE), "--mode", ref.mode, "--frame", str(ref.frame), "--mpv", mpv]
    cmd += [str(src), str(shot)]
    res = subprocess.run(cmd, check=False, capture_output=True, text=True)
    if res.returncode != 0:
        raise StepError(f"{ref.name}: mpv_capture.py exited {res.returncode}\n{res.stderr[-3000:]}")
    info = json.loads(res.stdout.strip().splitlines()[-1])
    pix, depth = imgdiff.read_png(shot)
    if pix.shape[2] == 1:
        pix = np.repeat(pix, 3, axis=2)
    full_w, full_h = int(pix.shape[1]), int(pix.shape[0])
    rgb = pix[:, :, :3]
    if ref.crop is not None:
        x, y, w, h = ref.crop
        if x + w > full_w or y + h > full_h:
            raise StepError(f"{ref.name}: crop {ref.crop} outside the {full_w}x{full_h} capture")
        rgb = rgb[y : y + h, x : x + w]
    if ref.mode == "hdr" and depth != 16:
        raise StepError(f"{ref.name}: mpv wrote a {depth}-bit PNG for the PQ target")
    tag = "srgb" if ref.mode == "sdr" else "pq"
    if ref.mode == "sdr" and depth != 8:
        raise StepError(f"{ref.name}: mpv wrote a {depth}-bit PNG for the SDR target")
    (out / ref.name).write_bytes(encode_png(rgb, depth, tag))
    entry: dict[str, object] = {
        "source": ref.source,
        "frame": ref.frame,
        "target": ref.mode,
        "width": full_w,
        "height": full_h,
        "bit_depth": depth,
        "start": info.get("start"),
        "pixels_sha256": pixel_sha256(rgb),
    }
    if ref.crop is not None:
        entry["crop"] = list(ref.crop)
    return entry, info


def nits_reference(src: Path, frame: int, out: Path, ffmpeg: str) -> None:
    """SPEC-ASSUMPTION(#1116): nits_reference.py (WI-0.555) reads Y4M, so the frame is decoded by ffmpeg first."""
    dec = subprocess.run(
        [ffmpeg, "-v", "error", "-i", str(src), "-vf", f"select=eq(n\\,{frame})", "-fps_mode", "passthrough",
         "-frames:v", "1", "-strict", "-1", "-f", "yuv4mpegpipe", "-"],
        check=False, capture_output=True,
    )  # fmt: skip
    if dec.returncode != 0:
        raise StepError(f"ffmpeg decode of {src} frame {frame} failed: {dec.stderr.decode(errors='replace')[-2000:]}")
    res = subprocess.run(
        [sys.executable, "-I", str(NITS_REFERENCE), "-", "--frame", "0", "-o", str(out)],
        input=dec.stdout, check=False, capture_output=True,
    )  # fmt: skip
    if res.returncode != 0:
        raise StepError(f"nits_reference.py exited {res.returncode}: {res.stderr.decode(errors='replace')}")


@contextlib.contextmanager
def x_display() -> Iterator[None]:
    """A private Xvfb server as $DISPLAY when none is set (mpv's Vulkan context needs an X11 window).

    Xvfb is started directly with -displayfd (a free display number, no xauth needed, unlike xvfb-run).
    """
    if os.environ.get("DISPLAY"):
        yield
        return
    if shutil.which("Xvfb") is None:
        raise MissingInput("no $DISPLAY and no Xvfb")
    read_fd, write_fd = os.pipe()
    proc = subprocess.Popen(
        ["Xvfb", "-displayfd", str(write_fd), "-screen", "0", "1920x1080x24", "-nolisten", "tcp"],
        pass_fds=(write_fd,), stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    )  # fmt: skip
    os.close(write_fd)
    try:
        with os.fdopen(read_fd) as fh:
            number = fh.readline().strip()
        if not number.isdigit():
            raise MissingInput("Xvfb did not report a display number")
        os.environ["DISPLAY"] = f":{number}"
        yield
    finally:
        os.environ.pop("DISPLAY", None)
        proc.terminate()
        proc.wait(timeout=10)


def ffmpeg_version(ffmpeg: str) -> str:
    out = subprocess.run([ffmpeg, "-hide_banner", "-version"], check=True, capture_output=True, text=True).stdout
    m = re.match(r"ffmpeg version (\S+)", out)
    return m.group(1) if m else out.splitlines()[0]


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n", 1)[0])
    ap.add_argument("--out", type=Path, default=REPO / "tests" / "golden" / "render")
    ap.add_argument("--corpora-dir", type=Path, default=None)
    ap.add_argument("--generate-syn", action="store_true", help="generate missing syn_ inputs with generate.py")
    ap.add_argument("--mpv", default=os.environ.get("OVT_ORACLE_MPV", "mpv"))
    ap.add_argument("--ffmpeg", default=os.environ.get("OVT_ORACLE_FFMPEG", "ffmpeg"))
    ap.add_argument("--work-dir", type=Path, default=None)
    try:
        args = ap.parse_args(argv)
    except SystemExit as exc:
        return EXIT_USAGE if exc.code not in (0, None) else EXIT_OK
    for tool in (args.mpv, args.ffmpeg):
        if shutil.which(tool) is None:
            print(f"gen_render.py: {tool} not found", file=sys.stderr)
            return EXIT_MISSING
    args.out.mkdir(parents=True, exist_ok=True)
    work = args.work_dir or Path(tempfile.mkdtemp(prefix="gen_render_"))
    work.mkdir(parents=True, exist_ok=True)
    index_path = args.out / "render-parity.json"
    index: dict[str, object] = {}
    goldens: dict[str, object] = {}
    info: dict[str, object] = {}
    try:
        with x_display():
            for ref in REFS:
                src = resolve_input(ref.source, args.corpora_dir, args.generate_syn)
                goldens[ref.name], info = capture(ref, src, args.out, args.mpv, work)
                print(f"{ref.name}: {goldens[ref.name]}", file=sys.stderr)
        nits_reference(resolve_input(NITS_REF[1], None, False), NITS_REF[2], args.out / NITS_REF[0], args.ffmpeg)
    except MissingInput as exc:
        print(f"gen_render.py: {exc}", file=sys.stderr)
        return EXIT_MISSING
    except StepError as exc:
        print(f"gen_render.py: {exc}", file=sys.stderr)
        return EXIT_STEP
    if info:
        placebo = str(info["libplacebo"])
        index.update(
            {
                "mpv": info["mpv"],
                "libplacebo": placebo,
                "libplacebo_major": int(re.match(r"v?(\d+)", placebo).group(1)),  # type: ignore[union-attr]
                "vulkan_device": info.get("vulkan_device"),
                "ffmpeg": ffmpeg_version(args.ffmpeg),
                "generator": "tools/goldens/gen_render.py",
            }
        )
    index["goldens"] = dict(sorted(goldens.items()))
    index["nits_reference"] = {"file": NITS_REF[0], "source": NITS_REF[1], "frame": NITS_REF[2]}
    index_path.write_text(json.dumps(index, indent=1, sort_keys=True) + "\n", encoding="utf-8")
    return EXIT_OK


if __name__ == "__main__":
    sys.exit(main())
