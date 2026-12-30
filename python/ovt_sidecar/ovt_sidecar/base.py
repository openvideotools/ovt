# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""The base class of an OVT sidecar metric (chapter 9 §9.7.5)."""

from __future__ import annotations

from typing import TYPE_CHECKING, Any

if TYPE_CHECKING:
    import numpy as np

    from . import FrameView


class ConfigureError(ValueError):
    """Raised by :meth:`SidecarMetric.configure` to refuse a job. ``code`` goes to the host's diagnostic."""

    def __init__(self, code: str, message: str) -> None:
        super().__init__(message)
        self.code = code


class SidecarMetric:
    """One metric served over the sidecar protocol. :func:`ovt_sidecar.run` calls, in this order:

    1. :meth:`load` (heartbeats go out meanwhile), then :meth:`descriptor` and :meth:`capabilities` for the
       handshake (§9.7.2);
    2. :meth:`configure` with the host's whole ``configure`` message (``options``, ``display_model``, ``geometry``);
    3. :meth:`score` once per frame pair, in the order the host sends them, with :attr:`current` set to the
       ``score`` message (``frame``, ``display_index``);
    4. :meth:`finish` once, for the sequence-level values; then :meth:`close`.

    An exception from :meth:`score` becomes that frame's ``{"error":...}`` reply (NaN on the host, §9.7.4).
    """

    current: dict[str, Any]

    def __init__(self) -> None:
        self.current = {}
        self.config: dict[str, Any] = {}

    def load(self) -> None:
        """Imports and loads the model. May be slow: the host waits up to ``handshake_timeout_s``."""

    def descriptor(self) -> dict[str, Any]:
        """The MetricDescriptor as JSON, with the FlatBuffer's field names (chapter 6 §6.5)."""
        raise NotImplementedError

    def capabilities(self) -> dict[str, Any]:
        """The handshake's capabilities. The default offers POSIX shm, the descriptor's domain, and no map."""
        domain = {"CodeValue": "code_value", "LinearLight": "linear_light", "PU21": "pu21", "ICtCp": "ictcp"}
        return {
            "shm": ["posix"],
            "domains": [domain.get(self.descriptor().get("domain", "LinearLight"), "linear_light")],
            "map": False,
        }

    def configure(self, config: dict[str, Any]) -> None:
        """Accepts or refuses (ConfigureError) the job's options, display model and geometry."""
        self.config = config

    def engine(self) -> str | None:
        """What really scores, for MetricsResult.engine (#1520), asked once after configure; None for the host's
        default "<id> <version>". At most 1 KiB of UTF-8: run() cuts a longer one at a character boundary."""
        return None

    def score(self, ref: FrameView | None, dist: FrameView) -> tuple[list[float], np.ndarray | None]:
        """Scores one frame pair: (values, map), map a (blocks_h, blocks_w) float32 array or None."""
        raise NotImplementedError

    def finish(self) -> list[float] | None:
        """The sequence-level values, or None when the metric has none."""
        return None

    def close(self) -> None:
        """Releases the model before the process exits."""
