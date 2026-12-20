# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Tests of tools/golden.py (WI-1.236): the coverage report and the container field maps."""

from __future__ import annotations

import json
import os
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
import golden


@pytest.fixture(scope="module")
def registry() -> dict:
    return golden.build_registry()


def write_dump(d: Path, name: str, tree: dict) -> None:
    (d / f"{name}_gpac.json").write_text(json.dumps({"IsoMediaFile": tree}))


def box(type_: str, **children) -> dict:
    return {"@Type": type_, **children}


def test_registry_has_hand_decoders_and_kinds(registry):
    assert registry["boxes"]["mvhd"]["hand_decoder"] is True
    assert registry["boxes"]["moov"]["kind"] == "Container"
    assert "stsd" in registry["wildcard_parents"]


def test_coverage_counts_types_and_pairs(tmp_path, registry, capsys):
    # mvhd: hand decoder; moov: container; mp4a under stsd: wildcard decoder; zzzz: unknown box
    tree = box("moov", a=box("mvhd"), b=box("stsd", c=box("mp4a")), d=box("zzzz"))
    write_dump(tmp_path, "one", tree)
    write_dump(tmp_path, "two", box("moov", a=box("mvhd")))
    reg = tmp_path / "reg.json"
    reg.write_text(json.dumps(registry))
    assert golden.main(["coverage", "--features", str(tmp_path), "--registry", str(reg), "--min", "50"]) == 0
    out = capsys.readouterr().out
    assert "distinct box types exercised: 5, decoded: 4 (80.0 %)" in out
    assert "pairs exercised: 7, decoded: 6 (85.7 %)" in out
    assert golden.main(["coverage", "--features", str(tmp_path), "--registry", str(reg), "--min", "90"]) == 1
    assert "'zzzz'" in capsys.readouterr().out


def test_coverage_metric_types(tmp_path, registry):
    write_dump(tmp_path, "one", box("moov", a=box("mvhd"), d=box("zzzz")))
    reg = tmp_path / "reg.json"
    reg.write_text(json.dumps(registry))
    args = ["coverage", "--features", str(tmp_path), "--registry", str(reg), "--metric", "types"]
    assert golden.main([*args, "--min", "60"]) == 0
    assert golden.main([*args, "--min", "70"]) == 1


def test_gpac_a9_fourcc_and_pseudo_types(tmp_path):
    write_dump(tmp_path, "x", box("udta", a=box("A9too"), b=box("!mof")))
    types, n = golden.corpus_types(tmp_path)
    assert n == 1
    assert set(types) == {"udta", "\xa9too"}


def test_missing_features_dir_is_a_usage_error(tmp_path, capsys):
    assert golden.main(["coverage", "--features", str(tmp_path), "--registry", str(tmp_path / "r.json")]) == 2


def test_registry_is_written_when_missing(tmp_path, registry, capsys):
    write_dump(tmp_path, "x", box("moov"))
    reg = tmp_path / "sub" / "reg.json"
    assert golden.main(["coverage", "--features", str(tmp_path), "--registry", str(reg)]) == 0
    assert json.loads(reg.read_text())["boxes"].keys() == registry["boxes"].keys()


def test_field_maps_shape_and_size():
    maps = golden.load_maps()
    assert set(maps) == {"mediainfo_hdr.json", "mp4box_fields.json", "mp4ff_fields.json"}
    assert len(maps["mp4box_fields.json"]) >= 60


def test_field_map_values_are_emitted_by_decoders(registry):
    """WI-1.236 AT2: no mapped name is unknown to the hand decoders."""
    assert golden.unknown_map_values(golden.load_maps(), set(registry["emitted_fields"])) == []


def test_unknown_map_value_is_reported():
    assert golden.unknown_map_values({"m.json": {"A": "nope"}}, {"yes"}) == [("m.json", "A", "nope")]


@pytest.mark.skipif("OVT_FFC_FEATURES" not in os.environ, reason="needs the FileFormatConformance file_features dir")
def test_real_corpus_meets_95_percent(tmp_path):
    reg = tmp_path / "reg.json"
    assert golden.main(["coverage", "--features", os.environ["OVT_FFC_FEATURES"], "--registry", str(reg)]) == 0
