# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""YUView statistics CSV for a frame range (chapter 12 §12.4.3).

Usage: python export_yuview.py <file> <first>-<last> <out.csv>   (display indices, both included)
"""

from __future__ import annotations

import sys

import ovt

path, frames, out = sys.argv[1], sys.argv[2], sys.argv[3]
first, last = (int(n) for n in frames.split("-"))
with ovt.open(path) as c:
    # One call writes one exact header for every frame of the range (a frame-by-frame append would declare only the
    # statistics types the first frame has).
    ovt.export_yuview_csv(out, c.video.analyze_range(first, last))
print("open the decoded YUV in YUView and add", out, "as statistics file")
