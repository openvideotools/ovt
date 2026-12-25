# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""tools/android/check_apk_alignment.py (#1390): 16 KB LOAD alignment and zip alignment of APK native libraries."""

from __future__ import annotations

import struct
import sys
import zipfile
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "android"))
import check_apk_alignment as cap

ALLOW_QT = ["--allow", "libQt6*", "--allow", "libplugins_*", "--allow", "libqml_Qt*"]


def elf64(aligns: list[int], *, big_endian: bool = False, extra_phdrs: int = 0) -> bytes:
    """A minimal ELF64 image: header + one PT_LOAD per alignment (+ PT_NOTE headers with align 4)."""
    end = ">" if big_endian else "<"
    phnum = len(aligns) + extra_phdrs
    ident = b"\x7fELF" + bytes([2, 2 if big_endian else 1, 1]) + bytes(9)
    header = ident + struct.pack(end + "HHIQQQIHHHHHH", 3, 183, 1, 0, 64, 0, 0, 64, 56, phnum, 64, 0, 0)
    phdrs = b"".join(struct.pack(end + "IIQQQQQQ", 1, 5, 0, 0, 0, 0x100, 0x100, a) for a in aligns)
    phdrs += b"".join(struct.pack(end + "IIQQQQQQ", 4, 4, 0, 0, 0, 0, 0, 4) for _ in range(extra_phdrs))
    return header + phdrs


def elf32(aligns: list[int]) -> bytes:
    ident = b"\x7fELF" + bytes([1, 1, 1]) + bytes(9)
    header = ident + struct.pack("<HHIIIIIHHHHHH", 3, 40, 1, 0, 52, 0, 0, 52, 32, len(aligns), 40, 0, 0)
    return header + b"".join(struct.pack("<IIIIIIII", 1, 0, 0, 0, 0x100, 0x100, 5, a) for a in aligns)


def write_apk(path: Path, entries: list[tuple[str, bytes, bool]], *, align: bool = True) -> Path:
    """Writes ``entries`` (name, data, stored). With ``align``, stored entries get zipalign -P 16 / 4 padding."""
    with zipfile.ZipFile(path, "w") as z:
        for name, data, stored in entries:
            info = zipfile.ZipInfo(name, date_time=(2026, 1, 1, 0, 0, 0))
            info.compress_type = zipfile.ZIP_STORED if stored else zipfile.ZIP_DEFLATED
            if stored and align:
                want = 0x4000 if name.endswith(".so") else 4
                assert z.fp is not None
                start = z.fp.tell() + 30 + len(name.encode())
                pad = (-start) % want
                if pad and pad < 4:  # an extra field needs 4 bytes of header
                    pad += want
                if pad:
                    info.extra = struct.pack("<HH", 0xD935, pad - 4) + bytes(pad - 4)
            z.writestr(info, data)
    return path


def run(capsys: pytest.CaptureFixture[str], *args: str) -> tuple[int, str]:
    rc = cap.main(list(args))
    return rc, capsys.readouterr().out


def test_elf_reader_64_32_and_big_endian() -> None:
    assert cap.load_alignments(elf64([0x4000, 0x4000], extra_phdrs=2)) == [
        0x4000,
        0x4000,
    ]
    assert cap.load_alignments(elf64([0x1000], big_endian=True)) == [0x1000]
    assert cap.load_alignments(elf32([0x10000])) == [0x10000]
    with pytest.raises(cap.ElfError):
        cap.load_alignments(b"not an elf")
    with pytest.raises(cap.ElfError):
        cap.load_alignments(elf64([0x4000])[:-8])  # program header table cut short
    with pytest.raises(cap.ElfError):
        cap.load_alignments(elf64([], extra_phdrs=1))  # no PT_LOAD


