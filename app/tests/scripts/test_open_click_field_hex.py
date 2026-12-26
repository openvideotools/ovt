# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Script 1 of chapter 14 section 14.10.3 (WI-1.576 part b): a Syntax tree field highlights its bits in the Hex panel.

Opens the stream, selects ``units[1]/seq_parameter_set_rbsp/pic_width_in_luma_samples`` and reads back what the Hex
panel highlights. The expected span is read from the file by an independent SPS reader (wi1576_support.py), and for
``jctvc_AMP_A_Samsung_7`` also from its ``trace_headers`` golden; the panel must show the highlighted bytes.

SPEC-ASSUMPTION(#1535): the spec's ``hexView`` is the panel object ``hexPanel``, which carries ``highlightedBitSpan``
({unit, bitOffset, bitLength, firstByte, lastByte}) and ``firstVisibleOffset`` / ``lastVisibleOffset``.
"""

from __future__ import annotations

import pytest
from wi1576_support import (
    DATA,
    REPO,
    fixture_or_skip,
    golden_field_span,
    h265_field_file_bytes,
    h265_sps_field_span,
    retry_ipc,
    studio_with,
    wait_for,
)

IN_TREE = DATA / "container_stream" / "hevc.265"
CORPUS_ID = "jctvc_AMP_A_Samsung_7"
GOLDEN = REPO / "tests" / "golden" / "h265" / f"{CORPUS_ID}.trace_headers.json.gz"
NODE = "units[1]/seq_parameter_set_rbsp/pic_width_in_luma_samples"
PANELS = [
    {"area": "center", "panelIds": ["picture"], "currentIndex": 0, "sizeFraction": 1},
    {"area": "left", "panelIds": ["syntax"], "currentIndex": 0, "sizeFraction": 1},
    {"area": "right", "panelIds": ["hex"], "currentIndex": 0, "sizeFraction": 1},
]


@pytest.mark.parametrize("which", ["in-tree", "corpus"])
def test_a_syntax_field_highlights_its_bits_in_the_hex_view(ovt_studio_exe: str, which: str) -> None:
    path = fixture_or_skip(IN_TREE, CORPUS_ID, which)
    expected = h265_sps_field_span(path)
    if which == "corpus":
        assert golden_field_span(GOLDEN, "pic_width_in_luma_samples", 1) == expected, "the reader disagrees with HM"
    first_byte, last_byte = h265_field_file_bytes(path, expected)
    with studio_with(ovt_studio_exe, PANELS) as studio:
        studio.open(path)
        studio.wait_idle()
        retry_ipc(lambda: studio.select_syntax_node(NODE), f"select-syntax-node {NODE}")
        span = wait_for(studio, "hexPanel.highlightedBitSpan", lambda v: bool(v))
        print(f"{path.name}: {NODE} -> {span}; expected {expected}, bytes {first_byte}..{last_byte}")
        assert span["unit"] == expected.unit
        assert span["bitOffset"] == expected.bit_offset
        assert span["bitLength"] == expected.bit_length
        assert (span["firstByte"], span["lastByte"]) == (first_byte, last_byte)

        # The panel scrolls to the highlight on a 50 ms timer: poll until the rows in view hold it.
        def in_view(_: object) -> bool:
            return (
                studio.get("hexPanel.firstVisibleOffset")
                <= span["firstByte"]
                <= studio.get("hexPanel.lastVisibleOffset")
            )

        wait_for(studio, "hexPanel.firstVisibleOffset", in_view)
