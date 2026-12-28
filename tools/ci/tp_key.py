#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Hash of everything the third_party install prefix is built from, for setup-ovt's `tp-` cache key.

    tp_key.py [--root DIR] [--explain]

Prints one SHA-256 (hex) on stdout. A Qt-only or prose-only edit of third_party/VERSIONS.md must not make every
preset's prefix cold, and a change to anything the prefix is built from must. The hash covers:

  * every line of third_party/VERSIONS.md that starts with `|`, except a row whose Build column is one of
    NOT_BUILT (an exact string: Qt, Gradle, pybind11, vendored sources, models, corpora). A row that does not
    split into the 8 columns, a header, a new row and a row with any other Build text are all hashed. Prose
    outside the table is not: tools/versions_to_cmake.py reads only the table rows.
  * every file under INPUTS (the third_party scripts, their patches and helper trees, the CMake that drives them,
    the scripts OvtThirdPartyCommon runs, the option defaults, the vcpkg manifest, overlays and triplets that the
    Meson builds link through, CMakePresets.json and this script). Each pattern must match at least one file, so a rename cannot drop an
    input from the key without failing.
  * the first `--version` line of `cc`, `c++`, $CC, $CXX and every compiler CMakePresets.json names, or `absent`.

The cache keeps the runner OS, the runner (or `hosted`) and the preset name in the key around this hash. An empty
row set or an unreadable input is an error (exit 2), never a constant hash. Run with `python -I`; the standard
library only.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

# Build column values of rows that never feed the prefix. Exact strings: an edited Build cell is hashed again.
NOT_BUILT = frozenset(
    {
        "tools/install_qt.py",
        "android/gradle/wrapper",
        "android/build.gradle.kts",
        "python/pyproject.toml `build-system.requires`, tools/requirements-test.txt",
        "third_party/lodepng (vendored)",
        "app/third_party (vendored)",
        "tools/uvq_export/export_uvq.py",
        "tools/fetch_corpora.py",
    }
)
BUILD_COLUMN = 6  # Name | Version | Licence | URL | Patches | SHA-256 | Build | Notes
COLUMNS = 8

INPUTS = (
    "third_party/*.cmake",
    "third_party/ffmpeg/**",
    "third_party/hm/**",
    "third_party/libaom/**",
    "third_party/meson/**",
    "third_party/licenses/**",
    "third_party/patches/**",
    "plugins/*/patches/**",
    "cmake/OvtThirdParty*.cmake",
    "cmake/OvtMeson.cmake",
    "cmake/OvtLibvmafIntrospect.cmake",
    "cmake/toolchains/**",
    "CMakePresets.json",
    # Run by OvtThirdPartyCommon: they write the built sources' pins and apply the patches.
    "tools/apply_patches.py",
    "tools/versions_to_cmake.py",
    # Its option defaults choose what gets built (HM, AOM inspect, FFmpeg flavour, sanitizer set).
    "cmake/OvtOptions.cmake",
    # The Meson builds link through vcpkg's pkg-config tree (OvtMeson.cmake), so the vcpkg ports are inputs too.
    "vcpkg.json",
    "third_party/vcpkg-overlays/**",
    "third_party/vcpkg-triplets/**",
    "tools/ci/tp_key.py",
)


class TpKeyError(Exception):
    pass


def cells(line: str) -> list[str]:
    body = line.strip()[1:].removesuffix("|")
    return [c.strip() for c in body.split("|")]


def hashed_rows(text: str) -> list[str]:
    rows = []
    for line in text.splitlines():
        if not line.strip().startswith("|"):
            continue
        c = cells(line)
        if len(c) == COLUMNS and c[BUILD_COLUMN] in NOT_BUILT:
            continue
        rows.append(line.rstrip())
    return rows


def input_files(root: Path) -> list[Path]:
    files: set[Path] = set()
    for pattern in INPUTS:
        # Before Python 3.13 a pattern ending in "**" matches directories only, so ask for the files below them
        # (the Mini's runners use 3.12).
        glob = pattern + "/*" if pattern.endswith("**") else pattern
        found = [p for p in root.glob(glob) if p.is_file() and "__pycache__" not in p.parts]
        if not found:
            raise TpKeyError(f"{pattern} matches no file under {root}; update INPUTS")
        files.update(found)
    return sorted(files, key=lambda p: p.relative_to(root).as_posix())


def compilers(root: Path) -> list[str]:
    names = {"cc", "c++"} | {os.environ[v] for v in ("CC", "CXX") if os.environ.get(v)}
    presets = json.loads((root / "CMakePresets.json").read_text())

    def walk(node: object) -> None:
        if isinstance(node, dict):
            for k, v in node.items():
                if k in ("CMAKE_C_COMPILER", "CMAKE_CXX_COMPILER") and isinstance(v, str) and "$" not in v:
                    names.add(v)
                else:
                    walk(v)
        elif isinstance(node, list):
            for v in node:
                walk(v)

    walk(presets)
    out = []
    for name in sorted(names):
        path = shutil.which(name)
        line = "absent"
        if path:
            try:
                r = subprocess.run([path, "--version"], capture_output=True, text=True, timeout=30, check=False)
                line = (r.stdout or r.stderr).splitlines()[0].strip() if (r.stdout or r.stderr) else "no output"
            except (OSError, subprocess.TimeoutExpired) as e:
                line = f"error {type(e).__name__}"
        out.append(f"{name}: {line}")
    return out


def compute(root: Path) -> tuple[str, list[str]]:
    versions = root / "third_party" / "VERSIONS.md"
    rows = hashed_rows(versions.read_text(encoding="utf-8"))
    if not rows:
        raise TpKeyError(f"no table rows in {versions}")
    h = hashlib.sha256()
    explain = []
    h.update(b"rows\0")
    for row in rows:
        h.update(row.encode() + b"\n")
    explain.append(f"{len(rows)} VERSIONS.md lines")
    files = input_files(root)
    for p in files:
        rel = p.relative_to(root).as_posix()
        h.update(b"file\0" + rel.encode() + b"\0" + hashlib.sha256(p.read_bytes()).hexdigest().encode() + b"\n")
    explain.append(f"{len(files)} files")
    for line in compilers(root):
        h.update(b"cc\0" + line.encode() + b"\n")
        explain.append(line)
    return h.hexdigest(), explain


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--root", type=Path, default=Path.cwd())
    ap.add_argument("--explain", action="store_true", help="also print what was hashed, on stderr")
    args = ap.parse_args(argv)
    try:
        digest, explain = compute(args.root.resolve())
    except (TpKeyError, OSError, ValueError) as e:
        print(f"tp_key: {e}", file=sys.stderr)
        return 2
    if args.explain:
        for line in explain:
            print(f"tp_key: {line}", file=sys.stderr)
    print(digest)
    return 0


if __name__ == "__main__":
    sys.exit(main())
