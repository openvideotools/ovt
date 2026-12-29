# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""WI-1.457c: the Syntax panel of a unit past frame 10 000 (no index tree, section 7.4.5) through the real shell.

``syn_h264_lazy_10100`` has 10 100 frames, so the VCL units after frame 10 000 carry no tree in the index and the panel
parses them on demand (WI-1.457b). Each test selects a unit in the Syntax panel, waits for idle and compares the
panel with ``ovt syntax <file> --unit <n> -f json``: the number of node rows (``syntaxTree.nodeCount``) and every
node name (each CLI node must be found by path in the panel's tree). The 200 ms budget is asserted by the model
test of WI-1.457b, not here.
"""

from __future__ import annotations

import json
import os
import shutil
import subprocess
from pathlib import Path

import pytest
from conftest import REPO, Studio

CORPUS_ID = "syn_h264_lazy_10100"
VCL_TYPES = {1, 5}  # H.264 non-IDR and IDR slice units
LAZY_DECODE_INDEX = 10050


def corpus_root() -> Path:
    env = os.environ.get("OVT_CORPORA_DIR")
    if env:
        return Path(env)
    if os.uname().sysname == "Darwin":
        return Path.home() / "Library" / "Caches" / "org.openvideotools.ovt" / "corpora"
    cache = os.environ.get("XDG_CACHE_HOME")
    return (Path(cache) if cache else Path.home() / ".cache" / "ovt") / "corpora"


def generate(out_dir: Path) -> Path | None:
    """Runs the recipe of tests/corpora/synthetic/recipes.json with the tools on PATH (the file is generated, not fetched)."""
    if not (shutil.which("ffmpeg") and shutil.which("x264")):
        return None
    recipes = json.loads((REPO / "tests" / "corpora" / "synthetic" / "recipes.json").read_text(encoding="utf-8"))
    recipe = next(r for r in recipes["recipes"] if r["id"] == CORPUS_ID)
    (step,) = recipe["steps"]
    first, second = step["pipe"]
    producer = subprocess.Popen([*first], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, cwd=out_dir)
    consumer = subprocess.run([*second], stdin=producer.stdout, cwd=out_dir, capture_output=True, check=False)
    producer.wait()
    target = out_dir / recipe["files"][0]
    return target if consumer.returncode == 0 and producer.returncode == 0 and target.is_file() else None


@pytest.fixture(scope="module")
def stream(tmp_path_factory: pytest.TempPathFactory) -> Path:
    entry = corpus_root() / CORPUS_ID
    if (entry / ".ok").is_file():
        files = [f for f in entry.iterdir() if f.is_file() and f.name != ".ok"]
        if len(files) == 1:
            return files[0]
    made = generate(tmp_path_factory.mktemp("lazy"))
    if made is None:
        if os.environ.get("OVT_REQUIRE_GENERATED_CORPORA"):  # CI: a skip would prove nothing
            pytest.fail(f"{CORPUS_ID} is not in the corpus cache and ffmpeg/x264 cannot generate it")
        pytest.skip(f"{CORPUS_ID} is not in the corpus cache and ffmpeg/x264 are not available to generate it")
    return made


@pytest.fixture(scope="module")
def ovt_cli() -> str:
    path = os.environ.get("OVT") or shutil.which("ovt")
    if not path:
        found = sorted(REPO.glob("build/*/cli/ovt"))
        path = str(found[0]) if found else None
    if not path or not Path(path).exists():
        if os.environ.get("OVT_REQUIRE_GENERATED_CORPORA"):
            pytest.fail("ovt CLI not found (the CI job builds it)")
        pytest.skip("ovt CLI not found (set OVT or build the CLI)")
    return path


def cli_json(ovt: str, stream: Path, *args: str) -> dict:
    out = subprocess.run(
        [ovt, "syntax", str(stream), *args, "-f", "json"], capture_output=True, check=True, timeout=120
    )
    return json.loads(out.stdout)["result"]


def first_vcl_unit(ovt: str, stream: Path, decode_index: int) -> int:
    units = cli_json(ovt, stream, "--frame", str(decode_index), "--order", "decode")["units"]
    vcl = [u["index"] for u in units if u["type"] in VCL_TYPES]
    assert vcl, f"no VCL unit in decode index {decode_index}"
    return min(vcl)


def flatten(node: dict, prefix: str = "") -> list[str]:
    path = f"{prefix}/{node['name']}" if prefix else node["name"]
    paths = [path]
    for child in node.get("children", []):
        paths.extend(flatten(child, path))
    return paths


def select_unit_in_panel(studio: Studio, unit: int) -> None:
    """Types the unit number into the Syntax panel's unit box (the Unit list shows only the rows near the top)."""
    studio.wait_idle(60000)
    studio.click("syntaxUnitSpin")
    studio.key("Ctrl+A")
    for digit in str(unit):
        studio.key(digit)
    studio.key("Return")
    studio.wait_idle(20000)
    assert studio.get("syntaxTree.unitIndex") == unit


def check_unit(studio: Studio, ovt: str, stream: Path, unit: int) -> None:
    select_unit_in_panel(studio, unit)
    tree = cli_json(ovt, stream, "--unit", str(unit))
    paths = flatten(tree)
    assert studio.get("syntaxTree.state") == "ready"
    assert studio.get("syntaxTree.nodeCount") == len(paths)
    for path in paths:
        studio.select_syntax_node(f"units[{unit}]/{path}")  # raises when the panel has no such node


def test_at1_vcl_unit_past_frame_10000_shows_its_syntax(studio: Studio, stream: Path, ovt_cli: str) -> None:
    unit = first_vcl_unit(ovt_cli, stream, LAZY_DECODE_INDEX)
    studio.wait_idle(20000)
    studio.open(stream)
    check_unit(studio, ovt_cli, stream, unit)


def test_at2_first_vcl_unit_of_frame_0_shows_its_syntax(studio: Studio, stream: Path, ovt_cli: str) -> None:
    unit = first_vcl_unit(ovt_cli, stream, 0)
    studio.wait_idle(20000)
    studio.open(stream)
    check_unit(studio, ovt_cli, stream, unit)
