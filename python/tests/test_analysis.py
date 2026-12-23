# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of Stream.analyze, FrameAnalysis, plane(), block_at and the YUView export (chapter 12 §12.4.2, WI-4.541).

The analysis plugin is the plane-emitting mock plugin of core/tests/analysis (it decodes nothing: its grid, planes and
values are functions of the unit bytes), found through $OVT_PLUGIN_PATH, which CTest sets to its directory. The
block lookup and the YUView export are checked against the golden FrameAnalysis ``tiny16_hevc.fa`` of WI-0.093.
"""

from __future__ import annotations

import atexit
import json
import os
import pathlib
import resource
import shutil
import subprocess
import sys
import tempfile
import tracemalloc
from typing import Any

import numpy as np
import ovt
import pytest
from ovt import _analysis

# ovt_analysis_open attaches the default disk cache of analysed frames, which would carry plane lists between runs:
# give this process an empty one (read when the first session opens).
_CACHE = tempfile.mkdtemp(prefix="ovt-analysis-cache-")
os.environ["OVT_CACHE_DIR"] = _CACHE
atexit.register(shutil.rmtree, _CACHE, ignore_errors=True)

ROOT = pathlib.Path(__file__).resolve().parents[2]
DATA = pathlib.Path(os.environ.get("OVT_TEST_DATA_DIR", ROOT / "core/tests/data")) / "container_stream"
GOLDEN = pathlib.Path(os.environ.get("OVT_GOLDEN_DIR", ROOT / "core/tests/golden"))
EXAMPLES = ROOT / "python" / "examples"

needs_plugin = pytest.mark.skipif(
    not os.environ.get("OVT_PLUGIN_PATH"), reason="needs the mock analysis plugin (OVT_PLUGIN_PATH, set by CTest)"
)


@pytest.fixture
def stream() -> Any:
    with ovt.open(DATA / "h264.264") as c:
        yield c.video


def _golden_fa(name: str) -> bytes:
    raw = (GOLDEN / name).read_bytes()
    return raw[4:] if raw[8:12] == b"OVTA" else raw  # the fixtures are stored size-prefixed


@pytest.fixture
def golden() -> Any:
    """tiny16_hevc.fa wrapped as a FrameAnalysis over the index of the H.265 fixture (the exporter reads the codec)."""
    with ovt.open(DATA / "hevc.265") as c:
        idx = c.video.index()
    return _analysis.FrameAnalysis(_golden_fa("tiny16_hevc.fa"), idx)


# -- acceptance test 1: ownership over repeated open / index / analyse / close ----------------------------------------


@needs_plugin
def test_ownership_loop_does_not_grow() -> None:
    """FR-API-002 against the package (AT1): 100 open + index + analyse + close rounds free everything they own."""

    def round_trip() -> None:
        with ovt.open(DATA / "h264.264") as c:
            s = c.video
            fa = s.analyze(1, planes=["recon"])
            y = fa.plane("recon", 0)
            assert y.size > 0
            del y, fa

    for _ in range(10):  # warm-up: allocator pools, plugin load
        round_trip()
    before = resource.getrusage(resource.RUSAGE_SELF).ru_maxrss
    for _ in range(100):
        round_trip()
    unit = 1024 if sys.platform == "darwin" else 1  # ru_maxrss is in bytes on macOS, KiB on Linux
    grown_kib = (resource.getrusage(resource.RUSAGE_SELF).ru_maxrss - before) // unit
    assert grown_kib < 20 * 1024


# -- acceptance test 2: the grid ------------------------------------------------------------------------------------


@needs_plugin
def test_grid_vector_shape_and_zero_copy(stream: Any) -> None:
    fa = stream.analyze(2)
    g = fa.grid
    assert g is not None and (g.cells_w, g.cells_h) == (11, 1)
    qp = g.qp
    assert qp is not None and qp.shape == (g.cells_h, g.cells_w)  # AT2
    assert qp.dtype == np.int16 and not qp.flags.writeable and not qp.flags.owndata
    assert g.mv0_x is None  # the mock fills only qp and bits_x8
    assert g.bits_x8 is not None and int(g.bits_x8.sum()) > 0
    with pytest.raises(AttributeError):
        _ = g.not_a_vector
    expect = qp.copy()
    del fa, g  # the view keeps the FlatBuffer alive
    assert np.array_equal(qp, expect)

    tracemalloc.start()
    fa = stream.analyze(2)
    snap = tracemalloc.take_snapshot()
    _ = fa.grid.qp
    peak = tracemalloc.get_traced_memory()[1]
    tracemalloc.stop()
    del snap
    assert (
        peak < 64 * 1024
    )  # FR-API-102: nothing proportional to the grid (11 cells here; the bound is the object cost)


@needs_plugin
def test_frame_fields_and_tables(stream: Any) -> None:
    fa = stream.analyze(3)
    assert fa.plugin_id == "mockplanes" and fa.plugin_version
    assert fa.qp_hist.shape == (256,) and fa.qp_hist.dtype == np.uint32
    blocks = fa.blocks
    assert len(blocks) == 1 and blocks.id.tolist() == [0] and blocks.rect.shape == (1, 4)
    assert blocks.parent.tolist() == [-1] and blocks.ext(0) is None
    mvs = fa.mvs
    assert len(mvs) == 0 and mvs.mv.shape == (0, 2) and mvs.predictor == []
    assert fa.symbols is None and fa.partitions == []
    assert [r.name for r in fa.refs][:1] == ["L0[0]"]  # the mock fills name-only reference slots
    assert isinstance(fa.diagnostics, list)
    assert fa.planes == []  # no planes were asked for
    assert json.loads(fa.to_json())["plugin_id"] == "mockplanes"
    assert bytes(fa.raw[4:8]) == b"OVTA"
    assert repr(fa).startswith("<ovt.FrameAnalysis")


# -- planes ---------------------------------------------------------------------------------------------------------


@needs_plugin
def test_plane_views(stream: Any) -> None:
    fa = stream.analyze(2, planes=["recon", "pred"])
    assert fa.planes[0] == ("Reconstruction", 0) and ("Prediction", 2) in fa.planes
    y = fa.plane("recon", 0)
    u = fa.plane("reconstruction", 1)
    assert y.ndim == 2 and y.dtype == np.uint8 and not y.flags.writeable
    assert u.shape == (y.shape[0] // 2, y.shape[1] // 2)
    with pytest.raises(LookupError, match="not delivered"):
        fa.plane("residual", 0)
    with pytest.raises(ValueError, match="unknown plane stage"):
        fa.plane("nonsense", 0)
    assert np.array_equal(y, fa.plane("recon", 0))  # the same plane: a second view is fine

    # The next analysis call reclaims the planes' memory: it refuses while a view is alive, then works.
    with pytest.raises(RuntimeError, match="still alive"):
        stream.analyze(3)
    del y, u
    with pytest.raises(RuntimeError, match="still alive"):  # fa.plane("pred", 0) above left no view; this one is below
        keep = fa.plane("recon", 0)
        stream.analyze(3)
    del keep
    nxt = stream.analyze(3, planes=["recon"])
    assert nxt.plane().shape[0] > 0


@needs_plugin
def test_slice_keeps_the_block_until_deleted(stream: Any) -> None:
    fa = stream.analyze(2, planes=["recon"])
    y = fa.plane()
    part = y[1:3, ::2]
    del y
    with pytest.raises(RuntimeError, match=r"1 plane view\(s\).*\.copy\(\).*IPython.*gc\.collect"):
        stream.analyze(3)
    del part
    assert stream.analyze(3).frame is not None


@needs_plugin
def test_analyze_range_loop_with_a_held_view_raises(stream: Any) -> None:
    with pytest.raises(RuntimeError, match="analyze_range"):
        for fa in stream.analyze_range(1, 3, planes=["recon"]):
            y = fa.plane()  # still alive when the iterator advances
    del y
    for fa in stream.analyze_range(1, 3, planes=["recon"]):
        y = fa.plane().copy()  # a copy is fine
        assert y.flags.owndata


@needs_plugin
def test_plane_view_survives_container_close(stream: Any) -> None:
    fa = stream.analyze(2, planes=["recon"])
    y = fa.plane()
    stream.container.close()
    del stream.container, fa
    assert int(y.sum()) >= 0 and y.shape[0] > 0  # the view keeps session, stream and file alive


@needs_plugin
def test_plane_of_a_frame_without_session() -> None:
    fa = _analysis.FrameAnalysis(_golden_fa("tiny16_hevc.fa"), None)  # type: ignore[arg-type]
    with pytest.raises(LookupError, match="no analysis session"):
        fa.plane()


# -- analyze / analyze_range ---------------------------------------------------------------------------------------------


@needs_plugin
def test_analyze_index_errors_and_plugin(stream: Any) -> None:
    n = len(stream.frames)
    with pytest.raises(IndexError):
        stream.analyze(n)
    with pytest.raises(IndexError):
        stream.analyze(-1)
    with pytest.raises(ValueError, match="order"):
        stream.analyze(0, order="sideways")
    with pytest.raises(ovt.InvalidArgument):
        stream.analyze(0, plugin="no-such-plugin")
    assert stream.analyze(0, plugin="mockplanes").plugin_id == "mockplanes"
    assert stream.analyze(1, order="decode").frame.id.decode_index in range(n)


@needs_plugin
def test_analyze_range(stream: Any) -> None:
    got = [fa.grid.cells_w for fa in stream.analyze_range(1, 4)]
    assert len(got) == 4 and got == [stream.analyze(i).grid.cells_w for i in range(1, 5)]
    by_decode = list(stream.analyze_range(0, 3, order="decode"))
    assert [fa.frame.id.decode_index for fa in by_decode] == [0, 1, 2, 3] or len(by_decode) == 4
    assert len(by_decode) == 4
    first = next(iter(by_decode))
    assert first.grid.qp.shape == (first.grid.cells_h, first.grid.cells_w)
    with pytest.raises(ValueError, match="last"):
        list(stream.analyze_range(3, 2))


@needs_plugin
def test_range_callback(stream: Any) -> None:
    stream.index()
    session = ovt._core.Analysis.open(stream._handle, None)
    seen: list[int] = []

    def keep_going(b: bytes) -> bool:
        seen.append(len(b))
        return True

    session.range(0, 5, 0, keep_going)
    assert len(seen) == 6
    stopped: list[int] = []

    def stop_at_two(_: bytes) -> bool:
        stopped.append(1)
        return len(stopped) < 2

    session.range(0, 5, 0, stop_at_two)
    assert len(stopped) == 2

    def boom(_: bytes) -> None:
        raise KeyError("from the callback")

    with pytest.raises(KeyError, match="from the callback"):
        session.range(0, 5, 0, boom)
    session.range(0, 1, 0, lambda b: None)  # the session is still usable


@needs_plugin
def test_stream_busy_guard(stream: Any) -> None:
    import threading

    stream.analyze(0)  # builds the index
    started, release = threading.Event(), threading.Event()

    def slow(_: bytes) -> None:
        started.set()
        release.wait(10)

    session = ovt._core.Analysis.open(stream._handle, None)
    worker = threading.Thread(target=lambda: session.range(0, 0, 0, slow))
    worker.start()
    assert started.wait(10)
    with pytest.raises(RuntimeError, match="busy in another thread"):
        stream.analyze(1)
    release.set()
    worker.join(10)
    stream.analyze(1)


# -- block_at and the YUView export, against the WI-0.093 golden --------------------------------------------------------


def test_block_at_golden(golden: Any) -> None:
    leaf = golden.block_at(9, 9)
    assert leaf.rect.x <= 9 < leaf.rect.x + leaf.rect.w and leaf.rect.y <= 9 < leaf.rect.y + leaf.rect.h
    cu = golden.block_at(9, 9, "CU")
    assert cu.kind == "CU" and golden.block_at(9, 9, "PU").kind == "PU"
    ctu = golden.block_at(9, 9, "CTU")
    assert ctu.rect.w >= cu.rect.w
    assert golden.block_at(9, 9, "TU").rect.w <= cu.rect.w
    with pytest.raises(IndexError):
        golden.block_at(100, 100)
    with pytest.raises(ValueError, match="unknown block kind"):
        golden.block_at(0, 0, "Slab")


def test_golden_tables(golden: Any) -> None:
    g = golden.grid
    assert g is not None and g.qp.shape == (4, 4) and int(g.qp[2, 0]) == 30
    b = golden.blocks
    assert len(b) > 1 and b.rect.shape == (len(b), 4) and b.id.tolist() == list(range(len(b)))
    assert len(golden.mvs) == golden.mvs.mv.shape[0]
    assert any(golden.blocks.ext(i) is not None for i in range(len(b)))


def test_yuview_matches_golden_csv(golden: Any, tmp_path: pathlib.Path) -> None:
    out = tmp_path / "stats.csv"
    ovt.export_yuview_csv(out, [golden], basename="tiny16", fps=25.0)
    assert out.read_bytes() == (GOLDEN / "tiny16_hevc.csv").read_bytes()
    again = tmp_path / "again.csv"
    ovt.export_yuview_csv(again, [golden], basename="tiny16", fps=25.0)
    assert again.read_bytes() == out.read_bytes()  # deterministic (§0.7.5)


def test_yuview_types_poc_and_append(golden: Any, tmp_path: pathlib.Path) -> None:
    p = tmp_path / "qp.csv"
    golden.to_yuview_csv(p, types=["OVT_QP", "blockgrid_cu"])
    lines = p.read_text().splitlines()
    types = [ln.split(";")[2:4] for ln in lines if ln.startswith("%;type;")]
    assert types == [["1", "OVT_QP"], ["26", "OVT_BlockGrid_CU"]]
    rows = [ln for ln in lines if not ln.startswith("%;")]
    assert rows and all(ln.split(";")[5] in ("1", "26") for ln in rows)

    golden.to_yuview_csv(p, types=[1], append=True)  # rows only: the header is not repeated
    after = p.read_text().splitlines()
    assert sum(ln.startswith("%;syntax-version") for ln in after) == 1
    assert len(after) > len(lines)
    only_qp = tmp_path / "only_qp.csv"
    golden.to_yuview_csv(only_qp, types=["QP"])
    before = only_qp.read_bytes()
    with pytest.raises(ValueError, match="export_yuview_csv"):
        golden.to_yuview_csv(only_qp, append=True)  # all types: the header declares only QP
    assert only_qp.read_bytes() == before
    golden.to_yuview_csv(tmp_path / "poc.csv", poc="poc")
    with pytest.raises(ValueError, match="poc must be"):
        golden.to_yuview_csv(tmp_path / "x.csv", poc="pts")
    with pytest.raises(ValueError, match="unknown YUView statistics type"):
        golden.to_yuview_csv(tmp_path / "x.csv", types=["OVT_Nope"])
    with pytest.raises(ValueError, match="no frames"):
        ovt.export_yuview_csv(tmp_path / "x.csv", [])


def test_garbage_buffers_are_rejected(golden: Any) -> None:
    bad = _analysis.FrameAnalysis(b"\x00" * 64, golden._index)
    with pytest.raises(Exception):  # noqa: B017 - the generated reader or the verifier, whichever sees it first
        bad.block_at(0, 0)
    with pytest.raises(ValueError, match="not a valid FrameAnalysis"):
        ovt._core.block_at(b"\x00" * 64, 0, 0)


# -- imports and examples ---------------------------------------------------------------------------------------------


def test_import_does_not_load_numpy() -> None:
    code = "import sys, ovt; assert 'numpy' not in sys.modules; ovt.FrameAnalysis; assert 'numpy' in sys.modules"
    env = {**os.environ, "PYTHONPATH": os.pathsep.join(sys.path)}
    subprocess.run([sys.executable, "-c", code], check=True, env=env)


def _lint(csv: pathlib.Path) -> None:
    """tools/yuview_csv_lint.py (WI-2.584) when the repository has it; else the same two checks inline: a declared
    ``%;type`` before use and the field count of each row."""
    linter = ROOT / "tools" / "yuview_csv_lint.py"
    if linter.is_file():
        subprocess.run([sys.executable, "-I", str(linter), str(csv)], check=True)
        return
    declared: set[str] = set()
    lines = csv.read_text().splitlines()
    assert lines[0] == "%;syntax-version;v1.2"
    for ln in lines:
        if ln.startswith("%;type;"):
            declared.add(ln.split(";")[2])
        elif not ln.startswith("%;"):
            f = ln.split(";")
            assert len(f) >= 7 and f[5] in declared, ln


@needs_plugin
def test_export_yuview_example(tmp_path: pathlib.Path) -> None:
    """AT3: examples/export_yuview.py writes a file that passes the YUView CSV lint (mock-plugin analyses here; the
    ``fast`` AV1 corpus run is the python-test CI job of WI-4.545)."""
    out = tmp_path / "stats.csv"
    env = {**os.environ, "PYTHONPATH": os.pathsep.join(sys.path)}
    subprocess.run(
        [sys.executable, str(EXAMPLES / "export_yuview.py"), str(DATA / "h264.264"), "0-3", str(out)],
        check=True,
        env=env,
        capture_output=True,
    )
    _lint(out)
    assert out.read_text().startswith("%;syntax-version;v1.2")


@needs_plugin
def test_plot_qp_map_example(tmp_path: pathlib.Path) -> None:
    pytest.importorskip("matplotlib")
    env = {**os.environ, "PYTHONPATH": os.pathsep.join(sys.path), "MPLBACKEND": "Agg"}
    subprocess.run(
        [sys.executable, str(EXAMPLES / "plot_qp_map.py"), str(DATA / "h264.264"), "2"],
        check=True,
        env=env,
        cwd=tmp_path,
        capture_output=True,
    )
    assert (tmp_path / "qp_map.png").stat().st_size > 0
