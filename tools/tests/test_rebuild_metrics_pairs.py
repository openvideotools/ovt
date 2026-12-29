# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""tools/ci/rebuild_metrics_pairs.py (#1026 A1): its plan still matches recipes.json and the manifest."""

from __future__ import annotations

import json
import sys
from pathlib import Path

TOOLS = Path(__file__).resolve().parent.parent
REPO = TOOLS.parent
sys.path.insert(0, str(TOOLS / "ci"))

import rebuild_metrics_pairs as rmp  # noqa: E402

gen = rmp.gen


def test_every_rebuilt_id_is_a_recipe_and_a_manifest_entry_with_hashes() -> None:
    doc = gen.load_recipes(gen.DEFAULT_RECIPES)
    entries = {e["id"]: e for e in json.loads(gen.DEFAULT_MANIFEST.read_text(encoding="utf-8"))["entries"]}
    for cid in rmp.REBUILT:
        assert cid in doc["_ids"], cid
        assert entries[cid].get("files"), cid  # the rebuilt files are checked against these


def test_skipped_steps_are_the_ones_that_make_the_handed_over_files() -> None:
    doc = gen.load_recipes(gen.DEFAULT_RECIPES)
    for cid, plan in rmp.REBUILT.items():
        steps = doc["_ids"][cid]["steps"]
        for i in plan["skip"]:
            named = {a for argv in gen.step_argvs(steps[i]) for a in argv}
            assert named & set(plan["handed"]), (cid, i)
        for i, step in enumerate(steps):
            if i in plan["skip"]:
                continue
            tool = gen.step_argvs(step)[0][0]
            assert tool in {"ffmpeg", "cp", "{python}"}, (cid, i, tool)  # no encoder runs outside the image


def test_a_missing_handed_over_file_is_a_clear_input_error(tmp_path: Path) -> None:
    rc = rmp.main(
        [
            "--handover",
            str(tmp_path / "h"),
            "--corpora",
            str(tmp_path / "c"),
            "--work",
            str(tmp_path / "w"),
            "--out",
            str(tmp_path / "o"),
            "--ids",
            "syn_metrics_1080p_pair",
        ]  # fmt: skip
    )
    assert rc != 0
    assert not (tmp_path / "o" / "syn_metrics_1080p_pair").exists()
