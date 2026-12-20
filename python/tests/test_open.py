# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of ovt._core and the ovt package top level (chapter 12 §12.4, WI-4.540).

Part a tests the extension module directly; part b adds the object model of §12.4.2 on top. Inputs are the small
committed fixtures of core/tests/data/container_stream/ (OVT_TEST_DATA_DIR, set by CTest), so no corpus is needed.
"""

from __future__ import annotations

import gc
import json
import os
import pathlib
import threading

import numpy as np
import ovt
import pytest
from ovt import _core

DATA = pathlib.Path(os.environ.get("OVT_TEST_DATA_DIR", pathlib.Path(__file__).parents[2] / "core/tests/data"))
FIX = DATA / "container_stream"

# ovt.fb.Codec values (backbone §0.5.1)
H264, H265, AV1 = 1, 2, 3


def _fixture(name: str) -> pathlib.Path:
    p = FIX / name
    if not p.is_file():
        pytest.skip(f"fixture {p} not present")
    return p


def _stream(name: str, track: int = -1) -> _core.Stream:
    return _core.Stream.open(_core.Container.open(_core.File.open(str(_fixture(name)))), track)


def test_version_and_api() -> None:
    """Acceptance test 1. SPEC-ASSUMPTION(#1132): the wheel-facing import check of FR-API-008."""
    assert isinstance(ovt.__version__, str) and ovt.__version__.count(".") >= 2
    assert ovt.__version__ == _core.version_string()
    assert ovt.api_version[0] == 1 and len(ovt.api_version) == 3
    assert "platform" in ovt.build_info()
    assert _core.status_string(4) == "OVT_E_CORRUPT"


def test_container_tracks_tree_and_json() -> None:
    path = _fixture("h264.mp4")
    f = _core.File.open(str(path))
    assert f.size == path.stat().st_size and f.display_name == str(path)
    assert f.read(4, 4) == b"ftyp"
    c = _core.Container.open(f)
    assert c.format == "isobmff" and c.track_count >= 1 and c.size == f.size
    info = c.track_info(0)
    assert isinstance(info, _core.Buffer) and len(info) > 0
    assert memoryview(info).readonly
    assert json.loads(_core.fb_to_json(info, "TrackInfo"))["codec"] in ("H264", 1)
    c.expand_all()
    tree = json.loads(_core.fb_to_json(c.tree(), "ContainerTree"))
    assert "moov" in [b["fourcc"] for b in tree["root"]]


def test_open_fd_and_format() -> None:
    path = _fixture("hevc.265")
    fd = os.open(path, os.O_RDONLY)
    try:
        c = _core.Container.open(_core.File.open_fd(fd), "annexb", None, "h265")
        assert c.format == "annexb"
        assert _core.Stream.open(c).codec == H265
    finally:
        os.close(fd)  # take_ownership=False: the library duplicated it


@pytest.mark.parametrize(("name", "codec"), [("h264.264", H264), ("hevc.265", H265), ("av1.ivf", AV1)])
def test_index(name: str, codec: int) -> None:
    s = _stream(name)
    assert s.codec == codec and len(s.index()) == 0
    s.build_index()
    idx = json.loads(_core.fb_to_json(s.index(), "StreamIndex"))
    n = len(idx["frames"])
    assert n > 0 and len(idx["display_order"]) > 0 and s.rap_before(n - 1) >= 0


def test_unit_bytes_syntax_and_trace() -> None:
    s = _stream("hevc.265")
    s.build_index()
    idx = json.loads(_core.fb_to_json(s.index(), "StreamIndex"))
    sps = next(u for u in idx["units"] if u["type_name"] == "SPS_NUT")
    raw, rbsp = s.unit_bytes(sps["index"])
    assert 0 < len(rbsp) <= len(raw)
    tree = s.unit_syntax(sps["index"])
    assert "pic_width_in_luma_samples" in _core.fb_to_json(tree, "SyntaxNode")
    assert "pic_width_in_luma_samples" in _core.syntax_trace(tree)


def test_progress_callback_and_exception_cancels() -> None:
    seen: list[tuple[float, int, int, str]] = []
    s = _stream("h264.264")
    s.build_index(lambda *p: seen.append(p))
    assert all(len(p) == 4 and isinstance(p[3], str) for p in seen)

    class Stop(Exception):
        pass

    def boom(*_: object) -> None:
        raise Stop

    s2 = _stream("h264.264")
    try:
        s2.build_index(boom)
    except Stop:
        pass  # the callback ran: its exception replaced OVT_E_CANCELLED
    s2.build_index()  # the stream stays usable
    assert len(s2.index()) > 0


def test_errors_map_to_subclasses(tmp_path: pathlib.Path) -> None:
    """FR-API-103: a failed call raises the OvtError subclass of its status, with the diagnostic attached."""
    with pytest.raises(ovt.IOError) as ei:
        _core.File.open(str(tmp_path / "missing.mp4"))
    assert ei.value.status == "OVT_E_IO" and isinstance(ei.value, OSError)
    empty = tmp_path / "empty.bin"
    empty.write_bytes(b"")
    with pytest.raises(ovt.InvalidArgument):
        _core.File.open(str(empty))
    junk = tmp_path / "junk.bin"
    junk.write_bytes(b"\x00" * 64)
    with pytest.raises(ovt.OvtError) as ej:
        _core.Stream.open(_core.Container.open(_core.File.open(str(junk))))
    assert ej.value.status.startswith("OVT_E_")
    assert ej.value.diagnostic is None or isinstance(ej.value.diagnostic, dict)
    with pytest.raises(ovt.InvalidArgument):
        ovt.set_threads(-1)
    with pytest.raises(ValueError, match="unknown log level"):
        ovt.set_log_level("loud")


def test_picture_planes_zero_copy_and_lifetime() -> None:
    """Acceptance test 3: planes are read-only views whose base keeps the picture alive."""
    s = _stream("av1.ivf")
    s.build_index()
    dec = _core.Decoder.open(s)
    assert dec.id
    pic = dec.next()
    assert pic is not None and pic.id[1] == 0 and pic.chroma_format in (0, 1, 2, 3)
    y = pic.plane(0)
    assert y is not None and y.ndim == 2 and y.dtype in (np.uint8, np.uint16)
    assert y.flags.writeable is False
    with pytest.raises(ValueError):
        y[0, 0] = 1
    assert isinstance(y.base, _core.Picture)
    expected = int(np.array(y, dtype=np.int64).sum())
    del pic
    gc.collect()
    while dec.next() is not None:  # decode on: nothing the view points at is reused (D4 b)
        pass
    del dec
    gc.collect()
    assert int(y.sum(dtype=np.int64)) == expected
    assert y.strides[1] == y.itemsize and y.strides[0] >= y.shape[1] * y.itemsize
    again = _core.Decoder.open(s).frame(0)
    assert np.array_equal(again.plane(0), y)


def test_logger_receives_lines() -> None:
    lines: list[tuple[int, str, str]] = []
    ovt.set_logger(lambda level, module, msg: lines.append((level, module, msg)))
    try:
        ovt.set_log_level("trace")
        s = _stream("hevc.265")
        s.build_index()
    finally:
        ovt.set_log_level("warn")
        ovt.set_logger(None)
    assert all(isinstance(m, str) for _, _, m in lines)


def test_stream_busy_in_another_thread() -> None:
    """§12.4.2 thread rule: a second thread on a busy Stream raises RuntimeError."""
    s = _stream("hevc.mp4")
    started = threading.Event()
    release = threading.Event()

    def slow(*_: object) -> None:
        started.set()
        release.wait(5)

    t = threading.Thread(target=lambda: s.build_index(slow))
    t.start()
    if not started.wait(5):
        release.set()
        t.join()
        pytest.skip("the build reported no progress")
    try:
        with pytest.raises(RuntimeError, match="busy in another thread"):
            s.build_index()
    finally:
        release.set()
        t.join()


# ---- the §12.4.2 object model (WI-4.540 part b) ------------------------------------------------------------------


def test_open_container_tracks_and_tree() -> None:
    with ovt.open(_fixture("h264.mp4")) as c:
        assert c.format == "isobmff" and c.size == _fixture("h264.mp4").stat().st_size
        t = c.tracks[0]
        assert t.codec == "H264" and t.handler == "Video"
        assert "moov" in [b.fourcc for b in c.tree().root]
        assert json.dumps(c.tree_json(expand="none"))
    with pytest.raises(ValueError, match="closed"):
        _ = c.format


@pytest.mark.parametrize(
    ("name", "codec"), [("h264.264", "H264"), ("hevc.265", "H265"), ("av1.ivf", "AV1"), ("hevc.mp4", "H265")]
)
def test_frames_type_is_frametype_name(name: str, codec: str) -> None:
    """Acceptance test 2: s.frames[0].type is a str from FrameType."""
    with ovt.open(_fixture(name)) as c:
        s = c.video
        assert s.codec == codec
        frames = s.frames
        assert len(frames) > 0
        f0 = frames[0]
        assert isinstance(f0.type, str) and f0.type in {"I", "P", "B", "Key", "Inter", "IntraOnly", "Switch", "Unknown"}
        assert f0.id.display_index == 0 and frames[-1].id.display_index == len(frames) - 1
        idx = s.index()
        assert idx.codec == codec and json.loads(idx.to_json())["codec"] == codec


def test_object_model_units_and_pictures() -> None:
    with ovt.open(_fixture("hevc.265"), format="annexb") as c:
        s = c.video
        sps = next(s.units(type="SPS_NUT"))
        assert sps.raw and sps.header is not None
        w = sps.header.find("pic_width_in_luma_samples")
        assert w is not None and isinstance(w.value, int) and w.value > 0
        assert sps.header.to_dict()["name"] == sps.header.name and "pic_width" in sps.trace()
    with ovt.open(_fixture("av1.ivf")) as c:
        s = c.video
        pic = s.picture(0)
        assert pic.y.flags.writeable is False and pic.id[1] == 0
        assert np.array_equal(s.picture(s.index().display_order[0], order="decode").y, pic.y)
        assert sum(1 for _ in s.decoder()) == len(s.frames)
        seen: list[ovt.Progress] = []
        s.index(rebuild=True, progress=seen.append)
        assert all(isinstance(p, ovt.Progress) for p in seen)
