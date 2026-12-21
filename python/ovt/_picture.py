# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
""":class:`Picture` and :class:`Decoder` (chapter 12 §12.4.2, zero-copy rule; WI-4.540)."""

from __future__ import annotations

from collections.abc import Iterator
from typing import TYPE_CHECKING

from ovt import _core
from ovt._stream import ColorDescription

if TYPE_CHECKING:
    import numpy as np

__all__ = ["Decoder", "Picture"]


class Picture:
    """A decoded picture. ``y``, ``u`` and ``v`` are read-only 2-D NumPy views (``(H, W)``, uint8 or uint16) over
    the decoder's memory, without a copy; each view's ``.base`` holds the native picture, so a view stays valid
    after the :class:`Picture` and the decoder are gone (D4 b). ``np.array(pic.y)`` makes a writable copy.

    Example::

        pic = s.picture(0)
        print(pic.y.shape, pic.y.dtype, pic.y.mean())
    """

    __slots__ = ("_h",)

    def __init__(self, handle: _core.Picture) -> None:
        self._h = handle

    def plane(self, index: int) -> np.ndarray | None:
        """Plane ``index`` (0 Y, 1 U, 2 V) as a read-only view of the uncropped picture; ``None`` when absent."""
        return self._h.plane(index)

    @property
    def y(self) -> np.ndarray:
        v = self._h.plane(0)
        assert v is not None
        return v

    @property
    def u(self) -> np.ndarray | None:
        return self._h.plane(1)

    @property
    def v(self) -> np.ndarray | None:
        return self._h.plane(2)

    @property
    def color(self) -> ColorDescription:
        return ColorDescription(**self._h.color)

    @property
    def id(self) -> tuple[int, int]:
        """``(decode_index, display_index)``."""
        d, s = self._h.id
        return int(d), int(s)

    @property
    def pts(self) -> int:
        return int(self._h.pts)

    @property
    def timebase(self) -> tuple[int, int]:
        n, d = self._h.timebase
        return int(n), int(d)

    @property
    def crop(self) -> tuple[int, int, int, int]:
        """Conformance window ``(x, y, w, h)`` in luma samples; the planes are the uncropped picture."""
        x, y, w, h = self._h.crop
        return int(x), int(y), int(w), int(h)

    @property
    def chroma_format(self) -> int:
        """0 = 4:0:0, 1 = 4:2:0, 2 = 4:2:2, 3 = 4:4:4."""
        return int(self._h.chroma_format)

    @property
    def hw_decoded(self) -> bool:
        return bool(self._h.hw_decoded)

    def __repr__(self) -> str:
        y = self.y
        return f"<ovt.Picture {self.id} {y.shape[1]}x{y.shape[0]} {y.dtype}>"


class Decoder:
    """A playback decoder: an iterator of :class:`Picture` in display order, with :meth:`seek`.

    Example::

        dec = s.decoder()
        dec.seek(10)
        for pic in dec:
            ...
    """

    def __init__(self, handle: _core.Decoder) -> None:
        self._h = handle

    @property
    def id(self) -> str:
        """The decoder in use, for example ``"ffmpeg:h264"`` or ``"dav1d"``."""
        return self._h.id

    def seek(self, display_index: int) -> None:
        """Positions the decoder so that the next picture is the one shown at ``display_index``."""
        self._h.seek(display_index)

    def frame(self, display_index: int) -> Picture:
        """Seeks to ``display_index`` and decodes that picture."""
        return Picture(self._h.frame(display_index))

    def __iter__(self) -> Iterator[Picture]:
        return self

    def __next__(self) -> Picture:
        p = self._h.next()
        if p is None:
            raise StopIteration
        return Picture(p)
