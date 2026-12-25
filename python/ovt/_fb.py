# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Typed views over the FlatBuffers the C API returns (chapter 12 §12.4.2 step 5, WI-4.540).

The readers are the flatc-generated modules in ``ovt.fb`` (WI-0.083/WI-0.095, never committed and never copied
here, chapter 16 §16.3.13). This module turns a generated table object into a frozen dataclass whose fields are the
schema's snake_case names: scalars stay scalars, strings become ``str``, enums named in ``_ENUMS`` become their
enumerator name, structs and sub-tables become nested records and vectors become lists (numeric vectors become
read-only NumPy arrays over the buffer, without a copy). The dataclass types are generated on first use per table
and cached, so ``TrackInfo``, ``FrameInfo`` etc. follow the schema without a hand-written copy of it.
"""

from __future__ import annotations

import dataclasses
import functools
import importlib
import json
import re
from typing import Any

__all__ = ["enum_name", "record", "root", "to_plain"]

# (table, field) -> enum type of that field. flatc's Python output does not say which enum a scalar field uses.
_ENUMS: dict[tuple[str, str], str] = {
    ("StreamIndex", "codec"): "Codec",
    ("TrackInfo", "codec"): "Codec",
    ("TrackInfo", "handler"): "HandlerType",
    ("FrameInfo", "type"): "FrameType",
    ("FrameInfo", "structure"): "PictureStructure",
    ("Diagnostic", "severity"): "Severity",
    ("SyntaxNode", "kind"): "SyntaxValueKind",
    ("Block", "kind"): "BlockKind",
    ("Block", "pred"): "PredKind",
    ("PlaneRef", "stage"): "PlaneStage",
}

_SKIP = {"Init", "GetRootAs", "SizeOf"}
_CAMEL_SPLIT = re.compile(r"(?<!^)(?=[A-Z])")


def _snake(name: str) -> str:
    """flatc accessor name -> schema field name: ``BitDepthLuma`` -> ``bit_depth_luma``, ``Mv0X`` -> ``mv0_x``."""
    return _CAMEL_SPLIT.sub("_", name).lower()


@functools.cache
def _module(type_name: str) -> Any:
    return importlib.import_module(f"ovt.fb.{type_name}")


@functools.cache
def _enum_names(enum_type: str) -> dict[int, str]:
    cls = getattr(_module(enum_type), enum_type)
    return {v: k for k, v in vars(cls).items() if not k.startswith("_") and isinstance(v, int)}


def enum_name(enum_type: str, value: int) -> str:
    """Name of ``value`` in the schema enum ``enum_type`` (``enum_name("FrameType", 2) == "B"``); ``str(value)``
    for a value the generated readers do not know (a newer library)."""
    return _enum_names(enum_type).get(value, str(value))


def root(type_name: str, buf: Any) -> Any:
    """The root table ``type_name`` of a plain (not size-prefixed) FlatBuffer, as the generated reader object.
    ``buf`` is any buffer-protocol object (bytes, ``memoryview`` or an ``ovt._core.Buffer``); nothing is copied."""
    mv = memoryview(buf)
    cls = getattr(_module(type_name), type_name)
    return cls.GetRootAs(mv, 0)


@functools.cache
def _accessors(cls: type) -> tuple[tuple[str, str, bool], ...]:
    """(field, accessor, is_vector) per schema field of a generated class, in definition order."""
    names = [n for n in vars(cls) if n[:1].isupper() and n not in _SKIP and not n.startswith("GetRootAs")]
    out = []
    for n in names:
        if n.endswith(("Length", "IsNone", "AsNumpy")) or "BufferHasIdentifier" in n:
            continue
        if n.endswith("Type") and n[:-4] in names:  # union type tag: folded into the union field
            continue
        out.append((_snake(n), n, f"{n}Length" in names))
    return tuple(out)


class _Record:
    """Base of every generated record: ``to_json()`` and ``to_pandas()`` (WI-4.216)."""

    __slots__ = ()

    def to_json(self, **kw: Any) -> str:
        """The record as a JSON document (nested records, lists and arrays become objects and arrays; ``kw`` goes
        to :func:`json.dumps`)."""
        return json.dumps(to_plain(self), **kw)

    def to_pandas(self) -> Any:
        """The record as a ``pandas.DataFrame``: one row per element when the record is a table of equal-length
        columns (``SampleTable``), else one row of its scalar fields. Needs pandas (not a dependency of ovt)."""
        try:
            import pandas as pd
        except ImportError as e:
            raise ImportError("to_pandas() needs pandas") from e

        fields = {f.name: getattr(self, f.name) for f in dataclasses.fields(self)}  # type: ignore[arg-type]
        cols = {k: v for k, v in fields.items() if hasattr(v, "shape") and getattr(v, "ndim", 0) == 1 and len(v) > 0}
        if cols:
            n = max(len(v) for v in cols.values())
            short = sorted(k for k, v in cols.items() if len(v) != n)
            if short:
                raise ValueError(f"columns {short} are shorter than the {n}-row table; use to_json() for this record")
            return pd.DataFrame(cols)
        scalars = {k: v for k, v in fields.items() if isinstance(v, (bool, int, float, str))}
        return pd.DataFrame([scalars])


@functools.cache
def _dataclass(type_name: str, fields: tuple[str, ...]) -> type:
    return dataclasses.make_dataclass(type_name, list(fields), bases=(_Record,), frozen=True, slots=True, repr=True)


def _value(table: str, field: str, v: Any) -> Any:
    if isinstance(v, bytes):
        return v.decode("utf-8", "replace")
    if isinstance(v, int) and not isinstance(v, bool) and (table, field) in _ENUMS:
        return enum_name(_ENUMS[(table, field)], v)
    if v is not None and hasattr(v, "_tab"):
        return record(v)
    return v


def record(obj: Any) -> Any:
    """A frozen dataclass mirror of the generated table or struct object ``obj`` (see the module docstring)."""
    cls: type = type(obj)
    table = cls.__name__
    values: dict[str, Any] = {}
    for field, acc, is_vec in _accessors(cls):
        fn = getattr(obj, acc)
        if is_vec:
            numpy_acc = getattr(obj, f"{acc}AsNumpy", None)
            if numpy_acc is not None:
                arr = numpy_acc()
                if hasattr(arr, "setflags"):
                    arr.setflags(write=False)
                    values[field] = arr
                    continue
                values[field] = []
                continue
            values[field] = [_value(table, field, fn(j)) for j in range(getattr(obj, f"{acc}Length")())]
            continue
        values[field] = _value(table, field, fn())
    return _dataclass(table, tuple(values))(**values)


def to_plain(value: Any) -> Any:
    """Converts a record (and nested records, lists, NumPy arrays) into JSON-ready dicts, lists and scalars."""
    if dataclasses.is_dataclass(value) and not isinstance(value, type):
        return {f.name: to_plain(getattr(value, f.name)) for f in dataclasses.fields(value)}
    if isinstance(value, list):
        return [to_plain(v) for v in value]
    if hasattr(value, "tolist"):
        return value.tolist()
    return value
