# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
""":class:`Stream`, its index, frames, units and syntax trees (chapter 12 §12.4.2, WI-4.540)."""

from __future__ import annotations

import json
from collections.abc import Callable, Iterable, Iterator, Sequence
from dataclasses import dataclass
from typing import TYPE_CHECKING, Any, overload

from ovt import _core, _fb

if TYPE_CHECKING:
    import numpy as np

    from ovt._analysis import FrameAnalysis
    from ovt._container import Container
    from ovt._picture import Decoder, Picture

__all__ = ["FrameTable", "Progress", "Stream", "StreamIndex", "SyntaxNode", "Unit"]


@dataclass(frozen=True, slots=True)
class Progress:
    """One progress report of a long call (``ovt_JobProgress``): ``fraction`` is 0.0-1.0, or -1.0 when unknown."""

    fraction: float
    done: int
    total: int
    stage: str


@dataclass(frozen=True, slots=True)
class ColorDescription:
    """Mirror of ``ovt_ColorDescription`` (backbone §0.5.6): H.273 code points and static HDR metadata."""

    primaries: int
    transfer: int
    matrix: int
    full_range: bool
    chroma_siting: int
    chroma_format: int
    bit_depth: int
    mdcv_primaries: list[tuple[int, int]]
    mdcv_white_point: tuple[int, int]
    mdcv_max_luminance: int
    mdcv_min_luminance: int
    max_cll: int
    max_fall: int
    has_hdr10plus: bool
    has_dolby_vision: bool
    dv_profile: int
    dv_level: int


class SyntaxNode:
    """One element of a parsed syntax tree (``.name .descriptor .value .enum_name .derived .span .spec_ref
    .children .diagnostics``).

    Example::

        sps = s.unit(0).header
        print(sps.find("pic_width_in_luma_samples").value)
    """

    __slots__ = ("_buf", "_n")

    def __init__(self, node: Any, buf: Any) -> None:
        self._n = node
        self._buf = buf  # keeps the FlatBuffer alive

    @property
    def name(self) -> str:
        return (self._n.Name() or b"").decode()

    @property
    def descriptor(self) -> str:
        return (self._n.Descriptor() or b"").decode()

    @property
    def kind(self) -> str:
        return _fb.enum_name("SyntaxValueKind", self._n.Kind())

    @property
    def value(self) -> int | bool | bytes | str | None:
        """The element's value, typed by ``kind`` (``None`` for a structure node)."""
        k = self.kind
        if k in ("UInt", "Enum"):
            return int(self._n.Uvalue())
        if k in ("Int", "Fixed"):
            return int(self._n.Ivalue())
        if k == "Bool":
            return bool(self._n.Bvalue())
        if k == "Bytes":
            arr = self._n.BytesAsNumpy()
            return bytes(arr) if hasattr(arr, "tobytes") else b""
        if k == "String":
            return (self._n.Svalue() or b"").decode()
        return None

    @property
    def enum_name(self) -> str:
        return (self._n.EnumName() or b"").decode()

    @property
    def derived(self) -> str:
        return (self._n.Derived() or b"").decode()

    @property
    def spec_ref(self) -> str:
        return (self._n.SpecRef() or b"").decode()

    @property
    def span(self) -> tuple[int, int]:
        """``(bit_offset, bit_length)`` inside the owning unit."""
        sp = self._n.Span()
        return (0, 0) if sp is None else (int(sp.BitOffset()), int(sp.BitLength()))

    @property
    def children(self) -> list[SyntaxNode]:
        return [SyntaxNode(self._n.Children(i), self._buf) for i in range(self._n.ChildrenLength())]

    @property
    def diagnostics(self) -> list[Any]:
        return [_fb.record(self._n.Diagnostics(i)) for i in range(self._n.DiagnosticsLength())]

    def find(self, name: str) -> SyntaxNode | None:
        """The first node named ``name`` in this subtree (depth first, this node included), or ``None``."""
        if self.name == name:
            return self
        for c in self.children:
            hit = c.find(name)
            if hit is not None:
                return hit
        return None

    def to_dict(self) -> dict[str, Any]:
        """The subtree as JSON-ready dicts (the chapter 06 §6.8.1 JSON form of ``SyntaxNode``)."""
        result: dict[str, Any] = (
            json.loads(_core.fb_to_json(self._buf, "SyntaxNode"))
            if self._is_root
            else (_fb.to_plain(_fb.record(self._n)))
        )
        return result

    @property
    def _is_root(self) -> bool:
        return bool(self._n._tab.Pos == _fb.root("SyntaxNode", self._buf)._tab.Pos)

    def trace(self) -> str:
        """The ``ovt dump --trace`` text of this unit's tree (chapter 12 §12.2.3.1; root nodes only)."""
        if not self._is_root:
            raise ValueError("trace() is available on the root node of a unit")
        return _core.syntax_trace(self._buf)

    def __repr__(self) -> str:
        return f"<SyntaxNode {self.name} {self.descriptor} = {self.value!r}>"


