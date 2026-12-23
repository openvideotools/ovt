# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Open Video Tools for Python (chapter 12 §12.4).

Example::

    import ovt
    with ovt.open("clip.mp4") as c:
        s = c.video
        print(s.codec, len(s.frames), s.frames[0].type)
        luma = s.picture(0).y          # read-only NumPy view, no copy

Importing ``ovt`` loads ``libovt_core`` but scans no plugins and does not import NumPy (FR-API-106).
"""

from __future__ import annotations

from collections.abc import Callable, Iterable
from typing import TYPE_CHECKING, Any

from ovt import _core
from ovt._container import Container, open
from ovt._errors import Cancelled, Corrupt, InvalidArgument, IOError_, OvtError, PluginError, Unsupported
from ovt._picture import Decoder, Picture
from ovt._stream import ColorDescription, FrameTable, Progress, Stream, StreamIndex, SyntaxNode, Unit

if TYPE_CHECKING:
    import os

    from ovt._analysis import BlockTable, CellGrid, FrameAnalysis, MotionVectorTable, SymbolTable

IOError = IOError_

__version__: str = _core.version_string()
api_version: tuple[int, int, int] = tuple(_core.API_VERSION)  # type: ignore[assignment]

_LEVELS = {"trace": 0, "debug": 1, "info": 2, "warn": 3, "error": 4, "fatal": 5, "off": 6}

__all__ = [
    "BlockTable",
    "Cancelled",
    "CellGrid",
    "ColorDescription",
    "Container",
    "Corrupt",
    "Decoder",
    "FrameAnalysis",
    "FrameTable",
    "IOError",
    "InvalidArgument",
    "MotionVectorTable",
    "OvtError",
    "Picture",
    "PluginError",
    "Progress",
    "Stream",
    "StreamIndex",
    "SymbolTable",
    "SyntaxNode",
    "Unit",
    "Unsupported",
    "__version__",
    "api_version",
    "build_info",
    "export_yuview_csv",
    "open",
    "set_log_level",
    "set_logger",
    "set_threads",
]


def set_threads(n: int) -> None:
    """Sets the worker pool size (0 = hardware concurrency, capped at 16). Call before opening files."""
    _core.set_thread_count(n)


def set_log_level(level: str) -> None:
    """Sets the library log threshold: ``"trace"``, ``"debug"``, ``"info"``, ``"warn"`` (default), ``"error"``,
    ``"fatal"`` or ``"off"``."""
    try:
        _core.set_log_level(_LEVELS[level])
    except KeyError:
        raise ValueError(f"unknown log level {level!r}; one of {', '.join(_LEVELS)}") from None


def set_logger(fn: Callable[[int, str, str], None] | None) -> None:
    """Routes library log lines to ``fn(level, module, message)`` (any thread; exceptions are reported as
    unraisable, never propagated). ``None`` silences the library again (the default, FR-API-006)."""
    _core.set_logger(fn)


def build_info() -> dict[str, object]:
    """Build information of the loaded ``libovt_core`` (commit, profile, platform, features)."""
    import json

    info: dict[str, object] = json.loads(_core.build_info_json())
    return info


_ANALYSIS_NAMES = ("BlockTable", "CellGrid", "FrameAnalysis", "MotionVectorTable", "SymbolTable")


def __getattr__(name: str) -> Any:
    # The analysis types live in a module that imports NumPy; importing ovt must not (FR-API-106).
    if name in _ANALYSIS_NAMES:
        from ovt import _analysis

        return getattr(_analysis, name)
    raise AttributeError(f"module 'ovt' has no attribute {name!r}")


def export_yuview_csv(
    path: str | os.PathLike[str],
    frames: Iterable[FrameAnalysis],
    *,
    types: Iterable[str | int] | None = None,
    poc: str = "display_index",
    basename: str = "",
    fps: float = 0.0,
) -> None:
    """Writes one YUView statistics CSV for analyses of one stream given in display order, with a header covering all
    of them (chapter 06 §6.8.2). See :func:`ovt._analysis.export_yuview_csv`.

    Example::

        ovt.export_yuview_csv("stats.csv", s.analyze_range(0, 29))
    """
    from ovt import _analysis

    _analysis.export_yuview_csv(path, frames, types=types, poc=poc, basename=basename, fps=fps)