def test_all_16k_compressed_passes(tmp_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    apk = write_apk(
        tmp_path / "a.apk",
        [
            ("AndroidManifest.xml", b"x" * 7, False),
            ("resources.arsc", b"r" * 13, True),
            ("lib/arm64-v8a/libavcodec_ovt.so", elf64([0x4000, 0x4000]), False),
            ("lib/arm64-v8a/libovt_core.so", elf64([0x10000]), False),
        ],
    )
    rc, out = run(capsys, str(apk), "--require", "libavcodec*.so", *ALLOW_QT)
    assert rc == 0, out
    assert "2 native libraries, 0 findings" in out


def test_4k_ffmpeg_fails_even_with_qt_allowed(tmp_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    apk = write_apk(
        tmp_path / "a.apk",
        [
            ("lib/arm64-v8a/libavcodec_ovt.so", elf64([0x4000, 0x1000]), False),
            ("lib/arm64-v8a/libQt6Core_arm64-v8a.so", elf64([0x1000]), False),
        ],
    )
    rc, out = run(capsys, str(apk), *ALLOW_QT)
    assert rc == 1
    assert "error:" in out and "libavcodec_ovt.so: LOAD alignment 0x1000 < 0x4000" in out
    assert "allowed:" in out and "libQt6Core_arm64-v8a.so" in out


def test_allow_list_covers_only_qt_kit_names(tmp_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    allowed = [
        "libQt6Quick_x86_64.so",
        "libplugins_platforms_qtforandroid_x86_64.so",
        "libqml_QtQuick_Controls_qtquickcontrols2plugin_x86_64.so",
    ]
    # Not Qt kit names: an older Qt, and an OVT QML plugin (libqml_ but not libqml_Qt).
    refused = ["libQt5Old.so", "libqml_OvtStudio_ovtstudioplugin_x86_64.so"]
    entries = [(f"lib/x86_64/{n}", elf64([0x1000]), False) for n in allowed + refused]
    rc, out = run(capsys, str(write_apk(tmp_path / "a.apk", entries)), *ALLOW_QT)
    assert rc == 1
    assert out.count("allowed:") == len(allowed)
    for name in refused:
        assert f"error: {tmp_path / 'a.apk'}: lib/x86_64/{name}: LOAD alignment" in out
    assert "3 allowed" in out


def test_without_allow_list_qt_fails(tmp_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    apk = write_apk(
        tmp_path / "a.apk",
        [("lib/x86_64/libQt6Core_x86_64.so", elf64([0x1000]), False)],
    )
    rc, _ = run(capsys, str(apk))
    assert rc == 1


def test_stored_so_must_be_16k_zip_aligned(tmp_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    entries = [
        ("classes.dex", b"d" * 5, False),
        ("lib/arm64-v8a/libovt_jni.so", elf64([0x4000]), True),
    ]
    good = write_apk(tmp_path / "good.apk", entries)
    rc, out = run(capsys, str(good))
    assert rc == 0, out
    bad = write_apk(tmp_path / "bad.apk", entries, align=False)
    rc, out = run(capsys, str(bad))
    assert rc == 1
    assert "libovt_jni.so: stored entry data at offset" in out and "zipalign -P 16" in out


def test_stored_other_entry_must_be_4_byte_aligned(tmp_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    # The first entry's data starts at 30 + len("res.arsc") = 38, not a multiple of 4.
    entries = [
        ("res.arsc", b"r" * 8, True),
        ("lib/x86_64/libx.so", elf64([0x4000]), False),
    ]
    bad = write_apk(tmp_path / "bad.apk", entries, align=False)
    rc, out = run(capsys, str(bad))
    assert rc == 1 and "res.arsc: stored entry data at offset 0x26" in out and "zipalign 4" in out
    rc, out = run(capsys, str(write_apk(tmp_path / "good.apk", entries)))
    assert rc == 0, out


def test_require_and_empty_apk(tmp_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    apk = write_apk(tmp_path / "a.apk", [("lib/x86_64/libovt_core.so", elf64([0x4000]), False)])
    rc, out = run(capsys, str(apk), "--require", "libavcodec*.so")
    assert rc == 1 and "no native library matches --require 'libavcodec*.so'" in out
    empty = write_apk(tmp_path / "e.apk", [("AndroidManifest.xml", b"x", False)])
    rc, out = run(capsys, str(empty))
    assert rc == 1 and "no lib/<abi>/*.so" in out


def test_not_elf_library_and_unreadable_apk(tmp_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    apk = write_apk(tmp_path / "a.apk", [("lib/x86_64/libbroken.so", b"garbage", False)])
    rc, out = run(capsys, str(apk))
    assert rc == 1 and "libbroken.so: not an ELF file" in out
    junk = tmp_path / "junk.apk"
    junk.write_bytes(b"not a zip")
    rc, _ = run(capsys, str(junk))
    assert rc == 2


def test_forbid_fails_on_a_packaged_test_library(tmp_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    forbid = ["--forbid", "libQt6Test_*", "--forbid", "libQt6QuickTest_*", "--forbid", "libqml_QtTest_*"]
    entries = [
        ("lib/x86_64/libQt6Core_x86_64.so", elf64([0x4000]), False),
        ("lib/x86_64/libQt6QuickTest_x86_64.so", elf64([0x4000]), False),  # 16 KB, still a finding
        ("lib/x86_64/libqml_QtTest_quicktestplugin_x86_64.so", elf64([0x1000]), False),
    ]
    apk = write_apk(tmp_path / "a.apk", entries)
    rc, out = run(capsys, str(apk), *ALLOW_QT, *forbid)
    assert rc == 1
    assert "libQt6QuickTest_x86_64.so: packaged, but matches --forbid 'libQt6QuickTest_*'" in out
    assert "libqml_QtTest_quicktestplugin_x86_64.so: packaged, but matches --forbid 'libqml_QtTest_*'" in out
    assert "libQt6Core_x86_64.so: packaged" not in out
    clean = write_apk(tmp_path / "clean.apk", entries[:1])
    rc, out = run(capsys, str(clean), *ALLOW_QT, *forbid)
    assert rc == 0, out
