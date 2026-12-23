# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
""":class:`FrameAnalysis`, ``Stream.analyze`` and the YUView export (chapter 12 §12.4.2, WI-4.541).

A :class:`FrameAnalysis` wraps one ``FrameAnalysis`` FlatBuffer (chapter 06 §6.3). The ``CellGrid`` vectors and the
planes are zero-copy, read-only NumPy views (FR-API-102): grid views are backed by the buffer, which they keep alive;
plane views are backed by the analysis session's plane store, so the session refuses the next analysis call while one
of them is alive (the call would reclaim the memory they show). Delete the views first or take ``.copy()``.

This module imports NumPy; ``import ovt`` does not load it (FR-API-106), :meth:`ovt.Stream.analyze` does.
"""

from __future__ import annotations

import importlib
import pathlib
import os
from collections.abc import Iterable, Iterator
from typing import TYPE_CHECKING, Any

import numpy as np

from ovt import _core, _fb
from ovt.model import _GRID_FIELDS, _camel

if TYPE_CHECKING:
    from ovt._stream import Stream, StreamIndex

__all__ = ["BlockTable", "CellGrid", "FrameAnalysis", "MotionVectorTable", "SymbolTable", "export_yuview_csv"]

# ovt.fb.PlaneStage by lower-case name without separators; "recon" is the spelling of the §12.4.2 examples.
_STAGES = {
    "reconstruction": 0,
    "recon": 0,
    "prediction": 1,
    "pred": 1,
    "residual": 2,
    "resid": 2,
    "predeblock": 3,
    "presaoorcdef": 4,
    "prelooprestoration": 5,
    "coefficients": 6,
    "coeff": 6,
}

# The YUView statistics types of chapter 06 §6.8.2 by id (ovt::model yuview_csv.cpp kTypeNames); ids 23..31 are
# OVT_BlockGrid_<BlockKind> in BlockKind order.
_YUVIEW_TYPES = (
    "PredMode QP IntraModeY IntraModeC MV0 MV1 Ref0 Ref1 TxLog2W TxLog2H TxType Cbf BitsX8 Skip Level PartitionId "
    "DeblockBsV DeblockBsH FilterIdx PartitionType MergeOrDirect MVD0 MVD1"
).split()
_BLOCK_KINDS = ("MB", "SubMB", "CTU", "CU", "PU", "TU", "SB", "Block", "TXB", "Other")


def _stage_id(stage: str | int) -> int:
    if isinstance(stage, int):
        return stage
    try:
        return _STAGES[stage.lower().replace("_", "").replace("-", "")]
    except KeyError:
        raise ValueError(f"unknown plane stage {stage!r}; one of {', '.join(sorted(_STAGES))}") from None


def _stage_mask(planes: Iterable[str | int]) -> int:
    mask = 0
    for p in planes:
        mask |= 1 << _stage_id(p)
    return mask


def _kind_id(kind: str | int) -> int:
    if isinstance(kind, int):
        return kind
    for i, name in enumerate(_BLOCK_KINDS):
        if name.lower() == kind.lower():
            return i
    raise ValueError(f"unknown block kind {kind!r}; one of {', '.join(_BLOCK_KINDS)}")


def _yuview_type_ids(types: Iterable[str | int] | None) -> list[int]:
    ids: list[int] = []
    for t in types or ():
        if isinstance(t, int):
            ids.append(t)
            continue
        name = t.removeprefix("OVT_")
        if name.lower().startswith("blockgrid_"):
            ids.append(23 + _kind_id(name[len("BlockGrid_") :]))
            continue
        for i, known in enumerate(_YUVIEW_TYPES):
            if known.lower() == name.lower():
                ids.append(i)
                break
        else:
            raise ValueError(f"unknown YUView statistics type {t!r}; e.g. OVT_QP, OVT_MV0, OVT_BlockGrid_CU")
    return ids


