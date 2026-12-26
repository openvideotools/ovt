# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Round trip of the sidecar protocol (chapter 9 §9.7.2-§9.7.4) against a fake host (WI-4.305 step 3).

The fake host does what core/src/metrics/sidecar/sidecar_host.cpp does: it creates the POSIX shared-memory
objects with the ovt_ShmFrameHeader, starts the sidecar with OVT_SIDECAR_PROTOCOL=1, and exchanges JSON Lines.
The ColorVideoVDP cases run only where ``pycvvdp`` imports (``pip install .[cvvdp]``).
"""

from __future__ import annotations

import _posixshmem
import json
import math
import os
import struct
import subprocess
import sys
from pathlib import Path

import numpy as np
import pytest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from ovt_sidecar import FrameView, map_blocks, open_shm_frame  # noqa: E402
from ovt_sidecar._shm import map_shm  # noqa: E402

HEADER = struct.Struct("<8s13IB3s")
DOMAINS = {"code_value": 0, "linear_light": 1}


class ShmObject:
    def __init__(self, name: str, size: int) -> None:
        self.name = name
        self.map = map_shm(name, True, create_size=size)

    @property
    def url(self) -> str:
        return "shm://" + self.name

    def close(self) -> None:
        try:
            self.map.close()
        finally:
            _posixshmem.shm_unlink(self.name)


def frame_layout(width: int, height: int, planes: int, itemsize: int, chroma: int, domain: str):
    """(offsets, strides, sizes) with every row padded to 64 bytes, as a host may lay them out."""
    offsets, strides, sizes, at = [], [], [], 64
    for i in range(planes):
        sub = domain == "code_value" and i > 0
        w = (width + 1) >> 1 if sub and chroma in (1, 2) else width
        h = (height + 1) >> 1 if sub and chroma == 1 else height
        stride = (w * itemsize + 63) // 64 * 64
        offsets.append(at)
        strides.append(stride)
        sizes.append((h, w))
        at += stride * h
    return offsets, strides, sizes, at


def write_frame(obj: ShmObject, planes: list[np.ndarray], *, width, height, bit_depth, domain, chroma, frame):
    dtype = planes[0].dtype
    offsets, strides, sizes, _ = frame_layout(width, height, len(planes), dtype.itemsize, chroma, domain)
    pad = [0] * (3 - len(planes))
    obj.map[:64] = HEADER.pack(
        b"OVTSHM01",
        width,
        height,
        len(planes),
        1 if dtype == np.float32 else 0,
        bit_depth,
        DOMAINS[domain],
        *(offsets + pad),
        *(strides + pad),
        frame,
        chroma,
        b"\0\0\0",
    )
    for p, off, stride, (h, w) in zip(planes, offsets, strides, sizes):
        assert p.shape == (h, w)
        view = np.ndarray((h, w), dtype=dtype, buffer=obj.map, offset=off, strides=(stride, dtype.itemsize))
        view[:] = p
        del view


class FakeHost:
    def __init__(
        self,
        tmp_name: str,
        argv: list[str],
        *,
        width: int,
        height: int,
        planes: int,
        itemsize: int,
        domain: str = "code_value",
        chroma: int = 3,
        map_objects: bool = True,
    ) -> None:
        self.objects: list[ShmObject] = []
        size = frame_layout(width, height, planes, itemsize, chroma, domain)[3]
        bw, bh = map_blocks(width, height)
        self.slots = []
        for slot in (0, 1):
            ref = self._make(f"/{tmp_name}-ref-{slot}", size)
            dist = self._make(f"/{tmp_name}-dist-{slot}", size)
            mp = self._make(f"/{tmp_name}-map-{slot}", bw * bh * 4) if map_objects else None
            self.slots.append((ref, dist, mp))
        env = {k: v for k, v in os.environ.items() if k in ("PATH", "HOME", "LANG", "TMPDIR") or k.startswith("PYTHON")}
        env["OVT_SIDECAR_PROTOCOL"] = "1"
        self.proc = subprocess.Popen(
            argv,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            env=env,
            start_new_session=True,
        )

    def _make(self, name: str, size: int) -> ShmObject:
        o = ShmObject(name, size)
        self.objects.append(o)
        return o

    def send(self, msg: dict) -> None:
        assert self.proc.stdin is not None
        self.proc.stdin.write(json.dumps(msg) + "\n")
        self.proc.stdin.flush()

    def receive(self) -> dict:
        assert self.proc.stdout is not None
        line = self.proc.stdout.readline()
        assert line, "the sidecar closed its output; stderr: " + (self.proc.stderr.read() if self.proc.stderr else "")
        return json.loads(line)  # json.loads accepts no bare text: a stray print would fail here

    def handshake(self) -> dict:
        while True:
            msg = self.receive()
            if msg.get("status") != "loading":
                return msg

    def close(self) -> tuple[int, str]:
        try:
            if self.proc.poll() is None:
                self.send({"cmd": "quit"})
            status = self.proc.wait(timeout=30)
        except (subprocess.TimeoutExpired, BrokenPipeError):
            os.killpg(self.proc.pid, 9)
            status = self.proc.wait()
        err = self.proc.stderr.read() if self.proc.stderr else ""
        errors = []
        for o in self.objects:  # unlink every object even when one mapping is still exported
            try:
                o.close()
            except BufferError as e:
                errors.append(e)
        assert not errors, errors
        return status, err


@pytest.fixture
def shm_prefix(request) -> str:
    return f"ovt-t{os.getpid()}-{abs(hash(request.node.name)) % 10000}"


def toy(mode: str = "mse") -> list[str]:
    return [sys.executable, str(Path(__file__).with_name("toy_sidecar.py")), mode]


_GEOMETRY_KEYS = ("width", "height", "planes", "sample_format", "bit_depth", "chroma_format", "domain", "fps")


def geometry(*values, primaries: int, transfer: int) -> dict:
    """The configure message's geometry (§9.7.2 with #1351's bit_depth and chroma_format)."""
    g = dict(zip(_GEOMETRY_KEYS, values))
    g["color"] = {"primaries": primaries, "transfer": transfer, "matrix": primaries, "full_range": 0}
    return g


CODE_VALUE_GEOMETRY = geometry(40, 20, 3, "uint", 10, 1, "code_value", 25.0, primaries=1, transfer=1)


def yuv420p10(rng, w=40, h=20):
    return [rng.integers(0, 1024, size, dtype=np.uint16) for size in ((h, w), (h // 2, w // 2), (h // 2, w // 2))]


def test_round_trip_values_map_and_finish(shm_prefix):
    host = FakeHost(shm_prefix, toy(), width=40, height=20, planes=3, itemsize=2, chroma=1)
    try:
        hello = host.handshake()
        assert hello["ovt_sidecar"] == 1 and hello["descriptor"]["id"] == "toy_mse"
        assert hello["capabilities"]["map"] is True
        host.send({"cmd": "configure", "options": {}, "display_model": {}, "geometry": CODE_VALUE_GEOMETRY})
        assert host.receive() == {"ok": True}
        rng = np.random.default_rng(7)
        expected = []
        for frame in range(3):
            ref_obj, dist_obj, map_obj = host.slots[frame % 2]
            ref, dist = yuv420p10(rng), yuv420p10(rng)
            for obj, planes in ((ref_obj, ref), (dist_obj, dist)):
                write_frame(obj, planes, width=40, height=20, bit_depth=10, domain="code_value", chroma=1, frame=frame)
            host.send(
                {
                    "cmd": "score",
                    "frame": frame,
                    "ref": ref_obj.url,
                    "dist": dist_obj.url,
                    "map": map_obj.url,
                    "display_index": frame,
                }
            )
            reply = host.receive()
            sq = (ref[0].astype(np.float64) - dist[0]) ** 2
            expected.append(sq.mean())
            assert reply["frame"] == frame
            assert reply["values"][0] == pytest.approx(sq.mean(), rel=1e-12)
            assert reply["values"][1] is None  # NaN travels as null
            assert reply["map"] == map_obj.url  # #1351: the reply names the object it was given
            blocks = np.frombuffer(map_obj.map, dtype="<f4").reshape(2, 3).copy()
            assert blocks[0, 0] == pytest.approx(sq[:16, :16].mean(), rel=1e-6)
            assert blocks[1, 2] == pytest.approx(sq[16:, 32:].mean(), rel=1e-6)  # an edge block: 4 x 8 pixels
        host.send({"cmd": "finish"})
        assert host.receive()["values"][0] == pytest.approx(np.mean(expected), rel=1e-12)
    finally:
        status, err = host.close()
    assert status == 0
    assert "toy: loading" in err and "toy: scoring 2" in err  # stray prints went to stderr


def test_frame_error_then_recovery(shm_prefix):
    host = FakeHost(shm_prefix, toy("flaky"), width=40, height=20, planes=3, itemsize=2, chroma=1)
    try:
        host.handshake()
        host.send({"cmd": "configure", "options": {}, "display_model": {}, "geometry": CODE_VALUE_GEOMETRY})
        assert host.receive() == {"ok": True}
        rng = np.random.default_rng(1)
        replies = []
        for frame in range(3):
            ref_obj, dist_obj, map_obj = host.slots[frame % 2]
            for obj in (ref_obj, dist_obj):
                write_frame(
                    obj, yuv420p10(rng), width=40, height=20, bit_depth=10, domain="code_value", chroma=1, frame=frame
                )
            host.send(
                {
                    "cmd": "score",
                    "frame": frame,
                    "ref": ref_obj.url,
                    "dist": dist_obj.url,
                    "map": map_obj.url,
                    "display_index": frame,
                }
            )
            replies.append(host.receive())
        assert "values" in replies[0] and "values" in replies[2]
        assert replies[1]["frame"] == 1 and "toy hiccup" in replies[1]["error"]["message"]
    finally:
        status, _ = host.close()
    assert status == 0


def test_configure_refused_with_code(shm_prefix):
    host = FakeHost(shm_prefix, toy("refuse"), width=40, height=20, planes=3, itemsize=2, chroma=1)
    try:
        host.handshake()
        host.send({"cmd": "configure", "options": {}, "display_model": {}, "geometry": CODE_VALUE_GEOMETRY})
        reply = host.receive()
        assert reply["error"]["code"] == "unsupported_geometry"
        assert "toy refuses" in reply["error"]["message"]
    finally:
        status, _ = host.close()
    assert status == 0


def test_configure_reply_engine_is_cut_to_1_kib(shm_prefix):
    # #1520: the host refuses an engine over 1024 bytes, so run() cuts it, never inside a UTF-8 character.
    host = FakeHost(shm_prefix, toy("longengine"), width=40, height=20, planes=3, itemsize=2, chroma=1)
    try:
        host.handshake()
        host.send({"cmd": "configure", "options": {}, "display_model": {}, "geometry": CODE_VALUE_GEOMETRY})
        reply = host.receive()
        assert reply["ok"] is True
        assert reply["engine"] == "\u00e9" * 512 and len(reply["engine"].encode()) == 1024
    finally:
        status, _ = host.close()
    assert status == 0


def test_end_of_input_exits_cleanly(shm_prefix):
    host = FakeHost(shm_prefix, toy(), width=16, height=16, planes=1, itemsize=2, map_objects=False)
    host.handshake()
    assert host.proc.stdin is not None
    host.proc.stdin.close()  # the host died: no quit
    assert host.proc.wait(timeout=30) == 0
    host.close()


def test_frame_view_reads_padded_float_planes(shm_prefix):
    obj = ShmObject(f"/{shm_prefix}-fv", frame_layout(33, 7, 3, 4, 3, "linear_light")[3])
    try:
        rgb = [np.arange(33 * 7, dtype=np.float32).reshape(7, 33) * (c + 1) for c in range(3)]
        write_frame(obj, rgb, width=33, height=7, bit_depth=32, domain="linear_light", chroma=3, frame=9)
        view = open_shm_frame(obj.url)
        assert isinstance(view, FrameView)
        assert (view.width, view.height, view.domain, view.frame_number) == (33, 7, "linear_light", 9)
        assert np.array_equal(view.rgb(), np.stack(rgb))
    finally:
        obj.close()


# ---- ColorVideoVDP (WI-4.305 acceptance tests 1 and 2, adapter level) ----------------------------------------


def _pq_clip(frames=10, h=72, w=128):
    """A smooth BT.2020 PQ clip in linear light (cd/m²) and a noisy copy, deterministic."""
    torch = pytest.importorskip("torch")
    from pycvvdp.display_model import pq2lin

    rng = np.random.default_rng(3)
    coarse = torch.tensor(rng.random((1, 3, frames, h // 8, w // 8), dtype=np.float32))
    v = torch.nn.functional.interpolate(coarse[0].permute(1, 0, 2, 3), size=(h, w), mode="bilinear")
    v = v.permute(1, 0, 2, 3)[None] * 0.6 + 0.1  # PQ code values 0.1..0.7: 0.3..~700 cd/m²
    noise = torch.tensor(rng.normal(0.0, 0.02, v.shape).astype(np.float32))
    t = (v + noise).clamp(0.0, 1.0)
    return pq2lin(v), pq2lin(t)


def _cvvdp_score(shm_prefix, ref_lin, test_lin, frames):
    _, _, _, h, w = ref_lin.shape
    host = FakeHost(
        shm_prefix,
        [sys.executable, "-m", "ovt_sidecar.cvvdp"],
        width=w,
        height=h,
        planes=3,
        itemsize=4,
        domain="linear_light",
    )
    try:
        hello = host.handshake()
        assert hello["descriptor"]["id"] == "cvvdp" and hello["descriptor"]["domain"] == "LinearLight"
        host.send(
            {
                "cmd": "configure",
                "options": {"device": "cpu"},
                "display_model": {"preset": "pq_1000", "peak_nits": 1000, "black_nits": 0.005, "eotf": "pq"},
                "geometry": geometry(w, h, 3, "float32", 32, 3, "linear_light", 24.0, primaries=9, transfer=16),
            }
        )
        reply = host.receive()
        assert reply["ok"] is True
        assert reply["engine"].startswith("cvvdp 0.5.8 display=pq_1000 (peak 1000 cd/m², black 0.005 cd/m²")  # #1520
        per_frame, maps = [], []
        for f in range(frames):
            ref_obj, dist_obj, map_obj = host.slots[f % 2]
            for obj, clip in ((ref_obj, ref_lin), (dist_obj, test_lin)):
                write_frame(
                    obj,
                    [clip[0, c, f].numpy() for c in range(3)],
                    width=w,
                    height=h,
                    bit_depth=32,
                    domain="linear_light",
                    chroma=3,
                    frame=f,
                )
            host.send(
                {
                    "cmd": "score",
                    "frame": f,
                    "ref": ref_obj.url,
                    "dist": dist_obj.url,
                    "map": map_obj.url,
                    "display_index": f,
                }
            )
            reply = host.receive()
            assert "values" in reply, reply
            per_frame.append(reply["values"][0])
            assert reply["map"] == map_obj.url
            bw, bh = map_blocks(w, h)
            maps.append(np.frombuffer(map_obj.map, dtype="<f4").reshape(bh, bw).copy())
        host.send({"cmd": "finish"})
        sequence = host.receive()["values"][0]
    finally:
        status, err = host.close()
    assert status == 0, err
    assert "peak 1000 cd/m², black 0.005 cd/m², contrast 200000:1, ambient+geometry from standard_hdr_pq" in err
    return per_frame, maps, sequence


def test_cvvdp_sequence_jod_equals_cvvdp(shm_prefix, monkeypatch):
    pytest.importorskip("pycvvdp")
    import pycvvdp
    import torch
    from pycvvdp.display_model import vvdp_display_photo_eotf

    monkeypatch.setenv("PYTHONPATH", str(ROOT) + os.pathsep + os.environ.get("PYTHONPATH", ""))
    ref_lin, test_lin = _pq_clip()
    per_frame, maps, sequence = _cvvdp_score(shm_prefix, ref_lin, test_lin, 10)
    # ColorVideoVDP on the whole clip at once, in the same photometric mode: what `cvvdp --test --ref` computes.
    photometry = vvdp_display_photo_eotf(
        1000.0, contrast=1000.0 / 0.005, source_colorspace="BT.2020-linear", EOTF="linear", E_ambient=10, k_refl=0.005
    )
    metric = pycvvdp.cvvdp(display_name="standard_hdr_pq", display_photometry=photometry, device="cpu", quiet=True)
    with torch.no_grad():
        jod, _ = metric.predict(test_lin, ref_lin, dim_order="BCFHW", frames_per_second=24.0)
    assert math.isclose(sequence, float(jod), abs_tol=1e-3)
    assert all(0.0 <= v <= 10.0 for v in per_frame)
    assert all(m.shape == (5, 8) and np.isfinite(m).all() and (m >= 0).all() for m in maps)
    assert max(float(m.max()) for m in maps) > 0.0  # the noise shows up in the heat map


def test_cvvdp_stops_after_a_failed_frame_step(shm_prefix):
    # Runs without ColorVideoVDP: the adapter's score and finish around a stubbed frame step that raises.
    host = FakeHost(
        shm_prefix,
        [sys.executable, str(Path(__file__).with_name("stub_cvvdp_sidecar.py"))],
        width=32,
        height=16,
        planes=3,
        itemsize=4,
        domain="linear_light",
    )
    try:
        host.handshake()
        host.send(
            {
                "cmd": "configure",
                "options": {},
                "display_model": {},
                "geometry": geometry(32, 16, 3, "float32", 32, 3, "linear_light", 24.0, primaries=1, transfer=8),
            }
        )
        assert host.receive() == {"ok": True, "engine": "cvvdp stub"}  # #1520: version, no display (stubbed)
        replies = []
        for frame, display_index in ((0, 0), (1, -1), (2, 1)):  # frame 1 is out of display order
            ref_obj, dist_obj, map_obj = host.slots[frame % 2]
            for obj in (ref_obj, dist_obj):
                write_frame(
                    obj,
                    [np.full((16, 32), 1.0, np.float32)] * 3,
                    width=32,
                    height=16,
                    bit_depth=32,
                    domain="linear_light",
                    chroma=3,
                    frame=frame,
                )
            host.send(
                {
                    "cmd": "score",
                    "frame": frame,
                    "ref": ref_obj.url,
                    "dist": dist_obj.url,
                    "map": map_obj.url,
                    "display_index": display_index,
                }
            )
            replies.append(host.receive())
        assert "stub step failure" in replies[0]["error"]["message"]
        assert "display order" in replies[1]["error"]["message"]  # a check before the step
        assert "stopped at an earlier frame: frame 0: RuntimeError: stub step failure" in replies[2]["error"]["message"]
        host.send({"cmd": "finish"})
        assert host.receive()["values"] is None
    finally:
        status, err = host.close()
    assert status == 0, err
    assert "no sequence JOD, the frame loop failed at frame 0" in err


def test_cvvdp_check_before_the_step_leaves_the_job_usable():
    from ovt_sidecar.cvvdp import Cvvdp

    metric = Cvvdp()
    metric.current, metric.last_display, metric.q_frames = {"display_index": 3}, 3, []
    with pytest.raises(ValueError, match="display order"):
        metric.score(object(), object())  # type: ignore[arg-type]
    assert metric.broken == ""
