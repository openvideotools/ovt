# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Protocol helpers for OVT sidecar metrics (chapter 9 §9.7, WI-4.305).

A sidecar is a child process that OVT starts from a ``*.ovt-sidecar.json`` manifest. It speaks JSON Lines on
stdin and stdout and reads its frames from POSIX shared memory that the host owns. A metric subclasses
:class:`ovt_sidecar.base.SidecarMetric` and calls :func:`run`::

    from ovt_sidecar import run
    from ovt_sidecar.base import SidecarMetric

    class Mse(SidecarMetric):
        def descriptor(self):
            return {"id": "my_mse", "kind": "FullReference", "domain": "LinearLight", "outputs": ["mse"]}
        def score(self, ref, dist):
            return [float(((ref.rgb() - dist.rgb()) ** 2).mean())], None

    raise SystemExit(run(Mse()))

:func:`run` keeps the protocol channel to itself. Before it reads the first command it moves file descriptor 1
to stderr, so a ``print()`` in the metric or in a library it uses goes to the OVT log instead of breaking the
JSON Lines stream (§9.7.1: any stdout line that is not JSON fails the metric with ``VQ-SIDE-0003``).

The host's objects are opened read-only (frames) or read-write (the map) and never unlinked here: the host
unlinks them itself (§9.7.4). ``multiprocessing.shared_memory`` is not used because its resource tracker
unlinks segments it did not create.
"""

from __future__ import annotations

import io
import json
import math
import os
import struct
import sys
import threading
from collections.abc import Iterator, Sequence
from dataclasses import dataclass, field
from typing import IO, TYPE_CHECKING, Any

import numpy as np

from . import _shm

if TYPE_CHECKING:
    from .base import SidecarMetric

__all__ = [
    "BLOCK_SIZE",
    "PROTOCOL",
    "FrameView",
    "ProtocolError",
    "map_blocks",
    "open_shm_frame",
    "read_lines",
    "run",
    "write",
    "write_map",
]

PROTOCOL = 1  # the "ovt_sidecar" value of the handshake (§9.7.2) and of $OVT_SIDECAR_PROTOCOL
MAX_ENGINE_BYTES = 1024  # the configure reply's "engine" (#1520), as the host checks it
BLOCK_SIZE = 16  # §9.7.3: the map object holds ceil(W/16) x ceil(H/16) float32 blocks
MAX_LINE_BYTES = 1 << 20  # §9.7.1: at most 1 MiB per line, the newline excluded

# ovt_ShmFrameHeader (§9.7.3), 64 bytes little-endian: magic, width, height, planes, sample_format, bit_depth, domain,
# plane_offset[3], plane_stride[3], frame_number, then chroma_format and three reserved bytes.
# SPEC-ASSUMPTION(#1351): byte 60 (reserved[0] in §9.7.3) is chroma_format (ruled; what the WI-4.304 host writes).
_HEADER = struct.Struct("<8s13IB3s")
_MAGIC = b"OVTSHM01"
DOMAINS = ("code_value", "linear_light", "pu21", "ictcp", "model_rgb")  # header `domain` codes, as the host sends them


class ProtocolError(RuntimeError):
    """The host sent something this side cannot use (bad JSON, a bad object, an unknown command)."""


@dataclass
class FrameView:
    """One frame copied out of a host shared-memory object.

    ``planes[i]`` is a (height_i, width_i) array: float32 for ``sample_format == 1``, else uint8 or uint16 by
    ``bit_depth``. Linear-light frames are three planes R, G, B in absolute cd/m² in the primaries of
    ``geometry.color.primaries`` (chapter 9 §9.2.5).
    """

    width: int
    height: int
    sample_format: int
    bit_depth: int
    domain: str
    chroma_format: int
    frame_number: int
    planes: list[np.ndarray] = field(default_factory=list)

    def rgb(self) -> np.ndarray:
        """The three planes as one (3, height, width) float32 array (the CHW layout most models take)."""
        if len(self.planes) != 3 or any(p.shape != (self.height, self.width) for p in self.planes):
            raise ProtocolError("rgb() needs three full-size planes")
        return np.stack([p.astype(np.float32, copy=False) for p in self.planes])


def _plane_size(header: tuple[Any, ...], index: int) -> tuple[int, int]:
    width, height, domain, chroma = header[1], header[2], header[6], header[14]
    if index == 0 or domain != 0:  # only code_value frames carry subsampled chroma
        return height, width
    sx = 1 if chroma in (1, 2) else 0
    sy = 1 if chroma == 1 else 0
    return (height + sy) >> sy, (width + sx) >> sx


def _open(url: str, writable: bool) -> _shm.SharedMap:
    if not url.startswith("shm://"):
        raise ProtocolError(f"not a shared-memory URL: {url!r}")
    try:
        return _shm.map_shm(url[len("shm://") :], writable)
    except ValueError as e:
        raise ProtocolError(str(e)) from None


def open_shm_frame(url: str) -> FrameView:
    """Reads the frame in ``url`` (``shm:///ovt-<pid>-<job>-<role>-<slot>``) into a :class:`FrameView`.

    The planes are copied, so the view stays valid after the reply that frees the host's slot (§9.7.3).
    """
    m = _open(url, writable=False)
    try:
        if len(m) < _HEADER.size:
            raise ProtocolError(f"{url}: object smaller than its header")
        h = _HEADER.unpack_from(m, 0)
        if h[0] != _MAGIC:
            raise ProtocolError(f"{url}: bad magic {h[0]!r}")
        planes_n, sample_format, bit_depth, domain = h[3], h[4], h[5], h[6]
        if not 1 <= planes_n <= 3 or domain >= len(DOMAINS):
            raise ProtocolError(f"{url}: bad header (planes {planes_n}, domain {domain})")
        if sample_format == 1:
            dtype: Any = np.dtype("<f4")
        else:
            dtype = np.dtype(np.uint8) if bit_depth <= 8 else np.dtype("<u2")
        view = FrameView(h[1], h[2], sample_format, bit_depth, DOMAINS[domain], h[14], h[13])
        for i in range(planes_n):
            rows, cols = _plane_size(h, i)
            offset, stride = h[7 + i], h[10 + i]
            if stride < cols * dtype.itemsize or offset + (rows - 1) * stride + cols * dtype.itemsize > len(m):
                raise ProtocolError(f"{url}: plane {i} lies outside the object")
            raw = np.ndarray((rows, cols), dtype=dtype, buffer=m, offset=offset, strides=(stride, dtype.itemsize))
            view.planes.append(raw.copy())
            del raw  # the mapping cannot close while an array still exports it
        return view
    finally:
        m.close()


def map_blocks(width: int, height: int) -> tuple[int, int]:
    """(blocks_w, blocks_h) of the map object for a ``width`` x ``height`` frame (§9.7.3, B = 16)."""
    return (width + BLOCK_SIZE - 1) // BLOCK_SIZE, (height + BLOCK_SIZE - 1) // BLOCK_SIZE


def write_map(url: str, values: np.ndarray) -> None:
    """Writes a (blocks_h, blocks_w) float32 map, row-major from the top-left block, into the host's map object."""
    data = np.ascontiguousarray(values, dtype="<f4").tobytes()
    m = _open(url, writable=True)
    try:
        if len(data) > len(m):
            raise ProtocolError(f"{url}: a map of {len(data)} bytes does not fit in {len(m)}")
        m[: len(data)] = data
    finally:
        m.close()


_write_lock = threading.Lock()


def _clean(value: Any) -> Any:
    # JSON has no NaN or infinity; a missing value is null, which the host reads back as NaN.
    if isinstance(value, float) and not math.isfinite(value):
        return None
    if isinstance(value, (list, tuple)):
        return [_clean(v) for v in value]
    if isinstance(value, dict):
        return {k: _clean(v) for k, v in value.items()}
    return value


def write(message: dict[str, Any], stream: IO[str] | None = None) -> None:
    """Sends one message as one JSON line and flushes it."""
    line = json.dumps(_clean(message), allow_nan=False, separators=(",", ":"))
    if len(line.encode()) > MAX_LINE_BYTES:
        raise ProtocolError("message longer than 1 MiB")
    out = stream if stream is not None else sys.stdout
    with _write_lock:
        out.write(line + "\n")
        out.flush()


def read_lines(stream: IO[str] | None = None) -> Iterator[dict[str, Any]]:
    """Yields the host's messages until end of input. A line that is not a JSON object raises ProtocolError."""
    src = stream if stream is not None else sys.stdin
    while True:
        line = src.readline(MAX_LINE_BYTES + 2)
        if not line:
            return
        if not line.endswith("\n") and len(line) > MAX_LINE_BYTES:
            raise ProtocolError("host line longer than 1 MiB")
        try:
            msg = json.loads(line)
        except ValueError as e:
            raise ProtocolError(f"host line is not JSON: {e}") from None
        if not isinstance(msg, dict):
            raise ProtocolError("host line is not a JSON object")
        yield msg


def _protocol_streams() -> tuple[IO[str], IO[str]]:
    # Keep the real stdout for the protocol and point fd 1 at stderr, so stray output from libraries is logged.
    proto_fd = os.dup(1)
    os.dup2(2, 1)
    sys.stdout = io.TextIOWrapper(os.fdopen(1, "wb", buffering=0), encoding="utf-8", write_through=True)
    out = io.TextIOWrapper(os.fdopen(proto_fd, "wb", buffering=0), encoding="utf-8", write_through=True)
    return sys.stdin, out


class _Heartbeat:
    """Sends {"status":"loading"} every 5 s while the model loads (§9.7.2 allows one every ≤ 10 s)."""

    def __init__(self, out: IO[str], message: str) -> None:
        self._out, self._message = out, message
        self._stop = threading.Event()
        self._thread = threading.Thread(target=self._beat, daemon=True)

    def _beat(self) -> None:
        while not self._stop.wait(5.0):
            write({"status": "loading", "message": self._message}, self._out)

    def __enter__(self) -> None:
        write({"status": "loading", "message": self._message}, self._out)
        self._thread.start()

    def __exit__(self, *exc: object) -> None:
        self._stop.set()
        self._thread.join()


def _error(code: str, e: BaseException) -> dict[str, str]:
    return {"code": code, "message": f"{type(e).__name__}: {e}"[:4096]}


def run(
    metric: SidecarMetric, argv: Sequence[str] | None = None, *, streams: tuple[IO[str], IO[str]] | None = None
) -> int:
    """Runs the protocol of §9.7.2-§9.7.4 for ``metric`` until ``quit`` or end of input; returns the exit status.

    ``streams`` (input, output) is for tests; by default the process's stdin and its real stdout are used, and
    fd 1 is redirected to stderr first.
    """
    del argv  # reserved for adapter options on the command line
    inp, out = streams if streams is not None else _protocol_streams()
    with _Heartbeat(out, f"loading {type(metric).__name__}"):
        metric.load()
    descriptor = metric.descriptor()
    write({"ovt_sidecar": PROTOCOL, "descriptor": descriptor, "capabilities": metric.capabilities()}, out)
    configured = False
    for msg in read_lines(inp):
        cmd = msg.get("cmd")
        if cmd == "configure":
            try:
                metric.configure(msg)
            except Exception as e:  # noqa: BLE001 - every refusal goes back to the host as an error reply
                code = getattr(e, "code", "configure_failed")
                write({"error": _error(code, e)}, out)
                continue
            configured = True
            reply: dict[str, Any] = {"ok": True}
            engine = metric.engine()
            if engine:  # SPEC-ASSUMPTION(#1520): the optional "engine" of the configure reply, 1 to 1024 bytes
                reply["engine"] = engine.encode()[:MAX_ENGINE_BYTES].decode(errors="ignore")
            write(reply, out)
        elif cmd == "score":
            frame = msg.get("frame")
            if not configured:
                write({"frame": frame, "error": {"code": "not_configured", "message": "score before configure"}}, out)
                continue
            try:
                ref = open_shm_frame(msg["ref"]) if msg.get("ref") is not None else None
                dist = open_shm_frame(msg["dist"])
                metric.current = msg
                values, block_map = metric.score(ref, dist)
                map_url = msg.get("map")
                if block_map is not None and map_url is not None:
                    write_map(map_url, block_map)
                else:
                    map_url = None
            except Exception as e:  # noqa: BLE001 - a failed frame is NaN plus a warning on the host (§9.7.4)
                write({"frame": frame, "error": _error(getattr(e, "code", "score_failed"), e)}, out)
                continue
            # SPEC-ASSUMPTION(#1351): the reply's "map" names the object the host gave (ruled), or is null.
            write({"frame": frame, "values": [float(v) for v in values], "map": map_url}, out)
        elif cmd == "finish":
            try:
                seq = metric.finish()
            except Exception as e:  # noqa: BLE001
                sys.stderr.write(f"ovt_sidecar: finish failed: {type(e).__name__}: {e}\n")
                seq = None
            write({"values": None if seq is None else [float(v) for v in seq]}, out)
        elif cmd == "quit":
            break
        else:
            raise ProtocolError(f"unknown command {cmd!r}")
    metric.close()
    return 0
