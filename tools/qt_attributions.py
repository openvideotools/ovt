#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Collect the third-party code embedded in the Qt libraries that the OVT artefacts ship (WI-0.060, chapter 15 §15.6).

    tools/qt_attributions.py <dir holding qtbase/, qtdeclarative/, ...> [--out third_party/qt-embedded]

Qt's own `qt_attribution.json` files (one per bundled third-party component, in each Qt module's source tree) are the
authority for what a Qt library embeds, under which licence and with which copyright lines. The licence gate cannot see
this code: it reads the CMake link graph, and Qt is one row there. This script reads the attribution files of the
modules OVT ships, keeps the entries named in SHIPPED below (by directory and name, with the Qt libraries that embed
them and the platforms they are built for), and writes

    <out>/attributions.json        one record per component, sorted, for tools/gen_notices.py (--qt-embedded)
    <out>/licenses/<slug>/<file>   the licence and copyright files each component names, copied verbatim from Qt
    <out>/spdx/<id>.txt            Qt's text of each SPDX id that LICENSES/ here does not have

It is run by hand when the Qt pin changes (third_party/VERSIONS.md); the result is committed. The Qt source trees are the
tags `v<version>` of github.com/qt/qtbase, qtdeclarative, qtsvg, qtimageformats, qtshadertools and qtquick3d (qtgraphs
has no attribution file). Headers-only components (OpenGL, Vulkan registry, D3D12, D-Bus headers), Windows-only code
(wintab, IAccessible2, D3D12 allocator), test and tool code (Catch2, Valgrind, Linux perf, Gradle wrapper) and examples
are not distributed and are left out.
"""

from __future__ import annotations

import argparse
import json
import re
import shutil
import sys
from pathlib import Path

REPO_LICENSES = Path(__file__).resolve().parents[1] / "LICENSES"
ALL = ("macos", "linux", "android")
# (attribution directory relative to the source root, Qt libraries that embed it, platforms, name filter or None)
SHIPPED: list[tuple[str, tuple[str, ...], tuple[str, ...], str | None]] = [
    ("qtbase/src/3rdparty/double-conversion", ("QtCore",), ALL, None),
    ("qtbase/src/3rdparty/easing", ("QtCore",), ALL, None),
    ("qtbase/src/3rdparty/blake2", ("QtCore",), ALL, None),
    ("qtbase/src/3rdparty/md4", ("QtCore",), ALL, None),
    ("qtbase/src/3rdparty/md5", ("QtCore",), ALL, None),
    ("qtbase/src/3rdparty/sha1", ("QtCore",), ALL, None),
    ("qtbase/src/3rdparty/sha3", ("QtCore",), ALL, None),
    ("qtbase/src/3rdparty/rfc6234", ("QtCore",), ALL, None),
    ("qtbase/src/3rdparty/siphash", ("QtCore",), ALL, None),
    ("qtbase/src/3rdparty/tinycbor", ("QtCore",), ALL, None),
    ("qtbase/src/3rdparty/forkfd", ("QtCore",), ("linux", "android"), None),
    ("qtbase/src/3rdparty/pcre2", ("QtCore",), ALL, None),
    ("qtbase/src/3rdparty/zlib", ("QtCore",), ("linux", "android"), None),
    ("qtbase/src/corelib/mimetypes/3rdparty", ("QtCore",), ALL, None),
    ("qtbase/src/corelib/text", ("QtCore",), ALL, None),
    ("qtbase/src/3rdparty/libpsl", ("QtNetwork",), ALL, None),
    ("qtbase/src/3rdparty/freetype", ("QtGui",), ("linux", "android"), None),
    ("qtbase/src/gui/painting", ("QtGui",), ALL, None),
    ("qtbase/src/3rdparty/harfbuzz-ng", ("QtGui",), ALL, None),
    ("qtbase/src/3rdparty/libpng", ("QtGui",), ALL, None),
    ("qtbase/src/3rdparty/md4c", ("QtGui",), ALL, None),
    ("qtbase/src/gui/text", ("QtGui",), ALL, None),
    ("qtbase/src/3rdparty/icc", ("QtGui",), ALL, None),
    ("qtbase/src/3rdparty/VulkanMemoryAllocator", ("QtGui",), ALL, None),
    ("qtbase/src/3rdparty/pixman", ("QtGui",), ("macos", "android"), None),  # ARM NEON helpers only
    ("qtbase/src/3rdparty/libjpeg", ("QtGui (qjpeg plugin)",), ALL, None),
    ("qtimageformats/src/3rdparty/libtiff", ("qtiff plugin",), ALL, None),
    ("qtimageformats/src/3rdparty/libwebp", ("qwebp plugin",), ALL, None),
    ("qtbase/src/plugins/platforms/cocoa", ("cocoa platform plugin",), ("macos",), None),
    ("qtbase/src/corelib/kernel", ("QtCore",), ("macos",), None),
    ("qtbase/src/3rdparty/xcb", ("xcb platform plugin",), ("linux",), None),
    ("qtbase/src/3rdparty/android", ("Android native style",), ("android",), None),
    ("qtdeclarative/src/3rdparty/masm", ("QtQml",), ALL, None),
    ("qtdeclarative/src/quickcontrols/material", ("QtQuickControls2Material",), ALL, None),
    ("qtsvg/src/svg", ("QtSvg",), ALL, None),
    ("qtshadertools/src/3rdparty/SPIRV-Cross", ("QtShaderTools",), ALL, None),
    ("qtshadertools/src/3rdparty/glslang", ("QtShaderTools",), ALL, None),
    ("qtquick3d/src/3rdparty/xatlas", ("QtQuick3DUtils",), ALL, None),
    ("qtquick3d/src/3rdparty/meshoptimizer", ("QtQuick3DUtils",), ALL, None),
    ("qtquick3d/src/3rdparty/tinyexr", ("QtQuick3DRuntimeRender",), ALL, None),
    ("qtquick3d/src/3rdparty/embree", ("QtQuick3DRuntimeRender",), ("macos", "linux"), None),
    ("qtquick3d/src/runtimerender", ("QtQuick3DRuntimeRender",), ALL, None),
]


# Files next to an attribution that hold licence terms the attribution does not name (libjpeg-turbo's LICENSE only
# points to README.ijg).
EXTRA_FILES = {"qtbase/src/3rdparty/libjpeg": ("README.ijg",)}


def as_lines(value: object) -> list[str]:
    if value is None:
        return []
    return [str(v).strip() for v in (value if isinstance(value, list) else [value]) if str(v).strip()]


def slug(name: str) -> str:
    return re.sub(r"[^a-z0-9]+", "-", name.lower()).strip("-")


def spdx_ids(expr: str) -> list[str]:
    return [t for t in re.split(r"\s+(?:AND|OR|WITH)\s+|[()]", expr) if t.strip()]


def spdx_texts(root: Path, rel: str, e: dict) -> dict[str, Path]:
    """`<qt repo>/LICENSES/<id>.txt` for each id of the component's SPDX expression that the Qt repository carries."""
    spdx_dir = root / rel.split("/", 1)[0] / "LICENSES"
    ids = spdx_ids(str(e.get("LicenseId") or ""))
    return {i: spdx_dir / f"{i}.txt" for i in ids if (spdx_dir / f"{i}.txt").is_file()}


