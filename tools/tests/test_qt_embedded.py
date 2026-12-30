# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Tests of tools/qt_embedded.py, tools/qt_attributions.py and the Qt section of gen_notices (WI-0.060, §15.6)."""

from __future__ import annotations

import contextlib
import io
import json
import re
import sys
from pathlib import Path

import pytest

TOOLS = Path(__file__).resolve().parents[1]
REPO = TOOLS.parent
sys.path.insert(0, str(TOOLS))

import gen_notices as gn  # noqa: E402
import qt_attributions as qa  # noqa: E402
import qt_embedded as qe  # noqa: E402

DATA = REPO / "third_party" / "qt-embedded"


def have_text(record: dict) -> bool:
    """A record carries its own licence file, or the standard texts of all its ids are in spdx/ or LICENSES/."""
    ids = [i.strip() for i in qe.SPDX_SPLIT.split(record["spdx"]) if i.strip()]
    standard = {p.stem for p in (DATA / "spdx").glob("*.txt")} | {p.stem for p in (REPO / "LICENSES").glob("*.txt")}
    return bool(record["files"]) or all(i in standard for i in ids)


@pytest.mark.parametrize("platform", qe.PLATFORMS)
def test_every_file_the_records_name_exists_and_every_record_has_a_text(platform):
    for r in qe.load(DATA, platform):
        assert have_text(r), r["name"]
        for rel in r["files"]:
            assert (DATA / "licenses" / rel).is_file(), rel
    lines = qe.render(DATA, platform, "6.8.3", REPO / "LICENSES")
    assert lines[0] == "## Code embedded in Qt\n"


def test_platforms_select_their_own_records():
    names = {p: {r["name"] for r in qe.load(DATA, p)} for p in qe.PLATFORMS}
    assert "Cocoa Platform Plugin" in names["macos"] and "Cocoa Platform Plugin" not in names["linux"]
    assert "XCB-XInput" in names["linux"] and "XCB-XInput" not in names["macos"]
    assert "Native Style for Android" in names["android"] and "Native Style for Android" not in names["linux"]
    assert "Intel Embree" in names["macos"] and "Intel Embree" not in names["android"]
    assert "Freetype 2" in names["linux"] and "Freetype 2" not in names["macos"]
    for common in ("HarfBuzz-NG", "LibPNG", "PCRE2", "glslang", "xatlas", "Tiny OpenEXR"):
        assert all(common in n for n in names.values()), common


def test_unknown_platform_is_an_error():
    with pytest.raises(ValueError):
        qe.load(DATA, "windows")


def test_section_carries_copyright_texts_and_the_acknowledgements():
    text = "\n".join(qe.render(DATA, "linux", "6.8.3", REPO / "LICENSES"))
    assert "Portions of this software are copyright © 2024 The FreeType Project" in text
    assert "based in part on the work of the Independent JPEG Group" in text
    assert "### Qt: glslang" in text and "**AML-glslang**" in text and "**LicenseRef-MIT-Khronos-old**" in text
    assert "**FTL**" in text and "**IJG**" in text
    assert "Copyright (c) 1997-2024 University of Cambridge" in text  # PCRE2


def _qt_report(tmp_path: Path) -> list[str]:
    (tmp_path / "report.json").write_text(
        json.dumps(
            {
                "inventory": [
                    {
                        "component": "Qt6::Core",
                        "version": "6.8.3",
                        "license": "LGPL-3.0-only AND GPL-3.0-only",
                        "chosen": "LGPL-3.0-only AND GPL-3.0-only",
                        "source": "third_party",
                        "targets": ["ovt_studio"],
                    }
                ]
            }
        )
    )
    (tmp_path / "VERSIONS.md").write_text(
        "| Name | Version | Licence | URL | Patches |\n|---|---|---|---|---|\n| Qt | 6.8.3 | LGPL-3.0-only | <https://qt.io> | – |\n"
    )
    qtl = tmp_path / "qtl"
    qtl.mkdir()
    (qtl / "GPL-3.0.txt").write_text("GPL text\n")
    return [
        "--report", str(tmp_path / "report.json"),
        "--versions", str(tmp_path / "VERSIONS.md"),
        "--qt-licenses", str(qtl),
        "--artifact", "macos-app",
        "--version", "0.1.0",
        "--root", str(tmp_path),
    ]  # fmt: skip


def _run(args: list[str]) -> tuple[int, str]:
    err = io.StringIO()
    with contextlib.redirect_stderr(err):
        return gn.main(args), err.getvalue()


def test_gen_notices_adds_the_section_when_qt_is_linked_and_is_deterministic(tmp_path):
    base = _qt_report(tmp_path)
    plain = tmp_path / "plain.md"
    assert _run([*base, "--out", str(plain)])[0] == 0
    assert "Code embedded in Qt" not in plain.read_text()
    a, b = tmp_path / "a.md", tmp_path / "b.md"
    extra = ["--qt-embedded", str(DATA), "--qt-platform", "macos"]
    assert _run([*base, *extra, "--out", str(a)])[0] == 0
    assert _run([*base, *extra, "--out", str(b)])[0] == 0
    assert a.read_bytes() == b.read_bytes() and b"\r" not in a.read_bytes()
    text = a.read_text()
    assert text.index("## Licence texts") < text.index("## Code embedded in Qt") < text.index("## Files derived")
    assert "Cocoa Platform Plugin" in text and "XCB-XInput" not in text


def test_qt_embedded_without_platform_is_a_usage_error(tmp_path):
    code, err = _run([*_qt_report(tmp_path), "--qt-embedded", str(DATA), "--out", str(tmp_path / "x.md")])
    assert code == 2 and "--qt-platform" in err


def test_collector_copies_texts_and_rejects_a_missing_file(tmp_path, monkeypatch):
    src = tmp_path / "src"
    comp = src / "qtbase" / "src" / "3rdparty" / "zlib"
    comp.mkdir(parents=True)
    (comp / "LICENSE").write_text("zlib text\n")
    (comp / "qt_attribution.json").write_text(
        json.dumps({"Name": "Data Compression Library (zlib)", "LicenseId": "Zlib", "LicenseFile": "LICENSE",
                    "Copyright": ["Copyright (c) A", "Copyright (c) B"], "Version": "1.3.1"})
    )  # fmt: skip
    monkeypatch.setattr(qa, "SHIPPED", [("qtbase/src/3rdparty/zlib", ("QtCore",), ("linux",), None)])
    out = tmp_path / "out"
    recs = qa.collect(src, out)
    assert recs[0]["files"] == ["data-compression-library-zlib/LICENSE"]
    assert recs[0]["copyright"] == ["Copyright (c) A", "Copyright (c) B"]
    assert (out / "licenses" / "data-compression-library-zlib" / "LICENSE").read_text() == "zlib text\n"
    (comp / "LICENSE").unlink()
    (comp / "qt_attribution.json").write_text(
        json.dumps({"Name": "Data Compression Library (zlib)", "LicenseId": "Nope-1.0", "LicenseFile": "GONE"})
    )
    with pytest.raises(SystemExit) as e:
        qa.collect(src, out)
    assert "does not exist" in str(e.value)


def test_slug_is_stable():
    assert (
        qa.slug("Freetype 2 - Bitmap Distribution Format (BDF) support")
        == "freetype-2-bitmap-distribution-format-bdf-support"
    )
    assert re.fullmatch(r"[a-z0-9-]+", qa.slug("X Server helper"))