class CellGrid:
    """The ``CellGrid`` of a frame: ``cells_w``, ``cells_h`` and one attribute per vector (``qp``, ``pred``, ``mv0_x``,
    ``bits_x8``, ... as in the schema). Each is a read-only NumPy array of shape ``(cells_h, cells_w)`` and the
    schema's element type, a view over the FlatBuffer, or ``None`` when the plugin did not fill it.

    Example::

        qp = fa.grid.qp                     # (cells_h, cells_w) int16, -1 = not applicable
    """

    __slots__ = ("_g", "cells_h", "cells_w")

    def __init__(self, grid: Any) -> None:
        self._g = grid
        self.cells_w = int(grid.CellsW())
        self.cells_h = int(grid.CellsH())

    def __getattr__(self, name: str) -> np.ndarray | None:
        if name not in _GRID_FIELDS:
            raise AttributeError(f"CellGrid has no vector {name!r}")
        acc = _camel(name)
        if getattr(self._g, acc + "Length")() == 0:
            return None
        arr = getattr(self._g, acc + "AsNumpy")()
        if arr.size != self.cells_w * self.cells_h:
            raise ValueError(f"grid.{name} has {arr.size} entries, expected {self.cells_w}x{self.cells_h}")
        out: np.ndarray = arr.reshape(self.cells_h, self.cells_w)
        return out

    def __dir__(self) -> list[str]:
        return ["cells_h", "cells_w", *_GRID_FIELDS]

    def __repr__(self) -> str:
        return f"<ovt.CellGrid {self.cells_w}x{self.cells_h} cells>"


class _Columns:
    """Base of the tables whose columns are NumPy arrays built (once, on first use) from a FlatBuffer vector."""

    def __init__(self, root: Any, count: int) -> None:
        self._root = root
        self._n = count
        self._cache: dict[str, Any] | None = None

    def __len__(self) -> int:
        return self._n

    def _build(self) -> dict[str, Any]:  # pragma: no cover - overridden
        raise NotImplementedError

    def _col(self, name: str) -> Any:
        if self._cache is None:
            self._cache = self._build()
        return self._cache[name]


def _rect_array(rects: list[tuple[int, int, int, int]]) -> np.ndarray:
    return np.array(rects, dtype=np.int32).reshape(-1, 4)


class BlockTable(_Columns):
    """The block tree as columns, one row per ``Block`` in id order: ``id``, ``parent``, ``kind`` (``ovt.fb.BlockKind``
    value), ``rect`` ``(N, 4)`` ``(x, y, w, h)``, ``pred`` (``PredKind``), ``qp``, ``bits_x8``. :meth:`ext` decodes the
    codec extension table of one block."""

    def _build(self) -> dict[str, Any]:
        r = self._root
        rows = [r.Blocks(i) for i in range(self._n)]
        rects = [(b.Rect().X(), b.Rect().Y(), b.Rect().W(), b.Rect().H()) for b in rows]
        return {
            "id": np.array([b.Id() for b in rows], dtype=np.uint32),
            "parent": np.array([b.Parent() for b in rows], dtype=np.int32),
            "kind": np.array([b.Kind() for b in rows], dtype=np.uint8),
            "rect": _rect_array(rects),
            "pred": np.array([b.Pred() for b in rows], dtype=np.uint8),
            "qp": np.array([b.Qp() for b in rows], dtype=np.int16),
            "bits_x8": np.array([b.BitsX8() for b in rows], dtype=np.uint32),
        }

    id = property(lambda self: self._col("id"))
    parent = property(lambda self: self._col("parent"))
    kind = property(lambda self: self._col("kind"))
    rect = property(lambda self: self._col("rect"))
    pred = property(lambda self: self._col("pred"))
    qp = property(lambda self: self._col("qp"))
    bits_x8 = property(lambda self: self._col("bits_x8"))

    def ext(self, i: int) -> dict[str, Any] | None:
        """Block ``i``'s codec extension table (``HevcCu``, ``Av1Block``, ...) as a dict; ``None`` when it has none."""
        b = self._root.Blocks(i)
        name = b.ExtType()
        if not name or b.ExtLength() == 0:
            return None
        type_name = name.decode()
        cls = getattr(importlib.import_module(f"ovt.fb.{type_name}"), type_name)
        result: dict[str, Any] = _fb.to_plain(_fb.record(cls.GetRootAs(bytes(b.ExtAsNumpy()), 0)))
        return result

    def __repr__(self) -> str:
        return f"<ovt.BlockTable {self._n} blocks>"


