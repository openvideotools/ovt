# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exceptions of the ``ovt`` package (chapter 12 §12.4.2, FR-API-103).

Every C API status other than ``OVT_OK`` raises the :class:`OvtError` subclass named in ``_BY_STATUS``, with the
calling thread's last error (``ovt_last_error_json()``) attached as :attr:`OvtError.diagnostic`.
"""

from __future__ import annotations

import builtins
import json
from typing import Any

__all__ = [
    "Cancelled",
    "Corrupt",
    "IOError_",
    "InvalidArgument",
    "OvtError",
    "PluginError",
    "Unsupported",
]


class OvtError(Exception):
    """Base class of every error raised for a failed C API call.

    Example::

        try:
            ovt.open("missing.mp4")
        except ovt.OvtError as e:
            print(e.status, e.diagnostic)
    """

    #: The ``ovt_status`` enumerator name, for example ``"OVT_E_CORRUPT"``.
    status: str
    #: The Diagnostic of the failed call as a dict (``code``, ``message``, ``spec_ref``, ...), or ``None``.
    diagnostic: dict[str, Any] | None

    def __init__(self, message: str, status: str = "OVT_E_INTERNAL", diagnostic: dict[str, Any] | None = None):
        super().__init__(message)
        self.status = status
        self.diagnostic = diagnostic


class InvalidArgument(OvtError, ValueError):
    """``OVT_E_INVALID_ARG``: a bad argument, or a call made in the wrong state."""


class IOError_(OvtError, builtins.OSError):
    """``OVT_E_IO``: the operating system refused an open or a read."""


class Unsupported(OvtError):
    """``OVT_E_UNSUPPORTED``: a format, codec or feature this build cannot handle."""


class Corrupt(OvtError):
    """``OVT_E_CORRUPT``: the input bytes are damaged beyond what the call can report as diagnostics."""


class Cancelled(OvtError):
    """``OVT_E_CANCELLED``: the call was cancelled (for example by an exception in a progress callback)."""


class PluginError(OvtError):
    """``OVT_E_PLUGIN``: a plugin failed to load or reported an error."""


# OVT_E_NOMEM and OVT_E_INTERNAL have no subclass of their own in §12.4.2: they raise OvtError itself.
_BY_STATUS: dict[str, type[OvtError]] = {
    "OVT_E_INVALID_ARG": InvalidArgument,
    "OVT_E_IO": IOError_,
    "OVT_E_UNSUPPORTED": Unsupported,
    "OVT_E_CORRUPT": Corrupt,
    "OVT_E_CANCELLED": Cancelled,
    "OVT_E_PLUGIN": PluginError,
}


def _from_status(status: str, message: str, diagnostic_json: str) -> OvtError:
    """Builds the exception for a failed call (called by ``ovt._core``; the JSON is parsed, never evaluated)."""
    try:
        diag = json.loads(diagnostic_json) if diagnostic_json else None
    except ValueError:
        diag = None
    if diag is not None and not isinstance(diag, dict):
        diag = None
    if diag and diag.get("message"):
        message = f"{message}: {diag.get('code', '')} {diag['message']}".rstrip()
    return _BY_STATUS.get(status, OvtError)(message, status, diag)
