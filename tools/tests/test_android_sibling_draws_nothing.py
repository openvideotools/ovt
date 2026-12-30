# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Guard of WI-A.454 part b2 (Reviewer D, row 2 of patches/wi-A.454/b2/removed-checks.md): the HDR sibling draws
nothing of its own.

Since b2 PictureHost's VideoSurface is the only producer of the sibling's window (#1763 ruling): hdr_surface.cpp only
keeps the books of the window and HdrSurfaceView.kt hands it to PictureHost. Before b2 the sibling had its own WI-0.052
GLES pattern producer and its own NATIVE VideoSurface, and the device test checked on an SDR display that it made no
VideoSurface. That check cannot fail any more, so this guard takes its place: no output code may come back into those
files. A second producer there would put two holders on one window again.

The WI-A.411 upload timing hook keeps a VideoSurface of its own in embedded_upload_timing.cpp, on a context of its own
that never refers to the window; that file is not covered here.
"""

from __future__ import annotations

import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "android" / "app" / "src" / "main"
GUARDED = [
    SRC / "cpp" / "hdr_surface.cpp",
    SRC / "cpp" / "hdr_surface.h",
    SRC / "kotlin" / "org" / "openvideotools" / "studio" / "HdrSurfaceView.kt",
]
# A VideoSurface, an EGL window surface, libovt-render's GL output, CPU drawing into the window, and any libplacebo
# symbol (pl_ followed by an identifier: pl_gpu, pl_swapchain_create, ...).
FORBIDDEN = {
    "VideoSurface": re.compile(r"\bVideoSurface\b"),
    "eglCreateWindowSurface": re.compile(r"\beglCreateWindowSurface\b"),
    "create_android_gl_output": re.compile(r"\bcreate_android_gl_output\b"),
    "ANativeWindow_lock": re.compile(r"\bANativeWindow_lock\b"),
    "pl_ symbol": re.compile(r"\bpl_[a-z0-9_]+\b"),
}


def _code(text: str) -> str:
    """The text without // and /* */ comments and without KDoc, so that prose may name what is gone."""
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def test_guarded_files_exist() -> None:
    missing = [str(p.relative_to(ROOT)) for p in GUARDED if not p.is_file()]
    assert not missing, f"moved or renamed: update this guard ({missing})"


def test_the_sibling_has_no_producer_of_its_own() -> None:
    offenders = []
    for path in GUARDED:
        code = _code(path.read_text(encoding="utf-8"))
        for name, pattern in FORBIDDEN.items():
            match = pattern.search(code)
            if match:
                line = code.count("\n", 0, match.start()) + 1
                offenders.append(f"{path.relative_to(ROOT)}: {name} ({match.group(0)!r}, code line {line})")
    assert not offenders, "the HDR sibling draws nothing of its own since WI-A.454 b2: " + "; ".join(offenders)


def test_the_guard_finds_what_it_looks_for() -> None:
    sample = 'auto v = ovt::render::VideoSurface::create("x"); pl_gpu gpu; // VideoSurface in a comment\n'
    code = _code(sample)
    assert FORBIDDEN["VideoSurface"].search(code)
    assert FORBIDDEN["pl_ symbol"].search(code)
    assert not FORBIDDEN["VideoSurface"].search(_code("// only a VideoSurface comment\n"))
