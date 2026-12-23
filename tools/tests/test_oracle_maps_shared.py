# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""The WI-0.555 normalisers take their flat name maps from tools/oracle_maps (WI-1.236b, #1119).

A normaliser map (``tests/oracles/normalize/*_map.json``) lists the flat names a box takes under ``shared`` and
keeps only box-specific and value-converting entries under ``box``.
"""

from __future__ import annotations

import json
import os
import shutil
import subprocess
import sys
from pathlib import Path
from typing import Any

import pytest

REPO = Path(__file__).resolve().parents[2]
NORM = REPO / "tests" / "oracles" / "normalize"
MAPS = REPO / "tools" / "oracle_maps"
FIX = Path(__file__).resolve().parent / "fixtures" / "oracles"

# (normaliser map, shared flat map, normaliser, fixture)
PAIRS = [
    ("gpac_field_map", "mp4box_fields", "mp4box_diso", "mp4box_diso_frag.xml"),
    ("mp4ff_field_map", "mp4ff_fields", "mp4ff_info", "mp4ff_info_frag.txt"),
]


def load(path: Path) -> Any:
    return json.loads(path.read_text(encoding="utf-8"))


@pytest.mark.parametrize(("local", "flat", "script", "fixture"), PAIRS)
def test_no_flat_entry_is_left_in_a_normaliser_map(local: str, flat: str, script: str, fixture: str) -> None:
    shared_map, local_map = load(MAPS / f"{flat}.json"), load(NORM / f"{local}.json")
    for fourcc, names in local_map["shared"].items():
        for name in names:
            assert name in shared_map, f"{local}: shared {fourcc}.{name} is not in {flat}.json"
            assert name not in local_map["box"].get(fourcc, {}), f"{local}: {fourcc}.{name} listed twice"
    for fourcc, entries in local_map["box"].items():
        for name, target in entries.items():
            assert target != shared_map.get(name), f"{local}: {fourcc}.{name} duplicates {flat}.json"


def test_mediainfo_hdr_map_holds_value_tables_only() -> None:
    """MediaInfo's value -> H.273 code tables are not flat name entries; the names are mediainfo_hdr.json's."""
    tables = load(NORM / "mediainfo_hdr_map.json")
    assert all(isinstance(v, dict) for v in tables.values())
    assert not set(tables) & set(load(MAPS / "mediainfo_hdr.json"))


@pytest.mark.parametrize(("local", "flat", "script", "fixture"), PAIRS)
def test_an_edited_flat_entry_changes_the_normaliser_output(
    tmp_path: Path, local: str, flat: str, script: str, fixture: str
) -> None:
    def run(maps_dir: Path | None) -> dict[str, Any]:
        env = {**os.environ}
        if maps_dir:
            env["OVT_ORACLE_MAPS_DIR"] = str(maps_dir)
        proc = subprocess.run(
            [sys.executable, "-I", str(NORM / f"{script}.py"), str(FIX / fixture)],
            capture_output=True, text=True, check=False, env=env,
        )  # fmt: skip
        assert proc.returncode == 0, proc.stderr
        return {b["path"]: b.get("fields", {}) for b in json.loads(proc.stdout)}

    shared_map = load(MAPS / f"{flat}.json")
    # an oracle name taken from the shared map by every box that lists it (not overridden in `box`)
    local_map = load(NORM / f"{local}.json")
    name = next(n for n in local_map["shared"]["mvhd"] if n not in local_map["box"].get("mvhd", {}))
    old = shared_map[name]
    edited = tmp_path / "maps"
    shutil.copytree(MAPS, edited)
    (edited / f"{flat}.json").write_text(json.dumps({**shared_map, name: old + "_renamed"}), encoding="utf-8")
    before, after = run(None), run(edited)
    assert old in before["moov/mvhd"] and old + "_renamed" not in before["moov/mvhd"]
    assert old + "_renamed" in after["moov/mvhd"] and old not in after["moov/mvhd"]
    assert before["moov/mvhd"][old] == after["moov/mvhd"][old + "_renamed"]
