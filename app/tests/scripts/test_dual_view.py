# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Dual view (WI-2.489; chapter 11 section 11.3.2, FR-GUI-021) through the test IPC.

Needs the IPC runner of WI-1.465 (``ovt-studio --test-ipc``): the tests are skipped when the application is not found
or does not serve the IPC yet (the ``studio`` fixture of conftest.py) or when no picture was decoded (the decoder path of
WI-2.171 is not in the build). The IPC has no drag command and cannot open a second file, so this script drives the sync
set with the keys: with one file open slot B shows the same stream, and zoom (`+`) is the property it moves. The pan
variant of acceptance test 1 (pan A by (100, 50) device px, B pans identically; unlock pan, it does not) and acceptance
tests 2 and 3 are test_dual_view_controller.cpp, which sets the controllers directly.

Object names used (commands of chapter 14 section 14.10.3): ``dualViewController`` (``active``), ``pictureController``
and ``pictureControllerB`` (``zoom``), ``lockZoom``, ``dualArrangement``, ``compareCombo``.
"""

from __future__ import annotations

import time
from collections.abc import Iterator

import pytest
from conftest import REPO, IpcError, Studio

SAMPLE = REPO / "tests" / "corpora" / "patterns" / "hlg_patches.mp4"


@pytest.fixture
def single_studio(request: pytest.FixtureRequest) -> Iterator[Studio]:
    """A studio with a decoded file open and Dual view off."""
    if not SAMPLE.exists():
        pytest.skip(f"{SAMPLE} not found")
    try:
        studio = request.getfixturevalue("studio")
    except IpcError as err:
        pytest.skip(f"ovt-studio does not serve the test IPC yet (WI-1.465): {err}")
    try:
        studio.open(SAMPLE)
        studio.wait_idle()
        if not studio.get("pictureController.hasPicture"):
            pytest.skip("no picture was decoded (the decoder path of WI-2.171 is not in this build)")
    except IpcError as err:
        pytest.skip(f"the test IPC cannot drive the Picture panel yet: {err}")
    yield studio


@pytest.fixture
def dual_studio(single_studio: Studio) -> Studio:
    """The same studio with Dual view on (Ctrl+D)."""
    single_studio.key("Ctrl+D")
    single_studio.wait_idle()
    return single_studio


def test_ctrl_d_with_split_compare_sets_single_and_disables_compare(single_studio: Studio) -> None:
    """AT3 (end to end): Given Split compare active, When Dual view is enabled, Then CompareMode is Single and the
    Compare combo is disabled; Ctrl+D again ends Dual view."""
    studio = single_studio
    studio.click("compareSetAsB")  # a compare mode needs B: snapshot the picture as B (as test_compare_modes.py)
    studio.wait_idle()
    if not studio.get("compareController.hasB"):
        pytest.skip("slot B could not be set from the picture, so no Split compare can be made active")
    for _ in range(2):
        studio.key("C")  # Single -> Side by side -> Split vertical
    assert studio.get("compareController.mode") == 2  # the Given: Split compare is active
    assert studio.get("compareCombo.enabled") is True

    studio.key("Ctrl+D")
    studio.wait_idle()
    assert studio.get("dualViewController.active") is True
    assert studio.get("compareController.mode") == 0
    assert studio.get("compareCombo.enabled") is False
    assert studio.get("dualViewController.lockPan") is True  # every lock is on by default
    studio.key("Ctrl+D")
    assert studio.get("dualViewController.active") is False
    assert studio.get("compareCombo.enabled") is True


def test_zoom_follows_the_lock(dual_studio: Studio) -> None:
    """AT1 (zoom variant): locked, zooming A zooms B identically; with the lock off B keeps its zoom."""
    studio = dual_studio
    studio.key("+")
    zoom = studio.get("pictureController.zoom")
    assert studio.get("pictureControllerB.zoom") == pytest.approx(zoom)
    studio.click("lockZoom")  # unlock
    assert studio.get("dualViewController.lockZoom") is False
    studio.key("+")
    assert studio.get("pictureController.zoom") > zoom
    assert studio.get("pictureControllerB.zoom") == pytest.approx(zoom)


def test_arrangement_toggle(dual_studio: Studio) -> None:
    """The arrangement button switches between side-by-side and stacked surfaces."""
    studio = dual_studio
    assert studio.get("dualViewController.vertical") is False
    studio.click("dualArrangement")
    assert studio.get("dualViewController.vertical") is True


def test_overlay_combos_pick_a_mode_per_surface(dual_studio: Studio) -> None:
    """AT2 (selection half): with the overlay lock off the two combos set different modes, and the status text says
    so. The rendered pair is a manual record (WI-2.489.md part B)."""
    studio = dual_studio
    studio.click("lockOverlay")  # unlock
    assert studio.get("dualViewController.lockOverlay") is False
    studio.click("dualOverlayA", 2)  # F3
    studio.click("dualOverlayB", 4)  # F5
    assert studio.get("dualViewController.modesA.mode") == 3
    assert studio.get("dualViewController.modesB.mode") == 5
    assert "overlay A F3 / B F5" in studio.get("dualStatus.text")


@pytest.mark.parametrize("dual", [False, True], ids=["single", "dual"])
def test_a_key_analyses_the_frame_on_screen(single_studio: Studio, dual: bool) -> None:
    """The A key (Analyse frame) reaches the analysis host in single and in Dual view (#1180). The analysis arrives
    asynchronously (seconds on a loaded debug build), so poll for it instead of reading the flag at once."""
    studio = single_studio
    if dual:
        studio.key("Ctrl+D")
        studio.wait_idle()
    studio.click("pictureInput")  # the picture takes key focus; a text field would swallow the letter
    if studio.get("Selection.frameDecodeIndex") < 0:
        # Analyse frame works on the selected frame and opening a file selects none. The chart's click maps the row to
        # x with xOfFrame, which is -1 (a click beside the chart) until the stream index has filled it.
        deadline = time.monotonic() + 30
        while not studio.get("timelineChart.viewCount") and time.monotonic() < deadline:
            time.sleep(0.25)
        studio.click("timelineChart", 3)
        studio.wait_idle()
    assert studio.get("Selection.frameDecodeIndex") >= 0, "no frame could be selected from the timeline"
    studio.key("A")
    deadline = time.monotonic() + 60
    while not studio.get("OverlayModes.hasAnalysis") and time.monotonic() < deadline:
        time.sleep(0.5)
    state = f"frame {studio.get('Selection.frameDecodeIndex')}, jobs {studio.get('JobsModel.activeCount')}"
    assert studio.get("OverlayModes.hasAnalysis") is True, state
