# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Tests of tools/gen_fuzz_dicts.py (WI-0.569b)."""

from __future__ import annotations

import re
import sys
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))

import gen_fuzz_dicts  # noqa: E402

ENTRY = re.compile(r'^kw\d+="((?:[\x20-\x21\x23-\x5B\x5D-\x7E]|\\x[0-9A-F]{2})*)"$')


def test_escape_keeps_printable_ascii_and_hex_escapes_the_rest() -> None:
    assert gen_fuzz_dicts.escape(b"moov") == "moov"
    assert gen_fuzz_dicts.escape(b"\xa9nam") == "\\xA9nam"
    assert gen_fuzz_dicts.escape(b'a"b\\c\n') == "a\\x22b\\x5Cc\\x0A"


def test_registry_fourccs_reads_octal_escapes(tmp_path: Path) -> None:
    reg = tmp_path / "reg.cpp"
    reg.write_text(
        '    {"moov","file",BoxKind::Container},\n'
        '    {"\\251nam","ilst",BoxKind::Leaf},\n'
        '    {"moov","moof",BoxKind::Container},\n'  # same fourcc twice: one entry
        '    {"toolong","x",BoxKind::Leaf},\n',
        "utf-8",
    )
    assert gen_fuzz_dicts.registry_fourccs(reg) == [b"moov", b"\xa9nam"]


def test_codec_tokens() -> None:
    assert b"\x00\x00\x01" in gen_fuzz_dicts.h264_tokens()
    assert b"\x67" in gen_fuzz_dicts.h264_tokens()  # nal_ref_idc 3, SPS
    assert b"\x40\x01" in gen_fuzz_dicts.h265_tokens()  # VPS_NUT, layer 0, tid 1
    assert b"\x12" in gen_fuzz_dicts.av1_tokens()  # OBU_TEMPORAL_DELIMITER with obu_has_size_field
    assert b"\x0a" in gen_fuzz_dicts.av1_tokens()  # OBU_SEQUENCE_HEADER with obu_has_size_field


def test_every_file_parses_as_a_libfuzzer_dictionary() -> None:
    files = gen_fuzz_dicts.expected()
    assert "ovt_fuzz_container_isobmff.dict" in files
    for name, body in files.items():
        entries = [ln for ln in body.splitlines() if ln and not ln.startswith("#")]
        assert entries, name
        for ln in entries:
            assert ENTRY.match(ln), f"{name}: {ln!r}"
    isobmff = files["ovt_fuzz_container_isobmff.dict"]
    assert "kw" in isobmff and '="moov"' in isobmff and '="\\xA9nam"' in isobmff


def test_every_target_has_a_fuzz_source() -> None:
    fuzz = TOOLS.parent / "core" / "tests" / "fuzz"
    for targets in gen_fuzz_dicts.TARGETS.values():
        for t in targets:
            assert (fuzz / f"fuzz_{t}.cpp").is_file(), t


def test_check_reports_differences_and_strays(tmp_path: Path) -> None:
    out = tmp_path / "dicts"
    assert gen_fuzz_dicts.main(["--out", str(out)]) == 0
    assert gen_fuzz_dicts.main(["--check", "--out", str(out)]) == 0
    first = sorted(out.glob("*.dict"))[0]
    first.write_text(first.read_text("utf-8") + 'kw999="x"\n', "utf-8")
    assert gen_fuzz_dicts.main(["--check", "--out", str(out)]) == 1
    assert gen_fuzz_dicts.main(["--out", str(out)]) == 0
    (out / "ovt_fuzz_nothing.dict").write_text("", "utf-8")
    assert gen_fuzz_dicts.main(["--check", "--out", str(out)]) == 1


def test_committed_dictionaries_match() -> None:
    assert gen_fuzz_dicts.main(["--check"]) == 0
