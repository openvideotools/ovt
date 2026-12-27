# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""``ovt.open`` and :class:`Container` (chapter 12 §12.4.2, WI-4.540)."""

from __future__ import annotations

import builtins
import os
from typing import TYPE_CHECKING, Any, Self

from ovt import _core, _fb

if TYPE_CHECKING:
    from types import TracebackType

    from ovt._stream import Stream

__all__ = ["Container", "open"]

# Chapter 08 §8.5 levels, as ovt_ValidationLevel values (WI-1.224h).
_VALIDATION_LEVELS = {"quick": 0, "standard": 1, "deep": 2}


def _count_arg(count: int | None) -> int:
    """The C API's count argument: 0 means "all", so None maps to 0 and 0 itself is rejected rather than silently
    meaning everything."""
    if count is None:
        return 0
    if count <= 0:
        raise ValueError("count must be None (all) or a positive number of samples")
    return count


class Container:
    """An open media file: its format, box tree, tracks and per-track tables.

    A context manager; :meth:`close` (or leaving the ``with`` block) releases the file once every
    :class:`~ovt.Stream` opened on it is gone.

    Example::

        with ovt.open("clip.mp4") as c:
            print(c.format, [t.codec for t in c.tracks])
    """

    def __init__(self, handle: _core.Container, path: str) -> None:
        self._h: _core.Container | None = handle
        self.path = path

    # -- context manager --------------------------------------------------------------------------------------
    def __enter__(self) -> Self:
        return self

    def __exit__(self, et: type[BaseException] | None, ev: BaseException | None, tb: TracebackType | None) -> None:
        self.close()

    def close(self) -> None:
        """Drops this object's reference to the native container (streams still open keep it alive)."""
        self._h = None

    @property
    def _handle(self) -> _core.Container:
        if self._h is None:
            raise ValueError("I/O operation on a closed Container")
        return self._h

    # -- properties -------------------------------------------------------------------------------------------
    @property
    def format(self) -> str:
        """Container format name: ``"isobmff"``, ``"ivf"``, ``"annexb"``, ``"obu"``, ``"y4m"``, ``"raw"``, ..."""
        return self._handle.format

    @property
    def size(self) -> int:
        """File size in bytes."""
        return self._handle.size

    @property
    def tracks(self) -> list[Any]:
        """One ``TrackInfo`` record per track (fields as in the FlatBuffers table ``TrackInfo``)."""
        h = self._handle
        return [_fb.record(_fb.root("TrackInfo", h.track_info(i))) for i in range(h.track_count)]

    # -- trees and tables ------------------------------------------------------------------------------------
    def tree(self, *, expand: str | int | list[int] = "all") -> Any:
        """The ``ContainerTree`` as a record (``.format``, ``.root`` boxes with ``.fourcc``/``.fields``/children,
        ``.tracks``, ``.diagnostics``). ``expand="all"`` decodes every box first; an int or a list of ints expands
        the boxes at those file offsets; ``"none"`` returns the tree as it is."""
        h = self._handle
        if expand == "all":
            h.expand_all()
        elif isinstance(expand, int):
            h.expand(expand)
        elif isinstance(expand, list):
            for off in expand:
                h.expand(off)
        elif expand != "none":
            raise ValueError(f"expand must be 'all', 'none', an offset or a list of offsets, not {expand!r}")
        return _fb.record(_fb.root("ContainerTree", h.tree()))

    def tree_json(self, **kw: Any) -> dict[str, Any]:
        """:meth:`tree` as plain dicts and lists (JSON-ready)."""
        result: dict[str, Any] = _fb.to_plain(self.tree(**kw))
        return result

    def samples(self, track: int = 0, first: int = 0, count: int | None = None) -> Any:
        """The ``SampleTable`` of ``track`` (all samples when ``count`` is None). Its per-sample columns (``dts``,
        ``offset``, ``size``, ...) are read-only NumPy arrays over the library's buffer, not Python lists; the record
        has ``to_json()`` and ``to_pandas()``."""
        buf = self._handle.sample_table(track, first, _count_arg(count))
        return _fb.record(_fb.root("SampleTable", buf))

    def fragments(self, track: int = 0) -> Any:
        """The ``FragmentTimeline`` of ``track``."""
        return _fb.record(_fb.root("FragmentTimeline", self._handle.fragments(track)))

    def hdr_metadata(self, track: int = 0) -> Any:
        """The ``HdrMetadata`` summary of ``track``."""
        buf, _color = self._handle.hdr_metadata(track)
        return _fb.record(_fb.root("HdrMetadata", buf))

    def encryption(self, track: int = 0, first: int = 0, count: int | None = None) -> Any:
        """The ``EncryptionInfo`` of ``track`` with the per-sample map of ``count`` samples from ``first`` (all when
        ``count`` is None). Never decrypts."""
        buf = self._handle.encryption(track, first, _count_arg(count))
        return _fb.record(_fb.root("EncryptionInfo", buf))

    def edit_list(self, track: int = 0) -> Any:
        """The ``EditList`` of ``track`` (chapter 08 §8.4.2): the resolved presentation timeline with one
        ``EditSegment`` per edit and the sample range each covers. A track without ``elst`` has the one implicit
        normal segment (step 1). Raises :class:`ovt.Unsupported` for a format without edit lists."""
        return _fb.record(_fb.root("EditList", self._handle.edit_list(track)))

    def ts_timing(self) -> Any:
        """The ``TsTiming`` table of an MPEG-TS file (PCR points of ``pcr_pid``, one ``TsPtsPoint`` per PES, bitrate
        per PID). Raises :class:`ovt.Unsupported` for every other container format."""
        return _fb.record(_fb.root("TsTiming", self._handle.ts_timing()))

    def bytes(self, offset: int, length: int) -> builtins.bytes:
        """``length`` file bytes at ``offset`` (the byte service, at most 1 MiB per call)."""
        return builtins.bytes(self._handle.bytes(offset, length))

    def validate(self, level: str = "standard") -> list[Any]:
        """Container validation findings as ``Diagnostic`` records, at the chapter 08 §8.5 ``level``: ``"quick"``
        (structural rules only), ``"standard"`` (every rule that needs no sample reads) or ``"deep"`` (also reads
        samples). Raises ``ValueError`` for any other level."""
        if level not in _VALIDATION_LEVELS:
            raise ValueError(f"level must be one of {', '.join(_VALIDATION_LEVELS)}, not {level!r}")
        lst = _fb.root("DiagnosticList", self._handle.validate(_VALIDATION_LEVELS[level]))
        return [_fb.record(lst.Diagnostics(i)) for i in range(lst.DiagnosticsLength())]

    # -- streams ----------------------------------------------------------------------------------------------
    def stream(self, track: int = -1) -> Stream:
        """Opens video track ``track`` as a :class:`~ovt.Stream`; -1 picks the first H.264/H.265/AV1 track."""
        from ovt._stream import Stream

        return Stream(_core.Stream.open(self._handle, track), self)

    @property
    def video(self) -> Stream:
        """The first video track (``stream(-1)``)."""
        return self.stream(-1)

    def __repr__(self) -> str:
        state = "closed" if self._h is None else self.format
        return f"<ovt.Container {self.path!r} {state}>"


def open(
    path: str | os.PathLike[str] | int,
    *,
    format: str | None = None,
    raw: str | None = None,
    codec: str | None = None,
) -> Container:
    """Opens a media file and returns a :class:`Container`.

    ``path`` is a path or an already open file descriptor (duplicated; the caller keeps it). ``format`` skips
    format sniffing (``"annexb"``, ``"obu"``, ``"raw"``, ...); ``raw`` is the ``WxH:pix_fmt[:num/den]`` of a raw
    YUV file and ``codec`` a hint (``"h264"``, ``"h265"``, ``"av1"``).

    Example::

        with ovt.open("clip.mp4") as c:
            frames = c.video.frames
            print(len(frames), frames[0].type)
    """
    if isinstance(path, int):
        f = _core.File.open_fd(path, 0, False, "")
        name = f.display_name
    else:
        name = os.fsdecode(path)
        f = _core.File.open(name)
    return Container(_core.Container.open(f, format, raw, codec), name)