class MotionVectorTable(_Columns):
    """The motion vectors as columns: ``block_id``, ``list``, ``ref``, ``rect`` ``(N, 4)``, ``mv`` and ``mvd`` ``(N, 2)``
    (1/16 luma sample units), ``flags`` and ``predictor`` (a list of strings)."""

    def _build(self) -> dict[str, Any]:
        rows = [self._root.Mvs(i) for i in range(self._n)]
        return {
            "block_id": np.array([m.BlockId() for m in rows], dtype=np.uint32),
            "list": np.array([m.List() for m in rows], dtype=np.uint8),
            "ref": np.array([m.Ref() for m in rows], dtype=np.int8),
            "rect": _rect_array([(m.Rect().X(), m.Rect().Y(), m.Rect().W(), m.Rect().H()) for m in rows]),
            "mv": np.array([(m.MvX(), m.MvY()) for m in rows], dtype=np.int16).reshape(-1, 2),
            "mvd": np.array([(m.MvdX(), m.MvdY()) for m in rows], dtype=np.int16).reshape(-1, 2),
            "flags": np.array([m.Flags() for m in rows], dtype=np.uint16),
            "predictor": [(m.Predictor() or b"").decode() for m in rows],
        }

    block_id = property(lambda self: self._col("block_id"))
    list = property(lambda self: self._col("list"))
    ref = property(lambda self: self._col("ref"))
    rect = property(lambda self: self._col("rect"))
    mv = property(lambda self: self._col("mv"))
    mvd = property(lambda self: self._col("mvd"))
    flags = property(lambda self: self._col("flags"))
    predictor = property(lambda self: self._col("predictor"))

    def __repr__(self) -> str:
        return f"<ovt.MotionVectorTable {self._n} vectors>"


class SymbolTable(_Columns):
    """Per-symbol entropy cost (``x4``, ``y4``, ``symbol_id``, ``bits_x8``, ``count`` columns) and the ``names`` that
    ``symbol_id`` indexes."""

    def _build(self) -> dict[str, Any]:
        r = self._root
        rows = [r.Symbols(i) for i in range(self._n)]
        return {
            "x4": np.array([s.X4() for s in rows], dtype=np.uint16),
            "y4": np.array([s.Y4() for s in rows], dtype=np.uint16),
            "symbol_id": np.array([s.SymbolId() for s in rows], dtype=np.uint16),
            "bits_x8": np.array([s.BitsX8() for s in rows], dtype=np.uint32),
            "count": np.array([s.Count() for s in rows], dtype=np.uint32),
            "names": [(r.SymbolNames(i) or b"").decode() for i in range(r.SymbolNamesLength())],
        }

    x4 = property(lambda self: self._col("x4"))
    y4 = property(lambda self: self._col("y4"))
    symbol_id = property(lambda self: self._col("symbol_id"))
    bits_x8 = property(lambda self: self._col("bits_x8"))
    count = property(lambda self: self._col("count"))
    names = property(lambda self: self._col("names"))

    def __repr__(self) -> str:
        return f"<ovt.SymbolTable {self._n} symbols>"


