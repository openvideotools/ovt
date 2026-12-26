# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""ColorVideoVDP as an OVT sidecar metric (chapter 9 §9.7.5, WI-4.305). Run with ``python3 -m ovt_sidecar.cvvdp``.

ColorVideoVDP (``pip install ovt-sidecar[cvvdp]``, MIT, Graphics and Displays group, University of Cambridge)
is a video metric: its temporal channels filter each frame together with the frames before it, and its JOD
pools all frames. The host delivers one frame pair per ``score``, so the adapter runs ColorVideoVDP's own
frame loop one step per ``score``, as ``cvvdp.predict_video_source`` does with one frame per block on a CPU or
MPS device and ``temp_padding = "replicate"`` (the defaults of the ``cvvdp`` command):

* the ``score`` reply carries the per-frame JOD (that frame's channel and band pooling, without pooling over
  time) and, with the ``heatmap`` option, the frame's ``raw`` difference map averaged over 16 x 16 blocks;
* the ``finish`` reply carries the sequence JOD, pooled over every frame exactly as ColorVideoVDP pools a video.
  It equals ``cvvdp --test --ref`` on the same frames and photometry (WI-4.305 AT1). A job of one frame is
  scored as an image, as ``cvvdp`` scores a one-frame input.

Display model (§9.7.5: OVT's display model is the single source of truth). Frames arrive as absolute linear
light in cd/m² (domain ``linear_light``), so ColorVideoVDP's photometry is set to its photometric input mode
(``EOTF = "linear"``) and never applies an EOTF of its own. Its peak and black are OVT's ``peak_nits`` and
``black_nits`` (black at least 0.005 cd/m², the floor ColorVideoVDP's own PQ path clips to). The viewing
geometry and the ambient light come from the ColorVideoVDP display that the OVT preset maps to
(:data:`DISPLAYS`), or from the ``display`` option, which never changes peak, black or EOTF (#1514): other
photometry comes only from another OVT display model.

Options (``configure.options``): ``display`` (a ColorVideoVDP display name, default from the preset),
``heatmap`` (bool, default true), ``device`` ("auto", "cpu", "mps", "cuda"; default "auto").
"""

from __future__ import annotations

import math
import sys
from typing import TYPE_CHECKING, Any

import numpy as np

from ..base import ConfigureError, SidecarMetric

if TYPE_CHECKING:
    from .. import FrameView

# OVT display-model preset (chapter 9 §9.2.5) -> the ColorVideoVDP display whose geometry and ambient light are
# used. SPEC-ASSUMPTION(#1514): this mapping, the photometric mode, the per-frame JOD and the finish JOD.
DISPLAYS = {
    "pq_1000": "standard_hdr_pq",
    "pq_4000": "standard_hdr_pq",
    "pq_10000": "standard_hdr_pq",
    "hlg_1000": "standard_hdr_hlg",
    "bt1886_100": "standard_4k",
}
_BY_EOTF = {"pq": "standard_hdr_pq", "hlg": "standard_hdr_hlg"}  # `custom` and unnamed presets
_PRIMARIES = {1: "BT.709-linear", 9: "BT.2020-linear"}  # geometry.color.primaries -> ColorVideoVDP colour space
_BLACK_FLOOR = 0.005  # cd/m²: ColorVideoVDP clips photometric input to at least this


def display_name(display_model: dict[str, Any], options: dict[str, Any]) -> str:
    """The ColorVideoVDP display that supplies geometry and ambient light for this job."""
    if options.get("display"):
        return str(options["display"])
    preset = str(display_model.get("preset", ""))
    if preset in DISPLAYS:
        return DISPLAYS[preset]
    return _BY_EOTF.get(str(display_model.get("eotf", "")).lower(), "standard_4k")


class _OneFrame:
    """The part of ColorVideoVDP's video_source that its frame loop reads: the frame pair of the current step."""

    def __init__(self, width: int, height: int, fps: float, photometry: Any) -> None:
        self.width, self.height, self.fps, self.photometry = width, height, fps, photometry
        self.index = -1
        self.test: Any = None
        self.ref: Any = None

    def get_video_size(self) -> tuple[int, int, int]:
        return self.height, self.width, 1 << 30  # unknown length; only "== 1" (an image) matters to the loop

    def get_frames_per_second(self) -> float:
        return self.fps

    def get_batch_size(self) -> int:
        return 1

    def _frame(self, which: Any, frame: int, device: Any, colorspace: str) -> Any:
        if frame != self.index:
            raise RuntimeError(f"ColorVideoVDP asked for frame {frame} while scoring {self.index}")
        return self.photometry.source_2_target_colorspace(which.to(device), colorspace)

    def get_test_frame(self, frame: int, device: Any, colorspace: str) -> Any:
        return self._frame(self.test, frame, device, colorspace)

    def get_reference_frame(self, frame: int, device: Any, colorspace: str) -> Any:
        return self._frame(self.ref, frame, device, colorspace)


class Cvvdp(SidecarMetric):
    def __init__(self) -> None:
        super().__init__()
        self.version = "unknown"
        self.broken = ""

    def load(self) -> None:
        from importlib.metadata import version

        import pycvvdp  # noqa: F401 - the slow import (PyTorch) happens under the loading heartbeats
        import torch  # noqa: F401

        self.version = version("cvvdp")

    def engine(self) -> str | None:
        display = getattr(self, "display", "")
        return f"cvvdp {self.version} {display.removeprefix('cvvdp ')}".strip()

    def descriptor(self) -> dict[str, Any]:
        return {
            "id": "cvvdp",
            "display_name": "ColorVideoVDP",
            "kind": "FullReference",
            "domain": "LinearLight",
            "per_plane": False,
            "higher_is_better": True,
            "range_min": 0.0,
            "range_max": 10.0,
            "temporal_unit_frames": 1,
            "outputs": ["jod", "map16"],
            "license": "MIT (ColorVideoVDP); GPL-3.0-or-later (ovt-sidecar)",
            "version": f"cvvdp {self.version}",
        }

    def capabilities(self) -> dict[str, Any]:
        return {"shm": ["posix"], "domains": ["linear_light"], "max_width": 7680, "max_height": 4320, "map": True}

    def configure(self, config: dict[str, Any]) -> None:
        import pycvvdp
        import torch
        from pycvvdp.display_model import vvdp_display_photo_eotf

        geometry = config.get("geometry") or {}
        options = config.get("options") or {}
        dm = config.get("display_model") or {}
        if geometry.get("domain") != "linear_light" or geometry.get("sample_format") != "float32":
            raise ConfigureError("unsupported_geometry", "ColorVideoVDP takes float32 linear_light frames")
        if int(geometry.get("planes", 0)) != 3:
            raise ConfigureError("unsupported_geometry", "ColorVideoVDP takes three planes (R, G, B)")
        primaries = int((geometry.get("color") or {}).get("primaries", 1))
        if primaries not in _PRIMARIES:
            raise ConfigureError("unsupported_geometry", f"primaries {primaries}: only BT.709 (1) and BT.2020 (9)")
        peak = float(dm.get("peak_nits") or 100.0)
        black = max(float(dm.get("black_nits") or 0.0), _BLACK_FLOOR)
        if not (math.isfinite(peak) and peak > black):
            raise ConfigureError("unsupported_display", f"peak_nits {peak} must exceed black_nits {black}")
        name = display_name(dm, options)
        device = str(options.get("device", "auto"))
        try:
            ambient = pycvvdp.vvdp_display_photometry.load(name, [])
            photometry = vvdp_display_photo_eotf(
                peak,
                contrast=peak / black,
                source_colorspace=_PRIMARIES[primaries],
                EOTF="linear",
                E_ambient=ambient.E_ambient,
                k_refl=ambient.k_refl,
                name=f"ovt:{dm.get('preset', 'custom')}",
            )
            self.metric = pycvvdp.cvvdp(
                display_name=name,
                display_photometry=photometry,
                heatmap="raw" if options.get("heatmap", True) else None,
                device=None if device == "auto" else device,
                quiet=True,
            )
        except Exception as e:  # unknown display name, unknown device
            raise ConfigureError("unsupported_display", str(e)) from e
        self.photometry = photometry
        # #1514: the effective display, with the numbers really used, never a bare ColorVideoVDP display name.
        # SPEC-ASSUMPTION(#1520): also the configure reply's "engine" (engine() below), so it reaches
        # MetricsResult.engine; the stderr line stays for the job log.
        self.display = (
            f"cvvdp display={dm.get('preset', 'custom')} (peak {peak:g} cd/m², black {black:g} cd/m², "
            f"contrast {peak / black:.0f}:1, ambient+geometry from {name})"
        )
        sys.stderr.write(f"ovt_sidecar.cvvdp: {self.display}\n")
        self.fps = float(geometry.get("fps") or 0.0)
        if not self.fps > 0:
            raise ConfigureError("unsupported_geometry", "ColorVideoVDP needs the frame rate")
        self.width, self.height = int(geometry["width"]), int(geometry["height"])
        self.source = _OneFrame(self.width, self.height, self.fps, photometry)
        self.torch = torch
        self.q_frames: list[Any] = []  # Q_per_ch of every frame, [1, channels, 1, bands]
        self.first: tuple[Any, Any] | None = None  # frame 0, kept until frame 1 arrives (an image job)
        self.last_display = -1
        self.buffers: Any = None
        self.broken = ""  # why the frame loop stopped; set once a ColorVideoVDP step has raised
        super().configure(config)

    def _setup(self) -> None:
        # The once-per-video part of predict_video_source (pyramids, temporal filters, sliding buffers).
        from pycvvdp.cvvdp_metric import cvvdp_frame_buffers
        from pycvvdp.lpyr_dec import log_contrast_pyr, lpyr_dec_2, weber_contrast_pyr

        m = self.metric
        if m.contrast.startswith("weber"):
            m.lpyr = weber_contrast_pyr(self.width, self.height, m.pix_per_deg, m.device, contrast=m.contrast)
        else:
            m.lpyr = log_contrast_pyr(self.width, self.height, m.pix_per_deg, m.device, contrast=m.contrast)
        if m.do_heatmap:
            m.heatmap_pyr = lpyr_dec_2(self.width, self.height, m.pix_per_deg, m.device)
        m.F, _ = m.get_temporal_filters(self.fps)
        m.filter_len = self.torch.numel(m.F[0])
        self.colorspace = "logLMS_DKLd65" if m.contrast == "log" else "DKLd65"
        self.buffers = cvvdp_frame_buffers()

    def _tensor(self, frame: FrameView) -> Any:
        if frame.width != self.width or frame.height != self.height:
            raise ValueError(f"frame is {frame.width}x{frame.height}, configured {self.width}x{self.height}")
        return self.torch.from_numpy(frame.rgb())[None, :, None]  # B C F H W

    def score(self, ref: FrameView | None, dist: FrameView) -> tuple[list[float], np.ndarray | None]:
        if ref is None:
            raise ValueError("ColorVideoVDP is a full-reference metric")
        display_index = int(self.current.get("display_index", len(self.q_frames)))
        if display_index <= self.last_display:
            raise ValueError(f"frames must arrive in display order ({display_index} after {self.last_display})")
        test, reference = self._tensor(dist), self._tensor(ref)
        if self.broken:
            raise RuntimeError(f"ColorVideoVDP stopped at an earlier frame: {self.broken}")
        try:
            with self.torch.no_grad():
                if self.buffers is None:
                    self._setup()
                ff = len(self.q_frames)
                self.source.index, self.source.test, self.source.ref = ff, test, reference
                m = self.metric
                r = m.read_block_of_frames(self.source, 4, self.buffers, 1, self.colorspace, ff, 1)
                q, heat = m.process_block_of_frames(r, self.source.get_video_size(), 2, m.lpyr, False)
        except Exception as e:
            # The step may have half-updated ColorVideoVDP's sliding frame buffers, so no later frame or
            # sequence JOD can be trusted. Checks before the step (above) leave the state alone.
            self.broken = f"frame {display_index}: {type(e).__name__}: {e}"
            raise
        self.last_display = display_index
        if ff == 0:
            self.first = (test, reference)
        else:
            self.first = None
        self.q_frames.append(q)
        values = [float(self._jod(q, video=True))]
        block_map = None if heat is None else _block_mean(heat[0, 0, 0].float().cpu().numpy())
        return values, block_map

    def _jod(self, q: Any, video: bool) -> Any:
        # do_pooling_and_jods() of ColorVideoVDP, with the pooling over time skipped for one frame of a video.
        m = self.metric
        if not video:
            return m.do_pooling_and_jods(q)
        if q.shape[2] > 1:
            return m.do_pooling_and_jods(q)
        no_channels, no_bands = q.shape[1], q.shape[3]
        per_ch_w = m.get_ch_weights(no_channels)
        per_sband_w = self.torch.ones((1, no_channels, 1, no_bands), dtype=self.torch.float32, device=m.device)
        per_sband_w[:, :, 0, -1] = m.baseband_weight[0:no_channels]
        q_sc = m.lp_norm(q * per_ch_w * per_sband_w, m.beta_sch, dim=3, normalize=False)
        if m.block_channels is not None:
            q_sc = q_sc[m.block_channels[0:no_channels], ...]
        q_tc = m.lp_norm(q_sc, m.beta_tch, dim=1, normalize=False)
        return m.met2jod(q_tc.squeeze())

    def finish(self) -> list[float] | None:
        if self.broken:
            sys.stderr.write(f"ovt_sidecar.cvvdp: no sequence JOD, the frame loop failed at {self.broken}\n")
            return None
        if not self.q_frames:
            return None
        with self.torch.no_grad():
            if len(self.q_frames) == 1 and self.first is not None:
                jod, _ = self.metric.predict(self.first[0], self.first[1], dim_order="BCFHW", frames_per_second=0)
                return [float(jod)]
            q = self.torch.cat(self.q_frames, dim=2)
            return [float(self._jod(q, video=True))]


def _block_mean(heat: np.ndarray) -> np.ndarray:
    """Averages a (H, W) map over 16 x 16 blocks; the edge blocks average the pixels they hold."""
    h, w = heat.shape
    bh, bw = (h + 15) // 16, (w + 15) // 16
    padded = np.full((bh * 16, bw * 16), np.nan, dtype=np.float32)
    padded[:h, :w] = heat
    return np.nanmean(padded.reshape(bh, 16, bw, 16), axis=(1, 3)).astype(np.float32)
