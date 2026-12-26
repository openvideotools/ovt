# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Script 2 of chapter 14 section 14.10.3 (WI-1.576 part b): a click on the Timeline selects that frame.

Opens an AV1 stream with hidden alt-ref frames, clicks frame 37 on the Timeline and reads back the selected frame's
display and decode index and the Timeline's count of hidden frames. The expected values come from the file's own frame
headers (show_frame, show_existing_frame), read by wi1576_support.av1_frames, not from OVT.

The test IPC's ``click <object> <row>`` takes a decode index for the Timeline (the chart's ``xOfFrame``), so the
clicked frame is the one decoded 37th; its display index differs where hidden frames come before it. A file with
fewer frames is clicked on its last frame instead.

SPEC-ASSUMPTION(#1535): the spec's ``timeline`` is the chart ``timelineChart`` for the click and the panel
``timelinePanel`` for ``hiddenFrameCount``; ``picture.displayIndex`` / ``picture.decodeIndex`` are the selected frame
of ``Selection`` (``frameDisplayIndex`` / ``frameDecodeIndex``), which the Picture panel shows.
"""

from __future__ import annotations

import pytest
from wi1576_support import DATA, av1_frames, fixture_or_skip, studio_with, wait_for

IN_TREE = DATA / "av1" / "hidden_altref_64x48.ivf"
CORPUS_ID = "syn_av1_hidden_altref_showexisting"
CLICK = 37
PANELS = [
    {"area": "center", "panelIds": ["picture"], "currentIndex": 0, "sizeFraction": 1},
    {"area": "bottom", "panelIds": ["timeline"], "currentIndex": 0, "sizeFraction": 1},
]


@pytest.mark.parametrize("which", ["in-tree", "corpus"])
def test_a_timeline_click_selects_the_frame_in_both_orders(ovt_studio_exe: str, which: str) -> None:
    path = fixture_or_skip(IN_TREE, CORPUS_ID, which)
    frames = av1_frames(path)
    hidden = sum(not f.shown for f in frames)
    assert hidden > 0, f"{path.name} has no hidden frame"
    assert any(f.show_existing for f in frames), f"{path.name} has no show_existing_frame"
    target = frames[min(CLICK, len(frames) - 1)]
    with studio_with(ovt_studio_exe, PANELS) as studio:
        studio.open(path)
        studio.wait_idle()
        assert wait_for(studio, "timelineChart.model.frameCount", lambda v: v == len(frames)) == len(frames)
        studio.click("timelineChart", target.decode_index)
        studio.wait_idle()
        decode = wait_for(studio, "Selection.frameDecodeIndex", lambda v: v == target.decode_index)
        display = studio.get("Selection.frameDisplayIndex")
        counted = studio.get("timelinePanel.hiddenFrameCount")
        print(
            f"{path.name}: click {target.decode_index} -> decode {decode}, display {display}, hidden {counted}; "
            f"expected {target}, hidden {hidden}"
        )
        assert decode == target.decode_index
        assert display == target.display_index
        assert counted == hidden
