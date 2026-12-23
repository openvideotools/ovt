# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""QP heat map of one frame next to its luma plane (chapter 12 §12.4.3).

Usage: python plot_qp_map.py <file> <display index>   (writes qp_map.png; needs matplotlib)
"""

from __future__ import annotations

import sys

import matplotlib.pyplot as plt
import numpy as np
import ovt

with ovt.open(sys.argv[1]) as c:
    s = c.video
    fa = s.analyze(int(sys.argv[2]), planes=["recon"])
    grid = fa.grid
    assert grid is not None and grid.qp is not None, f"plugin {fa.plugin_id!r} delivered no QP grid"
    qp = grid.qp  # (cells_h, cells_w) int16 view; -1 = not applicable
    luma = fa.plane("recon", 0)  # (H, W) uint8/uint16 view

fig, ax = plt.subplots(1, 2, figsize=(14, 5))
bits = max(8, fa.frame.bit_depth_luma)
ax[0].imshow(luma, cmap="gray", vmin=0, vmax=(1 << bits) - 1)
ax[0].set_title(f"frame {fa.frame.id.display_index} luma")
im = ax[1].imshow(
    np.ma.masked_less(qp, 0), cmap="viridis", interpolation="nearest", extent=(0, luma.shape[1], luma.shape[0], 0)
)
ax[1].set_title(f"QP ({fa.plugin_id})")
fig.colorbar(im, ax=ax[1])
plt.savefig("qp_map.png", dpi=150)
