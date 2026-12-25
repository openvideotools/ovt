# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""The ColorVideoVDP adapter with ColorVideoVDP and PyTorch stubbed out, for test_protocol.py.

It runs the adapter's own ``score`` and ``finish`` without ``pip install .[cvvdp]``. The stub's frame step
(``process_block_of_frames``) raises at frame 0, as a failing ColorVideoVDP step would.
"""

import contextlib
import sys
from pathlib import Path
from types import SimpleNamespace

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))  # the ovt_sidecar package of this checkout

from ovt_sidecar import run  # noqa: E402
from ovt_sidecar.cvvdp import Cvvdp, _OneFrame  # noqa: E402


class _StubMetric:
    def read_block_of_frames(self, source, *args):
        return source.test, source.ref

    def process_block_of_frames(self, *args):
        raise RuntimeError("stub step failure")


class StubCvvdp(Cvvdp):
    def load(self) -> None:
        self.version = "stub"

    def configure(self, config):
        g = config["geometry"]
        self.width, self.height, self.fps = int(g["width"]), int(g["height"]), float(g["fps"])
        self.metric = SimpleNamespace(lpyr=None)
        self.metric.read_block_of_frames = _StubMetric().read_block_of_frames
        self.metric.process_block_of_frames = _StubMetric().process_block_of_frames
        self.torch = SimpleNamespace(no_grad=contextlib.nullcontext, from_numpy=lambda a: a)
        self.source = _OneFrame(self.width, self.height, self.fps, None)
        self.colorspace = "DKLd65"
        self.q_frames, self.first, self.last_display = [], None, -1
        self.buffers = object()  # skips _setup(), which needs ColorVideoVDP's pyramids
        self.broken = ""
        self.config = config


if __name__ == "__main__":
    sys.exit(run(StubCvvdp()))
