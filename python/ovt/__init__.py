# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Open Video Tools for Python (chapter 12 §12.4).

This module carries the version, the exceptions and the process-wide settings; the object model of §12.4.2
(``ovt.open``, ``Container``, ``Stream``, ``Picture``, ...) arrives with WI-4.540 part b on top of ``ovt._core``.

Example::

    import ovt
    print(ovt.__version__, ovt.api_version)

Importing ``ovt`` loads ``libovt_core`` but scans no plugins and does not import NumPy (FR-API-106).
"""

from __future__ import annotations

from collections.abc import Callable

from ovt import _core
from ovt._errors import Cancelled, Corrupt, InvalidArgument, IOError_, OvtError, PluginError, Unsupported

IOError = IOError_

__version__: str = _core.version_string()
api_version: tuple[int, int, int] = tuple(_core.API_VERSION)  # type: ignore[assignment]

_LEVELS = {"trace": 0, "debug": 1, "info": 2, "warn": 3, "error": 4, "fatal": 5, "off": 6}

__all__ = [
    "Cancelled",
    "Corrupt",
    "IOError",
    "InvalidArgument",
    "OvtError",
    "PluginError",
    "Unsupported",
    "__version__",
    "api_version",
    "build_info",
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