def copy_texts(root: Path, rel: str, e: dict, dest: Path, key: str) -> list[str]:
    """Copy the files that carry a component's licence terms; return their names under licenses/ (sorted).

    The licence and copyright files the attribution names, and the LICENSE file next to it. The standard SPDX texts of
    the ids (Qt's `<repo>/LICENSES/<id>.txt`) are copied once per id by collect(), into licenses-spdx/.
    """
    d = root / rel
    found: list[Path] = []
    for field in ("LicenseFile", "CopyrightFile"):
        if e.get(field):
            src = (d / str(e[field])).resolve()
            if not src.is_file():
                sys.exit(f"qt_attributions.py: {rel}: {field} {e[field]} of {e['Name']} does not exist")
            found.append(src)
    if not any(p.name == e.get("LicenseFile") for p in found) and (d / "LICENSE").is_file():
        found.append((d / "LICENSE").resolve())
    for extra in EXTRA_FILES.get(rel, ()):
        found.append((d / extra).resolve())
    if not found and not spdx_texts(root, rel, e):
        sys.exit(f"qt_attributions.py: {rel}: no licence text for {e['Name']} ({e.get('LicenseId')})")
    names = []
    for src in found:
        dest.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src, dest / src.name)
        names.append(f"{key}/{src.name}")
    return sorted(dict.fromkeys(names))


def collect(root: Path, out: Path) -> list[dict]:
    records: list[dict] = []
    seen: dict[str, str] = {}
    for rel, libs, platforms, name_filter in SHIPPED:
        d = root / rel
        data = json.loads((d / "qt_attribution.json").read_text(encoding="utf-8"), strict=False)
        for e in data if isinstance(data, list) else [data]:
            if not isinstance(e, dict) or (name_filter and name_filter not in str(e.get("Name"))):
                continue
            parts = e.get("QtParts") or []
            if "tools" in parts and "libs" not in parts:
                continue
            name = str(e["Name"])
            rec = {
                "name": name,
                "version": str(e.get("Version") or ""),
                "spdx": str(e.get("LicenseId") or ""),
                "license": str(e.get("License") or ""),
                "copyright": as_lines(e.get("Copyright")),
                "homepage": str(e.get("Homepage") or ""),
                "qt_libraries": list(libs),
                "platforms": list(platforms),
                "source": rel,
                "files": [],
            }
            rec["files"] = copy_texts(root, rel, e, out / "licenses" / slug(name), slug(name))
            if name in seen:
                sys.exit(f"qt_attributions.py: {name} appears twice ({seen[name]} and {rel})")
            seen[name] = rel
            records.append(rec)
            for i, src in spdx_texts(root, rel, e).items():
                if not (REPO_LICENSES / f"{i}.txt").is_file():  # ours are rendered from LICENSES/ by gen_notices.py
                    (out / "spdx").mkdir(parents=True, exist_ok=True)
                    shutil.copyfile(src, out / "spdx" / f"{i}.txt")
    records.sort(key=lambda r: (r["name"].lower(), r["source"]))
    return records


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(prog="qt_attributions.py", description=__doc__.split("\n\n")[0])
    ap.add_argument("root", type=Path, help="directory holding the Qt module source trees")
    ap.add_argument("--out", type=Path, default=Path("third_party/qt-embedded"))
    args = ap.parse_args(argv)
    for sub in ("licenses", "spdx"):
        shutil.rmtree(args.out / sub, ignore_errors=True)
    args.out.mkdir(parents=True, exist_ok=True)
    records = collect(args.root, args.out)
    (args.out / "attributions.json").write_text(
        json.dumps(records, indent=2, ensure_ascii=False) + "\n", encoding="utf-8"
    )
    print(f"qt_attributions.py: {len(records)} components written to {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
