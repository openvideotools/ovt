# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Script 3 of chapter 14 section 14.10.3 (WI-2.584 acceptance test 2): a click on a block fills Selection Info with the
values `ovt analyze` reports for that block.

Opens an H.265 stream, shows the Prediction overlay (F2: partition grids, chapter 11 section 11.4.2), clicks the
picture, waits for the Selection Info model to be ready and compares its rows with the ``ext`` table of the clicked
block (``Selection.blockId``) in ``ovt analyze --frame N --order decode -f json`` for the selected frame.

The comparison is by field name: Selection Info shows ``"0 (PART_2Nx2N)"`` for an enum, ``"—"`` for the schema's
255 "not signalled" sentinel and decimal text otherwise; the JSON export has the enum name or the raw integer.

Spec (folded in by pass 113, #2033): the spec's ``selectionInfo.fields`` is the ``extRows`` list of the Selection Info
model (``selectionInfoModel``), the click target ``picture`` is ``pictureCanvas``, and "enable partitions overlay" is the F2
mode key. The script runs on the in-tree ``hevc.265`` always and on the corpus file ``syn_h265_amp_sao_on`` where it is
fetched.
"""

from __future__ import annotations

import json
import os
import shutil
import subprocess
from pathlib import Path

import pytest
from conftest import REPO
from wi1576_support import DATA, fixture_or_skip, studio_with, wait_for

IN_TREE = DATA / "container_stream" / "hevc.265"
CORPUS_ID = "syn_h265_amp_sao_on"
CLICK = (200, 120)
PANELS = [
    {"area": "center", "panelIds": ["picture"], "currentIndex": 0, "sizeFraction": 1},
    {
        "area": "right",
        "panelIds": ["selection_info"],
        "currentIndex": 0,
        "sizeFraction": 1,
    },
]
NOT_SIGNALLED = "—"
MAX_SCALAR_ELEMENTS = 16  # fb_reflection.cpp kMaxScalarElements
MAX_TABLE_ELEMENTS = 8  # kMaxTableElements


@pytest.fixture(scope="module")
def ovt_cli() -> str:
    path = os.environ.get("OVT") or shutil.which("ovt")
    if not path:
        found = sorted(REPO.glob("build/*/cli/ovt"))
        path = str(found[0]) if found else None
    if not path or not Path(path).exists():
        if os.environ.get("OVT_REQUIRE_ANALYSIS"):  # CI builds the CLI: a skip would prove nothing
            pytest.fail("ovt CLI not found (the CI job builds it)")
        pytest.skip("ovt CLI not found (set OVT or build the CLI)")
    return path


def flatten(value: object, prefix: str = "") -> dict[str, object]:
    """The rows of a JSON ext table as the model names them: ``a.b`` for nested tables; a vector of scalars is one row
    (its list), a vector of tables a count row and ``name[i].field`` rows for the first entries (fb_reflection.cpp)."""
    if isinstance(value, dict):
        out: dict[str, object] = {}
        for key, child in value.items():
            out.update(flatten(child, f"{prefix}.{key}" if prefix else key))
        return out
    if isinstance(value, list) and value and all(isinstance(child, dict) for child in value):
        out = {prefix: f"[{len(value)} entries]"}
        for i, child in enumerate(value[:MAX_TABLE_ELEMENTS]):
            out.update(flatten(child, f"{prefix}[{i}]"))
        return out
    return {prefix: value}


def same_list(shown: str, exported: list) -> bool:
    """A scalar vector row: ``[a, b]`` (at most 16 entries, then `` … (n)``), ``[]`` when empty or absent."""
    if shown == "[]":
        return not exported
    if shown.endswith(" bytes]"):  # a nested buffer shows its size only
        return shown == f"[{len(exported)} bytes]"
    if not (shown.startswith("[") and shown.endswith("]")):
        return False
    inner, cut, total = shown[1:-1].partition(" … (")
    if bool(cut) != (
        len(exported) > MAX_SCALAR_ELEMENTS
    ):  # the row is cut off exactly when the vector is longer than 16
        return False
    if cut and total.rstrip(")") != str(len(exported)):  # "… (n)": n is the length of the whole vector
        return False
    items = inner.split(", ")
    return len(items) == min(len(exported), MAX_SCALAR_ELEMENTS) and all(
        same_value(item, exported[i]) for i, item in enumerate(items)
    )


def same_value(shown: str, exported: object) -> bool:
    if isinstance(exported, list):
        return same_list(shown, exported)
    if shown == NOT_SIGNALLED:
        return exported == 255
    if shown.endswith(")") and " (" in shown:
        number, _, name = shown.partition(" (")
        return exported in (name[:-1], int(number)) if number.lstrip("-").isdigit() else exported == name[:-1]
    if isinstance(exported, bool):
        return shown in (str(int(exported)), str(exported).lower())
    return shown == str(exported)


def current_level(studio) -> dict:
    """The level chip of the Selection Info panel that is shown: ``{"label", "blockId", "current"}``."""
    levels = wait_for(studio, "selectionInfoModel.levels", lambda v: any(level["current"] for level in v))
    return next(level for level in levels if level["current"])


@pytest.mark.parametrize("which", ["in-tree", "corpus"])
def test_a_block_click_shows_the_values_of_ovt_analyze(ovt_studio_exe: str, ovt_cli: str, which: str) -> None:
    path = fixture_or_skip(IN_TREE, CORPUS_ID, which)
    with studio_with(ovt_studio_exe, PANELS) as studio:
        studio.open(path)
        studio.wait_idle()
        studio.key("F2")
        studio.wait_idle()
        studio.click("pictureCanvas", *CLICK)
        studio.wait_idle()
        try:
            wait_for(studio, "selectionInfoModel.state", lambda v: v == "ready", timeout_s=30.0)
        except pytest.fail.Exception as err:
            if "last 'none'" in str(err) and not os.environ.get("OVT_REQUIRE_ANALYSIS"):
                pytest.skip("no analysis for the clicked frame: this build has no analysis plugin for the codec")
            raise
        # The first click shows the coarsest level (the CTU) of the clicked block, and each click at the same spot goes
        # one level down (§11.3.9): click again until the CU is shown. The shown block is not Selection.blockId, which
        # is the leaf.
        leaf_id = studio.get("Selection.blockId")
        shown_level = current_level(studio)
        # §14.10.3 item 3 (#2092): the clicked block is the leaf (Selection.blockId); the compared block is the CU on the
        # path to it.
        for _ in range(4):
            if shown_level["label"] == "CU":
                break
            studio.click("pictureCanvas", *CLICK)
            studio.wait_idle()
            shown_level = current_level(studio)
        assert shown_level["label"] == "CU", f"no CU level in the chain of the clicked block: {shown_level}"
        block_id = shown_level["blockId"]
        decode = studio.get("Selection.frameDecodeIndex")
        rows = wait_for(studio, "selectionInfoModel.extRows", lambda v: bool(v))
    assert isinstance(rows, list)
    placeholders = [r["name"] for r in rows if r["name"] in ("(decode)", "(none)")]
    assert not placeholders, f"Selection Info shows {placeholders} instead of the block's fields"
    shown = {r["name"]: r["value"] for r in rows}
    assert shown, "Selection Info lists no field"

    out = subprocess.run(
        [
            ovt_cli,
            "analyze",
            str(path),
            "--frame",
            str(decode),
            "--order",
            "decode",
            "-f",
            "json",
        ],
        capture_output=True,
        check=True,
        timeout=300,
    )
    frames = json.loads(out.stdout)["result"]
    blocks = {b["id"]: b for b in frames[0]["blocks"]}
    path_to_root = [leaf_id]
    while blocks[path_to_root[-1]].get("parent", -1) in blocks and len(path_to_root) <= len(blocks):
        path_to_root.append(blocks[path_to_root[-1]]["parent"])
    assert block_id in path_to_root, f"the shown CU {block_id} is not on the path {path_to_root} from the clicked block"
    block = blocks[block_id]
    assert block.get("ext_type") == "HevcCu", f"block {block_id} is {block.get('ext_type')}, not an HevcCu"
    exported = flatten(block["ext"])
    assert exported, "ovt analyze lists no HevcCu field for the block"
    # ovt analyze leaves an empty vector out; Selection Info lists it as "[]" (a vector row of the schema).
    absent = {n for n in set(shown) - set(exported) if shown[n] == "[]"}
    for name in absent:
        exported[name] = []
    assert set(shown) == set(exported), f"field names differ: {sorted(set(shown) ^ set(exported))}"
    wrong = {n: (shown[n], exported[n]) for n in shown if not same_value(shown[n], exported[n])}
    assert not wrong, f"values differ (Selection Info, ovt analyze): {wrong}"
    # The proof in the log (pytest -s; the junit system-out) that the script ran and did not skip.
    print(f"SCRIPT3 ran: {path.name} frame {decode} block {block_id} {block['kind']} compared {len(shown)} fields")
