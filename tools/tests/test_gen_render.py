# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Tests of tests/oracles/mpv_capture.py and tools/goldens/gen_render.py (WI-1.575, chapter 14 §14.4.15).

mpv itself is not needed: these check the command line the capture builds, the frame -> --start rule, the device
choice, the libplacebo pin check, the deterministic PNG writer of the generator and the committed index.
"""

from __future__ import annotations

import json
import sys
from fractions import Fraction
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "tools"))
sys.path.insert(0, str(REPO / "tests" / "oracles"))
sys.path.insert(0, str(REPO / "tools" / "goldens"))

np = pytest.importorskip("numpy")

import gen_render  # noqa: E402
import imgdiff  # noqa: E402
import mpv_capture  # noqa: E402

GOLDEN = REPO / "tests" / "golden" / "render"


@pytest.mark.parametrize(
    ("frame", "fps", "start"),
    [
        (0, Fraction(30), "0.000000"),
        (10, Fraction(30), "0.333333"),
        (20, Fraction(30), "0.666667"),
        (3, Fraction(30000, 1001), "0.100100"),
        (90, Fraction(24), "3.750000"),
    ],
)
def test_start_seconds_six_decimals(frame: int, fps: Fraction, start: str) -> None:
    assert mpv_capture.start_seconds(frame, fps) == start


def test_command_line_sdr_and_hdr() -> None:
    sdr = mpv_capture.mpv_command("mpv", "sdr", "0.333333", "/tmp/s.sock", Path("in.mp4"), "llvmpipe")
    hdr = mpv_capture.mpv_command("mpv", "hdr", "0.333333", "/tmp/s.sock", Path("in.mp4"))
    for cmd in (sdr, hdr):
        for flag in ("--no-config", "--vo=gpu-next", "--gpu-api=vulkan", "--hwdec=no", "--dither=no", "--pause",
                     "--scale=bilinear", "--cscale=bilinear", "--dscale=bilinear", "--vd-lavc-film-grain=cpu",
                     "--hr-seek=yes", "--hr-seek-framedrop=no", "--hdr-compute-peak=no",
                     "--start=0.333333", "--input-ipc-server=/tmp/s.sock"):  # fmt: skip
            assert flag in cmd
        assert cmd[-1] == "in.mp4"
    assert "--tone-mapping=bt.2390" in sdr and "--gamut-mapping-mode=perceptual" in sdr
    assert "--screenshot-high-bit-depth=no" in sdr and "--screenshot-format=png" not in sdr
    assert "--vulkan-device=llvmpipe" in sdr
    assert "--tone-mapping=clip" in hdr and "--screenshot-high-bit-depth=yes" in hdr
    assert "--screenshot-format=png" in hdr
    assert not any(a.startswith("--vulkan-device") for a in hdr)


def test_pick_device() -> None:
    assert mpv_capture.pick_device(None, ["llvmpipe (LLVM 20.1.2, 256 bits)"]) == "llvmpipe (LLVM 20.1.2, 256 bits)"
    assert mpv_capture.pick_device(None, ["A", "B"]) is None
    assert mpv_capture.pick_device(None, []) is None
    assert mpv_capture.pick_device("B", ["A", "B"]) == "B"


def test_placebo_major_and_pin() -> None:
    assert mpv_capture.placebo_major("v7.349.0") == 7
    assert mpv_capture.placebo_major("7.349.0-dirty") == 7
    assert mpv_capture.pinned_placebo_major() == 7  # third_party/VERSIONS.md


def test_placebo_mismatch_exits_3(tmp_path: Path) -> None:
    fake = tmp_path / "mpv"
    fake.write_text("#!/bin/sh\necho 'mpv v0.38.0 Copyright'\necho 'libplacebo version: v6.338.2'\n")
    fake.chmod(0o755)
    src = tmp_path / "in.mp4"
    src.write_bytes(b"\0")
    argv = ["--mode", "sdr", "--frame", "0", "--fps", "30", "--mpv", str(fake), str(src), str(tmp_path / "o.png")]
    assert mpv_capture.main(argv) == mpv_capture.EXIT_PLACEBO
    assert not (tmp_path / "o.png").exists()


def test_usage_errors() -> None:
    assert mpv_capture.main(["--mode", "sdr", "--frame", "-1", "a", "b"]) == mpv_capture.EXIT_USAGE
    assert mpv_capture.main(["--mode", "xyz", "--frame", "0", "a", "b"]) == mpv_capture.EXIT_USAGE


@pytest.mark.parametrize(("depth", "tag"), [(8, "srgb"), (16, "pq")])
def test_encode_png_roundtrip_and_tag(tmp_path: Path, depth: int, tag: str) -> None:
    rng = np.random.default_rng(7)
    top = 255 if depth == 8 else 65535
    rgb = rng.integers(0, top + 1, size=(37, 53, 3), dtype=np.uint16 if depth == 16 else np.uint8)
    data = gen_render.encode_png(rgb, depth, tag)
    assert gen_render.encode_png(rgb, depth, tag) == data  # deterministic
    path = tmp_path / "x.png"
    path.write_bytes(data)
    pix, got_depth = imgdiff.read_png(path)
    assert got_depth == depth
    assert np.array_equal(pix, rgb)
    assert imgdiff.png_sdr_transfer(path) == ("srgb" if tag == "srgb" else "bt1886")
    if tag == "pq":
        assert b"cICP" + bytes([9, 16, 0, 1]) in data


def test_committed_index_matches_the_references() -> None:
    """render-parity.json names every reference of gen_render.REFS with its pixel hash and the libplacebo major."""
    idx = json.loads((GOLDEN / "render-parity.json").read_text(encoding="utf-8"))
    assert idx["libplacebo_major"] == mpv_capture.pinned_placebo_major()
    assert sorted(idx["goldens"]) == sorted(r.name for r in gen_render.REFS)
    for ref in gen_render.REFS:
        entry = idx["goldens"][ref.name]
        assert (entry["frame"], entry["target"], entry["source"]) == (ref.frame, ref.mode, ref.source)
        pix, depth = imgdiff.read_png(GOLDEN / ref.name)
        assert depth == (16 if ref.mode == "hdr" else 8)
        assert gen_render.pixel_sha256(pix[:, :, :3]) == entry["pixels_sha256"]
        if ref.crop is not None:
            assert entry["crop"] == list(ref.crop)
            assert pix.shape[:2] == (ref.crop[3], ref.crop[2])
        else:
            assert pix.shape[:2] == (entry["height"], entry["width"])
        assert (GOLDEN / ref.name).stat().st_size <= 2_000_000  # CLAUDE.md §5 golden cap
    nits = json.loads((GOLDEN / idx["nits_reference"]["file"]).read_text(encoding="utf-8"))
    assert nits["frames"][0]["max_cll_nits"] == pytest.approx(10000.0)
