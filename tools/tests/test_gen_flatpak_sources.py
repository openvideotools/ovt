# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Tests of tools/gen_flatpak_sources.py and the Flatpak files of WI-0.071 (chapter 13 §13.6.1)."""

from __future__ import annotations

import json
import re
import shutil
import subprocess
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
SCRIPT = REPO / "tools" / "gen_flatpak_sources.py"
APP_ID = "org.openvideotools.Studio"


def run(*args: str, root: Path = REPO) -> subprocess.CompletedProcess:
    return subprocess.run(
        [sys.executable, "-I", str(SCRIPT), "--root", str(root), *args],
        capture_output=True,
        text=True,
        check=False,
    )


def copy_inputs(dest: Path) -> Path:
    """The files the generator reads, copied so a test can change them."""
    for rel in (
        "third_party/VERSIONS.md",
        "flatpak",
        "plugins/ovt-plugin-aom/patches",
        "plugins/ovt-plugin-de265/patches",
        "third_party/patches/libplacebo",
        "third_party/vcpkg-overlays",
    ):
        src = REPO / rel
        target = dest / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        if src.is_dir():
            shutil.copytree(src, target)
        else:
            shutil.copy(src, target)
    return dest


def manifest_modules(name: str) -> list[str]:
    text = (REPO / "flatpak" / name).read_text(encoding="utf-8")
    return re.findall(r"^\s+- (modules/[\w.-]+\.json)", text, re.MULTILINE)


def test_committed_modules_are_current() -> None:
    result = run("--check")
    assert result.returncode == 0, result.stderr


def test_every_source_is_hashed_and_patches_exist() -> None:
    for path in sorted((REPO / "flatpak/modules").glob("*.json")):
        if path.name == "vcpkg-ports.lock.json":
            continue
        module = json.loads(path.read_text(encoding="utf-8"))
        assert module["name"] == path.stem or path.stem == "nlohmann-json"
        archives = [s for s in module["sources"] if s["type"] == "archive"]
        assert len(archives) == 1, path.name
        assert re.fullmatch(
            r"[0-9a-f]{64}|[0-9a-f]{128}",
            archives[0].get("sha256", archives[0].get("sha512", "")),
        ), path
        assert archives[0]["url"].startswith("https://"), path
        for source in module["sources"]:
            if source["type"] == "patch":
                assert (path.parent / source["path"]).is_file(), (
                    path.name,
                    source["path"],
                )


def test_check_fails_when_a_pin_changes(tmp_path: Path) -> None:
    root = copy_inputs(tmp_path)
    versions = root / "third_party/VERSIONS.md"
    text = versions.read_text(encoding="utf-8")
    old = "9e9775180dec7dfd61a79e00bda3809d43891aee6b2e331ff7f26986207ea22e"
    assert old in text
    versions.write_text(text.replace(old, "0" * 64, 1), encoding="utf-8")
    result = run("--check", root=root)
    assert result.returncode == 1
    assert "libaom.json is out of date" in result.stderr
    assert run(root=root).returncode == 0  # regenerating repairs it
    assert run("--check", root=root).returncode == 0


def test_check_fails_when_the_baseline_moves(tmp_path: Path) -> None:
    root = copy_inputs(tmp_path)
    versions = root / "third_party/VERSIONS.md"
    text = versions.read_text(encoding="utf-8")
    old = "9eec002df1cd109f8f104cd966a763daf9751489"
    versions.write_text(text.replace(old, "1" * 40, 1), encoding="utf-8")
    result = run("--check", root=root)
    assert result.returncode == 1
    assert "--update-lock" in result.stderr


def test_manifests_list_every_generated_module() -> None:
    main = set(manifest_modules(f"{APP_ID}.yml"))
    codecs = set(manifest_modules(f"{APP_ID}.Codecs.yml"))
    for module in main | codecs:
        assert (REPO / "flatpak" / module).is_file(), module
    generated = {
        f"modules/{p.name}" for p in (REPO / "flatpak/modules").glob("*.json")
    } - {"modules/vcpkg-ports.lock.json"}
    assert generated == main | codecs
    assert "modules/libde265.json" in codecs and "modules/libde265.json" not in main
    text = (REPO / "flatpak" / f"{APP_ID}.yml").read_text(encoding="utf-8")
    assert "-DOVT_USE_VCPKG=OFF" in text
    assert "extra-data" not in text


def test_metainfo_and_desktop_agree() -> None:
    meta = ET.parse(REPO / "app/resources" / f"{APP_ID}.metainfo.xml").getroot()
    assert meta.findtext("id") == APP_ID
    assert meta.find("launchable").text == f"{APP_ID}.desktop"
    desktop = (REPO / "app/resources" / f"{APP_ID}.desktop").read_text(encoding="utf-8")
    assert f"Icon={APP_ID}\n" in desktop
    assert "Exec=ovt-studio %F\n" in desktop
    ext = ET.parse(REPO / "flatpak" / f"{APP_ID}.Codecs.metainfo.xml").getroot()
    assert ext.get("type") == "addon" and ext.findtext("extends") == APP_ID
