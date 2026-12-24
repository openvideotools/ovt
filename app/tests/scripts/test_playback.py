# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Playback at 1x in the running application (WI-1.470; chapter 11 section 11.2.3, FR-DEC-009; #1368).

This is the real-time record of acceptance test 2: it presses Space, lets the clip play for ``OVT_PLAYBACK_SECONDS``
(default 3) and presses Space again, then prints what the status bar counted. The pacing logic is tested on a fake clock
in CI (``ovt_tests_app_models "[playback]"``); this script needs a real clock, a decoder and a display session, so it is
run by hand on the Mac Mini (docs/acceptance/wi/WI-1.470.md). CI runs it once, as its own CTest entry
(``gui_playback_pytest``, which fails on any skip) with the default 3-frame clip: Space plays it to its end by itself.

``OVT_PLAYBACK_FILE`` names the clip (default ``tests/corpora/patterns/hlg_patches.mp4``); ``OVT_PLAYBACK_MAX_DROPS``,
when set, makes the test fail above that many dropped frames (0 for the hardware path), else it only reports.
"""

from __future__ import annotations

import os
import time
from collections.abc import Iterator
from pathlib import Path

import pytest
from conftest import REPO, IpcError, Studio

SAMPLE = Path(os.environ.get("OVT_PLAYBACK_FILE", REPO / "tests" / "corpora" / "patterns" / "hlg_patches.mp4"))
SECONDS = float(os.environ.get("OVT_PLAYBACK_SECONDS", "3"))


@pytest.fixture
def playing_studio(request: pytest.FixtureRequest) -> Iterator[Studio]:
    """A studio with a decoded file open and playback paused."""
    if not SAMPLE.exists():
        pytest.skip(f"{SAMPLE} not found")
    try:
        studio = request.getfixturevalue("studio")
    except IpcError as err:
        pytest.skip(f"ovt-studio does not serve the test IPC yet (WI-1.465): {err}")
    try:
        studio.open(SAMPLE)
        studio.wait_idle()
        if not studio.get("Playback.available"):
            pytest.skip("Playback is not available (no indexed stream)")
        if not studio.get("pictureController.hasPicture"):
            pytest.skip("no picture was decoded (the decoder path of WI-2.171 is not in this build)")
    except IpcError as err:
        pytest.skip(f"the test IPC cannot drive Playback yet: {err}")
    yield studio


def _studio_log(studio: Studio) -> list[str]:
    """The "OVT:" lines the application has written to stderr so far (the pipe is read without blocking)."""
    stream = getattr(getattr(studio.ipc, "_process", None), "stderr", None)
    if stream is None:
        return []
    os.set_blocking(stream.fileno(), False)
    try:
        data = stream.read() or b""
    except OSError:
        return []
    text = data.decode(errors="replace") if isinstance(data, bytes) else str(data)
    return [line for line in text.splitlines() if "OVT:" in line]


def test_space_plays_the_clip_at_one_times(playing_studio: Studio) -> None:
    """AT2: Space plays, the selection follows the clock, Space pauses; the drop count is reported."""
    studio = playing_studio
    first = studio.get("Selection.frameDisplayIndex")
    studio.key("Space")  # a tap: the key release starts playback
    started = time.monotonic()
    time.sleep(SECONDS)
    still_playing = studio.get("Playback.playing")
    elapsed = time.monotonic() - started
    if still_playing:
        studio.key("Space")
    assert studio.get("Playback.playing") is False
    fps = studio.get("Playback.frameRate")
    presented = studio.get("Playback.presentedFrames")
    dropped = studio.get("Playback.droppedFrames")
    reached = studio.get("Selection.frameDisplayIndex")
    print(
        f"playback: {SAMPLE.name} {fps:.2f} fps, {elapsed:.2f} s, frames {first} -> {reached}, presented {presented}, "
        f"dropped {dropped}, ended at the end of the stream: {not still_playing}"
    )
    for name in ("active", "visible", "visibility"):
        try:  # a window that is not frontmost or is occluded gets fewer drawables from macOS: say which it was
            print(f"mainWindow.{name} = {studio.get(f'mainWindow.{name}')}")
        except IpcError as err:
            print(f"mainWindow.{name}: {err}")
    for line in _studio_log(studio):
        print(line)  # the "playback stopped" line and the decoder lines of the application
    assert reached > first
    if not still_playing:
        return  # the clip is shorter than SECONDS: it stopped at its end by itself
    expected = fps * elapsed
    assert abs((reached - first) - expected) <= max(3.0, 0.1 * expected)  # the selection kept the clock
    limit = os.environ.get("OVT_PLAYBACK_MAX_DROPS")
    if limit is not None:
        assert dropped <= int(limit)
