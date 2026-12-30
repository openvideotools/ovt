# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""A small SidecarMetric for test_protocol.py: MSE of the first plane, a map of block MSEs, stray prints.

``toy_sidecar.py [mode]``: ``mse`` (default), ``refuse`` (configure fails), ``flaky`` (frame 1 raises),
``longengine`` (an engine string over 1 KiB, #1520).
"""

import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))  # the ovt_sidecar package of this checkout

from ovt_sidecar import BLOCK_SIZE, map_blocks, run
from ovt_sidecar.base import ConfigureError, SidecarMetric


class Toy(SidecarMetric):
    def __init__(self, mode: str) -> None:
        super().__init__()
        self.mode = mode
        self.scores: list[float] = []

    def load(self) -> None:
        print("toy: loading")  # must reach stderr, not the protocol stream

    def descriptor(self):
        return {
            "id": "toy_mse",
            "display_name": "Toy MSE",
            "kind": "FullReference",
            "domain": "CodeValue",
            "outputs": ["mse"],
        }

    def capabilities(self):
        return {"shm": ["posix"], "domains": ["code_value", "linear_light"], "map": True}

    def configure(self, config):
        if self.mode == "refuse":
            raise ConfigureError("unsupported_geometry", "toy refuses")
        super().configure(config)

    def engine(self):
        return "\u00e9" * 600 if self.mode == "longengine" else None  # 1200 bytes of UTF-8

    def score(self, ref, dist):
        print(f"toy: scoring {self.current['frame']}")
        if self.mode == "flaky" and self.current["frame"] == 1:
            raise RuntimeError("toy hiccup")
        a = ref.planes[0].astype(np.float64)
        b = dist.planes[0].astype(np.float64)
        sq = (a - b) ** 2
        bw, bh = map_blocks(dist.width, dist.height)
        padded = np.full((bh * BLOCK_SIZE, bw * BLOCK_SIZE), np.nan)
        padded[: dist.height, : dist.width] = sq
        blocks = np.nanmean(padded.reshape(bh, BLOCK_SIZE, bw, BLOCK_SIZE), axis=(1, 3))
        self.scores.append(float(sq.mean()))
        return [self.scores[-1], float("nan")], blocks

    def finish(self):
        return [float(np.mean(self.scores))] if self.scores else None


if __name__ == "__main__":
    sys.exit(run(Toy(sys.argv[1] if len(sys.argv) > 1 else "mse")))
