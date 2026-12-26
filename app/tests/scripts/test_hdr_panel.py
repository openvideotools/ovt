# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Script 5 of chapter 14 section 14.10.3 (WI-1.576 part b): the HDR panel shows MaxCLL and the mastering display of
the container box and of the SEI side by side.

The in-tree file hdr10_boxes.mp4 (core/tests/data/hdr/add_hdr_boxes.py) and the corpus file
syn_h265_main10_pq_hdr.mp4 (recipe 10) both declare max-cll 1000 and the same mastering display in an ``mdcv`` box
and in SEI 137. The values are the core's summary text of each source, so equal text means equal values.
"""

from __future__ import annotations

import pytest
from wi1576_support import DATA, fixture_or_skip, studio_with, wait_for

IN_TREE = DATA / "hdr" / "hdr10_boxes.mp4"
CORPUS_ID = "syn_h265_main10_pq_hdr"
PANELS = [
    {"area": "center", "panelIds": ["picture"], "currentIndex": 0, "sizeFraction": 1},
    {"area": "right", "panelIds": ["hdr"], "currentIndex": 0, "sizeFraction": 1},
]


@pytest.mark.parametrize("which", ["in-tree", "corpus"])
def test_the_hdr_panel_shows_maxcll_and_the_same_mdcv_from_box_and_sei(ovt_studio_exe: str, which: str) -> None:
    path = fixture_or_skip(IN_TREE, CORPUS_ID, which)
    with studio_with(ovt_studio_exe, PANELS) as studio:
        studio.open(path)
        studio.wait_idle()
        box = wait_for(studio, "hdrPanel.mdcvFromBox", lambda v: bool(v))
        sei = wait_for(studio, "hdrPanel.mdcvFromSei", lambda v: bool(v))
        max_cll = wait_for(studio, "hdrPanel.maxCll", lambda v: bool(v))
        print(f"{path.name}: maxCll {max_cll}; mdcv box '{box}'; SEI '{sei}'")
        assert max_cll == 1000
        assert box, "no mdcv box"
        assert box == sei