class FrameAnalysis:
    """Block-level analysis of one frame (chapter 06 §6.3 ``FrameAnalysis``).

    ``frame``, ``plugin_id``, ``plugin_version``, ``refs``, ``partitions`` and ``diagnostics`` are plain values;
    ``grid`` (:class:`CellGrid`), ``blocks``, ``mvs`` and ``symbols`` are tables of NumPy columns; ``qp_hist`` is a
    ``(256,)`` ``uint32`` array. :meth:`plane` returns the delivered planes as 2-D views, :meth:`block_at` looks a
    block up by luma position and :meth:`to_yuview_csv` exports the statistics for YUView.

    Example::

        fa = s.analyze(5, planes=["recon"])
        print(fa.plugin_id, fa.grid.qp.shape, fa.plane("recon", 0).shape)
    """

    def __init__(self, buf: Any, index: StreamIndex, session: _core.Analysis | None = None) -> None:
        self._buf = buf
        self._root = _fb.root("FrameAnalysis", buf)
        self._index = index
        self._session = session

    # -- plain values -----------------------------------------------------------------------------------------
    @property
    def frame(self) -> Any:
        """The ``FrameInfo`` record (``.id.decode_index``, ``.id.display_index``, ``.type``, ``.bit_depth_luma``, ...)."""
        return _fb.record(self._root.Frame())

    @property
    def plugin_id(self) -> str:
        return (self._root.PluginId() or b"").decode()

    @property
    def plugin_version(self) -> str:
        return (self._root.PluginVersion() or b"").decode()

    @property
    def refs(self) -> list[Any]:
        return [_fb.record(self._root.Refs(i)) for i in range(self._root.RefsLength())]

    @property
    def partitions(self) -> list[Any]:
        return [_fb.record(self._root.Partitions(i)) for i in range(self._root.PartitionsLength())]

    @property
    def diagnostics(self) -> list[Any]:
        return [_fb.record(self._root.Diagnostics(i)) for i in range(self._root.DiagnosticsLength())]

    @property
    def qp_hist(self) -> np.ndarray:
        arr = self._root.QpHistAsNumpy()
        if not isinstance(arr, np.ndarray):  # flatc returns 0 for an absent vector
            return np.zeros(256, dtype=np.uint32)
        return arr

    # -- tables -----------------------------------------------------------------------------------------------
    @property
    def grid(self) -> CellGrid | None:
        """The :class:`CellGrid`, or ``None`` when the plugin delivered no grid."""
        g = self._root.Grid()
        return None if g is None else CellGrid(g)

    @property
    def blocks(self) -> BlockTable:
        return BlockTable(self._root, self._root.BlocksLength())

    @property
    def mvs(self) -> MotionVectorTable:
        return MotionVectorTable(self._root, self._root.MvsLength())

    @property
    def symbols(self) -> SymbolTable | None:
        n = self._root.SymbolsLength()
        return SymbolTable(self._root, n) if n else None

    # -- planes -----------------------------------------------------------------------------------------------
    @property
    def planes(self) -> list[tuple[str, int]]:
        """The ``(stage, plane)`` pairs this analysis delivered, for example ``("Reconstruction", 0)``."""
        out = []
        for i in range(self._root.PlanesLength()):
            p = self._root.Planes(i)
            out.append((_fb.enum_name("PlaneStage", p.Stage()), int(p.Plane())))
        return out

    def plane(self, stage: str = "recon", plane: int = 0) -> np.ndarray:
        """Plane ``plane`` (0 Y, 1 U, 2 V) of ``stage`` (``"recon"``, ``"pred"``, ``"residual"``, ``"pre_deblock"``,
        ``"pre_sao_or_cdef"``, ``"pre_loop_restoration"``, ``"coefficients"``) as a read-only 2-D view ``(H, W)`` of
        uint8, uint16, int16 or int32 samples, without a copy.

        The planes must have been asked for (``s.analyze(i, planes=["recon"])``) and stay available while the
        session holds the last 4 frames (2 on Android); a view must be deleted before the next ``analyze`` call.
        Raises :class:`LookupError` when this analysis delivered no such plane.
        """
        want = _stage_id(stage)
        if self._session is None:
            raise LookupError("this FrameAnalysis has no analysis session (it was not produced by Stream.analyze)")
        for i in range(self._root.PlanesLength()):
            p = self._root.Planes(i)
            if p.Stage() == want and p.Plane() == plane:
                view: np.ndarray = self._session.plane((p.BlobId() or b"").decode())
                return view
        have = ", ".join(f"{s}/{n}" for s, n in self.planes) or "none"
        raise LookupError(
            f"plane {stage!r}/{plane} was not delivered (delivered: {have}); pass planes=[...] to analyze"
        )

    # -- lookups and export -------------------------------------------------------------------------------------
    def block_at(self, x: int, y: int, kind: str | None = None) -> Any:
        """The ``Block`` record of block kind ``kind`` (``"CU"``, ``"PU"``, ``"TU"``, ``"CTU"``, ``"MB"``, ``"SB"``, ...)
        that contains luma sample ``(x, y)``; the grid's leaf block when ``kind`` is ``None`` or no block of that kind
        is on the path. Raises :class:`IndexError` outside the picture."""
        bid = _core.block_at(self._buf, x, y, None if kind is None else _kind_id(kind))
        if bid is None:
            raise IndexError(f"no block at luma sample ({x}, {y})")
        return _fb.record(self._root.Blocks(bid))

    def to_json(self, *, pretty: bool = False) -> str:
        """The chapter 06 §6.8.1 JSON text of this analysis (what ``ovt analyze --format json`` prints per frame)."""
        return _core.fb_to_json(self._buf, "FrameAnalysis", pretty)

    @property
    def raw(self) -> memoryview:
        """The FlatBuffer bytes (for saving or sending)."""
        return memoryview(self._buf)

    def to_yuview_csv(
        self,
        path: str | os.PathLike[str],
        *,
        types: Iterable[str | int] | None = None,
        append: bool = False,
        poc: str = "display_index",
    ) -> None:
        """Writes this frame as a YUView statistics CSV (chapter 06 §6.8.2). ``types`` selects statistics types by name
        (``"OVT_QP"``, ``"MV0"``, ``"BlockGrid_CU"``) or id; ``poc`` is the value of the POC column,
        ``"display_index"`` (default) or ``"poc"``.

        With ``append=True`` only the data rows are added to an existing file whose header came from an earlier call;
        a frame with a statistics type that header does not declare raises :class:`ValueError` (rows the header does
        not describe are never written). To write a range with one exact header use :func:`export_yuview_csv`.
        """
        # SPEC-ASSUMPTION(#1239): append adds rows only, after checking the file header declares every type; else ValueError.
        _write_yuview(path, self._index, [self._buf], types, poc, "", append)

    def __repr__(self) -> str:
        fid = self.frame.id
        return f"<ovt.FrameAnalysis display {fid.display_index} decode {fid.decode_index} plugin {self.plugin_id!r}>"


