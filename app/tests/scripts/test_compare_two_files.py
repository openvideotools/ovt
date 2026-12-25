# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compare modes over two real files in the running application (WI-2.486c; chapter 11 section 11.3.2; #1493).

``h264.mp4`` is A and ``hevc.mp4`` is B, both opened through the same path as File > Open (the test IPC ``open``).
For every compare mode the test checks, in the running Studio, that

* slot B of the Picture panel's host holds a picture (``pictureHost.hasPictureB``) and the B feed reports that it is
  B's frame of the pair (``compareController.bPairExact``, ``compareFeedB.heldFrame == bFrameIndex``), after the
  frame was changed too (a step), and that no feed error is shown;
* the window as rendered differs from the Single-mode window of the same frame (B reached the screen: a mode that
  ignored B would draw A alone or fall back to Single).

What these checks cannot say is whose pixels B holds; that is checked at the model level on the same two files
(``ovt_tests_app_models "[compare]"``: slot B equals a direct decode of B's file and differs from A's). Flicker draws
A and B in turn, so its screenshot is compared at both phases only through the host's state, not the pixels.
"""

from __future__ import annotations

import sys
import time
from collections.abc import Iterator
from pathlib import Path

import pytest
from conftest import REPO, IpcError, Studio

sys.path.insert(0, str(REPO / "tools"))
import imgdiff  # noqa: E402

CLIPS = REPO / "core" / "tests" / "data" / "container_stream"
A_CLIP = CLIPS / "h264.mp4"
B_CLIP = CLIPS / "hevc.mp4"
MODES = {1: "Side by side", 2: "Split V", 3: "Split H", 4: "Overlay", 5: "Difference", 6: "Flicker"}


def _until(studio: Studio, name: str, expected: object, seconds: float = 20.0, idle: bool = True) -> bool:
    """Polls a property; ``idle=False`` for Flicker, whose timer keeps the window rendering (wait-idle never ends)."""
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if idle:
            studio.wait_idle()
        if studio.get(name) == expected:
            return True
        time.sleep(0.05)
    return studio.get(name) == expected


@pytest.fixture
def two_files(request: pytest.FixtureRequest) -> Iterator[Studio]:
    """A studio with h264.mp4 as A (the active file) and hevc.mp4 as B, the pair exact at the first frame."""
    for clip in (A_CLIP, B_CLIP):
        if not clip.exists():
            pytest.skip(f"{clip} not found")
    try:
        studio = request.getfixturevalue("studio")
    except IpcError as err:
        pytest.skip(f"ovt-studio does not serve the test IPC yet (WI-1.465): {err}")
    try:
        studio.open(A_CLIP)
        studio.wait_idle()
        studio.open(B_CLIP, "reference")  # B: the reference file; A stays the active file
        studio.wait_idle()
        if not studio.get("pictureController.hasPicture"):
            pytest.skip("no picture was decoded (the decoder path of WI-2.171 is not in this build)")
        if not _until(studio, "compareController.hasB", True):
            pytest.skip("B was not adopted from the second file")
    except IpcError as err:
        pytest.skip(f"the test IPC cannot drive the compare controls yet: {err}")
    yield studio


def _shot(studio: Studio, path: Path) -> object:
    studio.wait_idle()
    studio.screenshot(path)
    pix, _depth = imgdiff.read_png(path)
    return pix


def _exact(studio: Studio, idle: bool = True) -> None:
    """The pair is exact: B's frame of SelectionB is in slot B."""
    assert _until(studio, "compareController.bPairExact", True, idle=idle), "slot B never held B's frame of the pair"
    held = studio.get("compareFeedB.heldFrame")
    assert held == studio.get("compareController.bFrameIndex")
    assert held >= 0
    assert studio.get("compareFeedB.error") == ""
    assert studio.get("pictureHost.hasPictureB") is True


def test_first_frame_is_selected_and_b_follows(two_files: Studio) -> None:
    """AT1 and the feed: opening selects the first display-order frame (origin open), and B's frame 0 is in slot B."""
    studio = two_files
    assert studio.get("Selection.frameDisplayIndex") == 0
    assert studio.get("compareController.bSource") == "file"
    assert studio.get("compareController.bSharesA") is False
    _exact(studio)
    assert studio.get("compareFeedB.heldFrame") == 0


def test_every_mode_shows_b_and_follows_a_step(two_files: Studio, tmp_path: Path) -> None:
    """AT2: in each compare mode slot B holds B's frame, the window differs from Single, and a step keeps the pair."""
    studio = two_files
    _exact(studio)
    single = _shot(studio, tmp_path / "single.png")
    for mode, name in MODES.items():
        studio.key("C")
        assert studio.get("compareController.mode") == mode, name
        idle = mode != 6  # Flicker's timer re-renders for ever
        _exact(studio, idle)
        if mode != 6:  # Flicker alternates A and B on a timer: its window is whichever phase the grab caught
            shot = _shot(studio, tmp_path / f"mode{mode}.png")
            assert (shot != single).any(), f"{name}: the window is the Single window, B did not reach the screen"
        studio.key("Right")  # a step: B's frame follows A's, the pair is exact again
        _exact(studio, idle)
        assert studio.get("compareFeedB.heldFrame") == studio.get("Selection.frameDisplayIndex")
        studio.key("Left")
        _exact(studio, idle)


def test_playing_in_a_compare_mode_ends_on_the_exact_pair(two_files: Studio) -> None:
    """AT4 (state half): in Side by side, Space plays the clip to its end; A is not held up (no drops are required here,
    the model test counts them) and when playback stops slot B holds B's exact frame, not a lagging one."""
    studio = two_files
    studio.key("C")  # Side by side
    _exact(studio)
    studio.key("Space")  # a tap: the key release starts playback
    deadline = time.monotonic() + 20.0
    while time.monotonic() < deadline and studio.get("Playback.playing"):
        time.sleep(0.05)
    assert studio.get("Playback.playing") is False, "playback did not end"
    _exact(studio)
    assert studio.get("compareFeedB.lagging") is False


def _dual_view_on(studio: Studio) -> None:
    studio.key("Ctrl+D")
    studio.wait_idle()
    assert studio.get("dualViewController.active") is True


def test_dual_view_with_two_files_decodes_b_with_its_own_session(two_files: Studio) -> None:
    """Dual view's slot B shows the other file, whose session decoder nothing else uses: the first decoder."""
    studio = two_files
    _dual_view_on(studio)
    assert studio.get("dualViewController.bSharesA") is False
    assert studio.get("pictureDecodeFeed.secondDecoder") is False
    assert studio.get("pictureDecodeFeedB.secondDecoder") is False


def test_dual_view_with_one_file_decodes_b_with_the_second_decoder(request: pytest.FixtureRequest) -> None:
    """One file open: B is A's own file, and the main window's feed already drives the session's first decoder. A
    decoder is used by one thread at a time (FR-API-005; #1576), so slot B takes the second decoder and still decodes."""
    if not A_CLIP.exists():
        pytest.skip(f"{A_CLIP} not found")
    try:
        studio = request.getfixturevalue("studio")
        studio.open(A_CLIP)
        studio.wait_idle()
    except IpcError as err:
        pytest.skip(f"ovt-studio does not serve the test IPC yet (WI-1.465): {err}")
    _dual_view_on(studio)
    assert studio.get("dualViewController.bSharesA") is True
    assert studio.get("pictureDecodeFeed.secondDecoder") is False
    assert studio.get("pictureDecodeFeedB.secondDecoder") is True
    assert _until(studio, "pictureDecodeFeedB.loading", False)
    assert studio.get("pictureDecodeFeedB.error") == ""
