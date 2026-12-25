# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Histogram panel (WI-1.471; chapter 4 FR-GUI-001, FR-PLN-006) end to end: the real application opens an in-tree
file, the Histogram panel docked on the right counts the picture the Picture panel shows, and follows zoom and the
plane selector.

Needs the IPC runner of WI-1.465 (``ovt-studio --test-ipc``); skipped only when the application is not found or was
built without the IPC. The file is committed (``core/tests/data/container_stream/hevc.mp4``), so a build that decodes
no picture from it fails here instead of skipping: that is the gap this script exists to catch.

Object names used (commands of chapter 14 section 14.10.3): ``histogramModel`` (``valid``, ``samples``, ``binCount``,
``bitDepth``, ``plane``, ``lumaRegion``, ``rangeLow``, ``rangeHigh``, ``revision``, ``latencyMs``) and
``pictureController`` (``hasPicture``).
"""

from __future__ import annotations

import json
import shutil
import subprocess
import tempfile
from collections.abc import Iterator
from pathlib import Path

import pytest
from conftest import REPO, IpcError, Studio, launch_studio

SAMPLE = REPO / "core" / "tests" / "data" / "container_stream" / "hevc.mp4"

# The Analyze preset's centre and bottom with the Histogram alone on the right (layouts.json of section 11.2.2), so
# the panel exists from the start: the IPC has no command for View > Panels.
LAYOUT = {
    "layouts_version": 1,
    "current": {
        "preset": "Analyze",
        "leftVisible": False,
        "rightVisible": True,
        "bottomVisible": True,
        "leftSize": 0.18,
        "rightSize": 0.3,
        "bottomSize": 0.28,
        "groups": [
            {"area": "center", "panelIds": ["picture"], "currentIndex": 0, "sizeFraction": 1},
            {"area": "right", "panelIds": ["histogram"], "currentIndex": 0, "sizeFraction": 1},
            {"area": "bottom", "panelIds": ["timeline"], "currentIndex": 0, "sizeFraction": 1},
        ],
    },
}


@pytest.fixture
def histogram_studio(ovt_studio_exe: str) -> Iterator[Studio]:
    """ovt-studio with the Histogram panel docked and SAMPLE open."""
    workdir = Path(tempfile.mkdtemp(prefix="ovt-ipc-"))
    (workdir / "config").mkdir()
    (workdir / "config" / "layouts.json").write_text(json.dumps(LAYOUT), encoding="utf-8")
    process, client = launch_studio(ovt_studio_exe, workdir)
    try:
        studio = Studio(client)
        studio.open(SAMPLE)
        studio.wait_idle()
        yield studio
    finally:
        client.close()
        process.terminate()
        try:
            process.wait(timeout=10)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
        shutil.rmtree(workdir, ignore_errors=True)


def area(rect: dict) -> int:
    return int(rect["width"]) * int(rect["height"])


def wait_for_count(studio: Studio, after: int) -> None:
    studio.wait_idle()
    assert studio.get("histogramModel.revision") > after, "the histogram did not recount"


def test_histogram_counts_the_opened_file(histogram_studio: Studio) -> None:
    """AT5: Given a file opened in ovt-studio and the Histogram panel docked, When the first picture shows, Then the
    panel counts every visible luma sample in 2^bd bins with the limited-range markers; When the view zooms in, Then
    it recounts the smaller region within 100 ms; When plane U is chosen (key 3), Then it counts chroma with the
    chroma markers."""
    studio = histogram_studio
    try:
        assert studio.get("pictureController.hasPicture"), f"no picture decoded from {SAMPLE.name}"
        assert studio.get("histogramModel.valid"), studio.get("histogramModel.status")
    except IpcError as err:
        pytest.fail(f"the Histogram panel is not reachable over the test IPC: {err}")
    bd = studio.get("histogramModel.bitDepth")
    assert studio.get("histogramModel.binCount") == 1 << bd
    assert studio.get("histogramModel.plane") == 0
    fit = studio.get("histogramModel.lumaRegion")
    assert area(fit) > 0
    assert studio.get("histogramModel.samples") == area(fit)
    assert studio.get("histogramModel.rangeLow") == 16 << (bd - 8)
    assert studio.get("histogramModel.rangeHigh") == 235 << (bd - 8)

    # The 64 x 48 fixture fits at a large zoom, so zoom in (+, about the centre) until part of it leaves the view.
    zoomed = fit
    for _ in range(8):
        revision = studio.get("histogramModel.revision")
        studio.key("+")
        wait_for_count(studio, revision)
        zoomed = studio.get("histogramModel.lumaRegion")
        if area(zoomed) < area(fit):
            break
    assert area(zoomed) < area(fit), "zooming in never hid part of the picture"
    assert studio.get("histogramModel.samples") == area(zoomed)
    assert studio.get("histogramModel.latencyMs") <= 100.0

    revision = studio.get("histogramModel.revision")
    studio.key("3")  # plane U
    wait_for_count(studio, revision)
    assert studio.get("histogramModel.plane") == 1
    assert studio.get("histogramModel.rangeHigh") == 240 << (bd - 8)
