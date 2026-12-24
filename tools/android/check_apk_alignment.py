#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""16 KB page-size check of Android APKs (WI-0.057).

    tools/android/check_apk_alignment.py [--allow <glob>]... [--require <glob>]... [--forbid <glob>]... <apk>...

For every native library ``lib/<abi>/*.so`` in each APK, checks that

1. every ELF ``PT_LOAD`` segment has ``p_align >= 0x4000`` (16 KB), the check of Android's "Support 16 KB page sizes"
   guide (https://developer.android.com/guide/practices/page-sizes: no ``LOAD`` below ``2**14``); and
2. the zip alignment is what ``zipalign -c -P 16 4`` accepts: an uncompressed (stored) ``.so`` starts on a 16 KB
   boundary of the APK, and every other stored entry on a 4-byte one. Compressed entries (``useLegacyPackaging =
   true``, android/app/build.gradle.kts) are extracted at install and need no alignment.

A library whose file name matches an ``--allow`` glob is reported but does not fail the check; every other library
with a 4 KB segment does. Each ``--require`` glob must match at least one library of every APK, so that a packaging
change cannot make the check pass by dropping the libraries it is meant to watch. A library matching a ``--forbid``
glob is a finding whatever its alignment (#1398: test-only Qt libraries that the app must not ship).

SPEC-ASSUMPTION(#1390): chapter 13 §13.4.6 item 2 (staged in spec pass 91) asks for 16 KB alignment of every
packaged library; CI allows only the Qt 6.8.3 kit libraries until the Qt 6.10 pin.

Exit status: 0 all good, 1 a finding, 2 a usage error or an unreadable APK. The ELF reader is self-contained (no NDK
needed) and reads only the ELF and program headers.
"""

from __future__ import annotations

import argparse
import fnmatch
import struct
import sys
import zipfile
from dataclasses import dataclass, field
from pathlib import PurePosixPath

PAGE_16K = 0x4000
PT_LOAD = 1
_LOCAL_HEADER = struct.Struct("<4sHHHHHIIIHH")  # zip local file header, 30 bytes
_LOCAL_SIG = b"PK\x03\x04"


class ElfError(ValueError):
    """The bytes are not an ELF file this reader understands."""


def load_alignments(data: bytes) -> list[int]:
    """Returns p_align of every PT_LOAD program header of the ELF image ``data``."""
    if len(data) < 16 or data[:4] != b"\x7fELF":
        raise ElfError("not an ELF file")
    ei_class, ei_data = data[4], data[5]
    if ei_data == 1:
        end = "<"
    elif ei_data == 2:
        end = ">"
    else:
        raise ElfError(f"unknown ELF data encoding {ei_data}")
    if ei_class == 2:  # ELFCLASS64
        need = 64
        if len(data) < need:
            raise ElfError("truncated ELF header")
        (phoff,) = struct.unpack_from(end + "Q", data, 0x20)
        phentsize, phnum = struct.unpack_from(end + "HH", data, 0x36)
        ph = struct.Struct(end + "IIQQQQQQ")  # type flags offset vaddr paddr filesz memsz align
        align_index = 7
    elif ei_class == 1:  # ELFCLASS32
        need = 52
        if len(data) < need:
            raise ElfError("truncated ELF header")
        (phoff,) = struct.unpack_from(end + "I", data, 0x1C)
        phentsize, phnum = struct.unpack_from(end + "HH", data, 0x2A)
        ph = struct.Struct(end + "IIIIIIII")  # type offset vaddr paddr filesz memsz flags align
        align_index = 7
    else:
        raise ElfError(f"unknown ELF class {ei_class}")
    if phnum and phentsize < ph.size:
        raise ElfError(f"program header entry size {phentsize} < {ph.size}")
    aligns = []
    for i in range(phnum):
        off = phoff + i * phentsize
        if off + ph.size > len(data):
            raise ElfError("program header table past the end of the file")
        fields = ph.unpack_from(data, off)
        if fields[0] == PT_LOAD:
            aligns.append(fields[align_index])
    if not aligns:
        raise ElfError("no PT_LOAD segment")
    return aligns


def data_offset(apk: zipfile.ZipFile, raw: bytes, info: zipfile.ZipInfo) -> int:
    """Offset in the APK of the first byte of ``info``'s data (after its local header)."""
    off = info.header_offset
    header = raw[off : off + _LOCAL_HEADER.size]
    if len(header) < _LOCAL_HEADER.size or header[:4] != _LOCAL_SIG:
        raise zipfile.BadZipFile(f"{info.filename}: bad local file header at {off}")
    fields = _LOCAL_HEADER.unpack(header)
    name_len, extra_len = fields[9], fields[10]
    return off + _LOCAL_HEADER.size + name_len + extra_len


@dataclass
class Report:
    findings: list[str] = field(default_factory=list)
    allowed: list[str] = field(default_factory=list)
    checked: int = 0


def check_apk(path: str, allow: list[str], require: list[str], forbid: list[str] | None = None) -> Report:
    rep = Report()
    with open(path, "rb") as f:
        raw = f.read()
    with zipfile.ZipFile(path) as apk:
        libs_seen: list[str] = []
        for info in apk.infolist():
            name = info.filename
            parts = PurePosixPath(name).parts
            is_lib = len(parts) == 3 and parts[0] == "lib" and name.endswith(".so")
            if info.compress_type == zipfile.ZIP_STORED and not info.is_dir():
                start = data_offset(apk, raw, info)
                want = PAGE_16K if name.endswith(".so") else 4
                if start % want:
                    rep.findings.append(
                        f"{path}: {name}: stored entry data at offset {start:#x}, not {want}-byte aligned"
                        + (" (zipalign -P 16)" if want == PAGE_16K else " (zipalign 4)")
                    )
            if not is_lib:
                continue
            base = parts[2]
            libs_seen.append(base)
            rep.checked += 1
            try:
                aligns = load_alignments(apk.read(info))
            except ElfError as e:
                rep.findings.append(f"{path}: {name}: {e}")
                continue
            low = sorted({a for a in aligns if a < PAGE_16K})
            if not low:
                continue
            what = f"{path}: {name}: LOAD alignment {', '.join(hex(a) for a in low)} < {PAGE_16K:#x}"
            if any(fnmatch.fnmatchcase(base, g) for g in allow):
                rep.allowed.append(what)
            else:
                rep.findings.append(what)
        if not libs_seen:
            rep.findings.append(f"{path}: no lib/<abi>/*.so in the APK")
        for b in libs_seen:
            for g in forbid or []:
                if fnmatch.fnmatchcase(b, g):
                    rep.findings.append(f"{path}: {b}: packaged, but matches --forbid {g!r}")
        for g in require:
            if not any(fnmatch.fnmatchcase(b, g) for b in libs_seen):
                rep.findings.append(f"{path}: no native library matches --require {g!r}")
    return rep


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("apk", nargs="+", help="APK files to check")
    ap.add_argument(
        "--allow",
        action="append",
        default=[],
        metavar="GLOB",
        help="library file name glob whose 4 KB segments are reported, not failed",
    )
    ap.add_argument(
        "--require",
        action="append",
        default=[],
        metavar="GLOB",
        help="library file name glob that must match at least one library of each APK",
    )
    ap.add_argument(
        "--forbid",
        action="append",
        default=[],
        metavar="GLOB",
        help="library file name glob that must match no library of any APK",
    )
    args = ap.parse_args(argv)

    status = 0
    for apk in args.apk:
        try:
            rep = check_apk(apk, args.allow, args.require, args.forbid)
        except (OSError, zipfile.BadZipFile) as e:
            print(f"error: {apk}: {e}", file=sys.stderr)
            status = 2
            continue
        for line in rep.allowed:
            print(f"allowed: {line}")
        for line in rep.findings:
            print(f"error: {line}")
        print(f"{apk}: {rep.checked} native libraries, {len(rep.findings)} findings, {len(rep.allowed)} allowed")
        if rep.findings and status == 0:
            status = 1
    return status


if __name__ == "__main__":
    sys.exit(main())