def _declared_types(csv_text: str) -> set[str]:
    """The ``%;type;<id>;<name>`` declarations of a YUView statistics CSV."""
    return {ln.split(";")[2] for ln in csv_text.splitlines() if ln.startswith("%;type;")}


def _write_yuview(
    path: str | os.PathLike[str],
    index: StreamIndex,
    frames: list[Any],
    types: Iterable[str | int] | None,
    poc: str,
    basename: str,
    append: bool,
    fps: float = 0.0,
) -> None:
    if poc not in ("display_index", "poc"):
        raise ValueError("poc must be 'display_index' or 'poc'")
    text = _core.yuview_csv(index.raw, frames, _yuview_type_ids(types), poc == "poc", basename, fps)
    mode = "w"
    if append and os.path.exists(path):
        declared = _declared_types(pathlib.Path(path).read_text(encoding="ascii"))
        needed = _declared_types(text)
        if not needed <= declared:
            raise ValueError(
                f"the frame has statistics types the file's header does not declare ({', '.join(sorted(needed - declared))}); "
                "write the range with ovt.export_yuview_csv so one header covers every frame"
            )
        text = "".join(line for line in text.splitlines(keepends=True) if not line.startswith("%;"))
        mode = "a"
    with open(path, mode, encoding="ascii", newline="") as f:
        f.write(text)


def export_yuview_csv(
    path: str | os.PathLike[str],
    frames: Iterable[FrameAnalysis],
    *,
    types: Iterable[str | int] | None = None,
    poc: str = "display_index",
    basename: str = "",
    fps: float = 0.0,
) -> None:
    """Writes one YUView statistics CSV for ``frames`` (analyses of one stream, in display order) with a header that
    covers all of them. Holds the FlatBuffers of all frames until the file is written.

    Example::

        ovt.export_yuview_csv("stats.csv", s.analyze_range(0, 29))
    """
    items = list(frames)
    if not items:
        raise ValueError("no frames to export")
    _write_yuview(path, items[0]._index, [f._buf for f in items], types, poc, basename, False, fps)


# -- Stream.analyze ----------------------------------------------------------------------------------------------------


def _session(stream: Stream, plugin: str | None) -> tuple[StreamIndex, _core.Analysis]:
    idx = stream.index()
    session = stream._analyses.get(plugin)
    if session is None:
        session = _core.Analysis.open(stream._handle, plugin)
        stream._analyses[plugin] = session
    return idx, session


def _decode_index(idx: StreamIndex, frame: int, order: str) -> int:
    if order == "display":
        order_map = idx.display_order
        if not 0 <= frame < len(order_map):
            raise IndexError("display index out of range")
        return int(order_map[frame])
    if order == "decode":
        if not 0 <= frame < idx.frame_count:
            raise IndexError("decode index out of range")
        return frame
    raise ValueError("order must be 'display' or 'decode'")


def analyze(
    stream: Stream, frame: int, *, plugin: str | None, planes: Iterable[str | int], order: str
) -> FrameAnalysis:
    """Implementation of :meth:`ovt.Stream.analyze`."""
    mask = _stage_mask(planes)
    idx, session = _session(stream, plugin)
    di = _decode_index(idx, frame, order)
    return FrameAnalysis(session.frame(di, mask), idx, session)


def analyze_range(
    stream: Stream, first: int, last: int, *, plugin: str | None, planes: Iterable[str | int], order: str
) -> Iterator[FrameAnalysis]:
    """Implementation of :meth:`ovt.Stream.analyze_range`."""
    mask = _stage_mask(planes)
    idx, session = _session(stream, plugin)
    if last < first:
        raise ValueError("last must not be below first")
    if order == "decode":
        _decode_index(idx, first, order)
        _decode_index(idx, last, order)
        found: list[bytes] = []
        session.range(first, last, mask, found.append)
        yield from (FrameAnalysis(b, idx, session) for b in found)
        return
    for i in range(first, last + 1):
        try:
            fa = FrameAnalysis(session.frame(_decode_index(idx, i, order), mask), idx, session)
        except RuntimeError as e:
            if "still alive" not in str(e):
                raise
            raise RuntimeError(
                f"{e}. In a loop over analyze_range, `del` the plane view of the previous frame or store "
                "`fa.plane(...).copy()` before the iterator advances"
            ) from None
        yield fa