class Unit:
    """One NAL unit or OBU of a stream: the ``Unit`` record fields plus ``.raw``, ``.rbsp``, ``.header``."""

    def __init__(self, stream: Stream, record: Any) -> None:
        self._stream = stream
        self.record = record

    def __getattr__(self, name: str) -> Any:
        return getattr(self.record, name)

    @property
    def raw(self) -> bytes:
        """The unit's bytes as stored in the file (start code or length prefix excluded)."""
        raw, _ = self._stream._handle.unit_bytes(self.record.index)
        return bytes(raw)

    @property
    def rbsp(self) -> bytes:
        """The unit's bytes without emulation-prevention bytes (the raw bytes for AV1)."""
        _, rbsp = self._stream._handle.unit_bytes(self.record.index)
        return bytes(rbsp)

    @property
    def header(self) -> SyntaxNode | None:
        """The parsed syntax tree (re-parsed on demand for lazily indexed units); ``None`` when nothing parsed."""
        buf = self._stream._handle.unit_syntax(self.record.index)
        if len(buf) == 0:
            return None
        return SyntaxNode(_fb.root("SyntaxNode", buf), buf)

    def trace(self) -> str:
        """The trace text of this unit's header (empty when the unit has no parsed header)."""
        h = self.header
        return "" if h is None else h.trace()

    def __repr__(self) -> str:
        return f"<ovt.Unit {self.record.index} {self.record.type_name}>"


class FrameTable(Sequence[Any]):
    """The frames of a stream in **display order**: ``len()``, ``[i]`` (a ``FrameInfo`` record with ``.type`` as a
    ``FrameType`` name), ``.decode(i)`` for a :class:`~ovt.Picture` and ``.to_pandas()``."""

    def __init__(self, stream: Stream, index: StreamIndex) -> None:
        self._stream = stream
        self._index = index
        self._order = index.display_order

    def __len__(self) -> int:
        return len(self._order)

    @overload
    def __getitem__(self, i: int) -> Any: ...
    @overload
    def __getitem__(self, i: slice) -> list[Any]: ...
    def __getitem__(self, i: int | slice) -> Any:
        if isinstance(i, slice):
            return [self[j] for j in range(*i.indices(len(self)))]
        n = len(self)
        if i < 0:
            i += n
        if not 0 <= i < n:
            raise IndexError("frame index out of range")
        return self._index.frame(int(self._order[i]))

    def decode(self, i: int) -> Picture:
        """Decodes the frame shown at display index ``i`` (software decoder)."""
        return self._stream.picture(i)

    def to_pandas(self) -> Any:
        """The table as a pandas DataFrame, one row per frame in display order (pandas is optional)."""
        import pandas as pd

        rows = []
        for f in self:
            d = _fb.to_plain(f)
            fid = d.pop("id") or {}
            d["decode_index"] = fid.get("decode_index")
            d["display_index"] = fid.get("display_index")
            rows.append(d)
        return pd.DataFrame(rows)


class StreamIndex:
    """A built ``StreamIndex`` (chapter 07 §7.4.2): records are read from the FlatBuffer on access."""

    def __init__(self, data: bytes) -> None:
        self.raw = data
        self._t = _fb.root("StreamIndex", data)

    @property
    def codec(self) -> str:
        return _fb.enum_name("Codec", self._t.Codec())

    @property
    def frame_count(self) -> int:
        return int(self._t.FramesLength())

    @property
    def unit_count(self) -> int:
        return int(self._t.UnitsLength())

    def frame(self, decode_index: int) -> Any:
        """The ``FrameInfo`` record of frame ``decode_index`` (decode order)."""
        if not 0 <= decode_index < self.frame_count:
            raise IndexError("decode index out of range")
        return _fb.record(self._t.Frames(decode_index))

    def unit(self, index: int) -> Any:
        """The ``Unit`` record ``index`` (decode order; header trees are left to :attr:`Unit.header`)."""
        if not 0 <= index < self.unit_count:
            raise IndexError("unit index out of range")
        return _fb.record(self._t.Units(index))

    @property
    def display_order(self) -> np.ndarray:
        """decode_index per display slot (read-only NumPy view)."""
        import numpy as np

        arr = self._t.DisplayOrderAsNumpy()
        if not isinstance(arr, np.ndarray):  # flatc returns 0 for an absent vector
            return np.zeros(0, dtype=np.int32)
        arr.setflags(write=False)
        return arr

    @property
    def diagnostics(self) -> list[Any]:
        return [_fb.record(self._t.Diagnostics(i)) for i in range(self._t.DiagnosticsLength())]

    def to_json(self, *, pretty: bool = False) -> str:
        """The chapter 06 §6.8.1 JSON text of the index (the same text the CLI prints)."""
        return _core.fb_to_json(self.raw, "StreamIndex", pretty)


class Stream:
    """One video track of a container (``ovt_Stream``). Not for concurrent use from two threads: a second
    thread's call raises ``RuntimeError("Stream is busy in another thread")``.

    Example::

        with ovt.open("clip.mp4") as c:
            s = c.video
            print(s.codec, len(s.frames), s.frames[0].type)
    """

    def __init__(self, handle: _core.Stream, container: Container) -> None:
        self._handle = handle
        self.container = container
        self._index: StreamIndex | None = None
        self._analyses: dict[str | None, _core.Analysis] = {}  # analysis sessions by plugin id (None = default)

    @property
    def codec(self) -> str:
        """``"H264"``, ``"H265"``, ``"AV1"`` (the ``Codec`` enum name)."""
        return _fb.enum_name("Codec", self._handle.codec)

    @property
    def color(self) -> ColorDescription:
        """Merged container and bitstream colour description."""
        return ColorDescription(**self._handle.color())

    def index(self, *, rebuild: bool = False, progress: Callable[[Progress], None] | None = None) -> StreamIndex:
        """Builds (once) and returns the :class:`StreamIndex`. ``progress`` is called with :class:`Progress` from
        a worker thread; an exception it raises cancels the build and is re-raised here."""
        if self._index is None or rebuild:
            cb = None
            if progress is not None:
                user = progress

                def cb(fraction: float, done: int, total: int, stage: str) -> None:
                    user(Progress(fraction, done, total, stage))

            self._handle.build_index(cb)
            self._index = StreamIndex(self._handle.index())
        return self._index

    @property
    def frames(self) -> FrameTable:
        """The frames in display order (builds the index on first use)."""
        return FrameTable(self, self.index())

    def unit(self, index: int) -> Unit:
        """Unit ``index`` (decode order) with its bytes and syntax tree."""
        return Unit(self, self.index().unit(index))

    def units(self, *, type: str | None = None, frame: int | None = None) -> Iterator[Unit]:
        """Iterates over the units, optionally only those whose ``type_name`` is ``type`` or that belong to the frame
        with decode index ``frame``."""
        idx = self.index()
        for i in range(idx.unit_count):
            u = idx.unit(i)
            if type is not None and u.type_name != type:
                continue
            if frame is not None and (u.frame is None or u.frame.decode_index != frame):
                continue
            yield Unit(self, u)

    def analyze(
        self, frame: int, *, plugin: str | None = None, planes: Iterable[str] = (), order: str = "display"
    ) -> FrameAnalysis:
        """Block-level analysis of one frame (chapter 12 §12.4.2): decodes GOP-locally with the analysis plugin
        (``plugin`` or the codec's default) and returns its :class:`~ovt.FrameAnalysis`. ``frame`` is a display
        index (``order="decode"``: a decode index); ``planes`` names the plane stages to deliver (``"recon"``,
        ``"pred"``, ``"residual"``, ...). The session keeps the last 4 frames' planes; a plane view must be deleted
        before the next analysis call.

        Example::

            fa = s.analyze(5, planes=["recon"])
            qp = fa.grid.qp
        """
        from ovt import _analysis

        return _analysis.analyze(self, frame, plugin=plugin, planes=planes, order=order)

    def analyze_range(
        self,
        first: int,
        last: int,
        *,
        plugin: str | None = None,
        planes: Iterable[str] = (),
        order: str = "display",
    ) -> Iterator[FrameAnalysis]:
        """Analyses frames ``first`` to ``last`` (both included) one after another. With ``order="display"`` each
        frame is analysed when the iterator reaches it, so :meth:`~ovt.FrameAnalysis.plane` is available while that
        frame is current; with ``order="decode"`` one native call decodes the whole range first and only the planes
        of its last 4 frames remain readable (the session is busy during that call). A plane view of one frame must
        be deleted or copied before the iterator advances, or the next step raises ``RuntimeError``.

        Example::

            for fa in s.analyze_range(0, 9, planes=["recon"]):
                y = fa.plane().copy()      # a copy may outlive the loop step; the view itself may not
                print(fa.frame.id.display_index, fa.grid.qp.mean(), y.mean())
        """
        from ovt import _analysis

        return _analysis.analyze_range(self, first, last, plugin=plugin, planes=planes, order=order)

    def decoder(self, *, hw: bool = False, id: str | None = None) -> Decoder:
        """A playback :class:`~ovt.Decoder` (software by default; ``hw=True`` prefers the platform decoder)."""
        from ovt._picture import Decoder

        self.index()
        return Decoder(_core.Decoder.open(self._handle, 1 if hw else 0, id))

    def picture(self, frame: int, *, order: str = "display") -> Picture:
        """Decodes one frame (``order="decode"`` takes a decode index) with the software decoder."""
        if order == "decode":
            shown = [int(d) for d in self.index().display_order]
            if frame not in shown:
                raise IndexError("that frame is never shown")
            frame = shown.index(frame)
        elif order != "display":
            raise ValueError("order must be 'display' or 'decode'")
        return self.decoder().frame(frame)

    def __repr__(self) -> str:
        return f"<ovt.Stream {self.codec} of {self.container.path!r}>"
