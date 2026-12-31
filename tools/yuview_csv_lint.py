#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Check an OVT YUView statistics CSV against the YUView 2.x import grammar (chapter 6 §6.8.2, WI-2.584, D27).

    yuview_csv_lint.py FILE.csv

The grammar is the ABNF of chapter 06 §6.8.2: the header ``%;syntax-version;v1.2``, one ``%;seq-specs;<name>;<layer>;
<width>;<height>;<fps>`` line, then ``%;type;<id>;<name>;<kind>`` blocks (kind ``map``, ``range`` or ``vector``) with
their attribute lines, then data rows ``poc;x;y;w;h;type-id;value[;vec-y]``. A type must be declared before a row
uses it, and a row has 7 fields for a ``map`` or ``range`` type and 8 for a ``vector`` type.

Exit codes: 0 the file is valid; 1 a violation, printed as ``FILE:LINE: message`` for the first one only;
2 usage error or an unreadable file.
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

KINDS = ("map", "range", "vector")
COLORMAPS = frozenset(
    {
        "jet",
        "heat",
        "hsv",
        "hot",
        "cool",
        "spring",
        "summer",
        "autumn",
        "winter",
        "gray",
        "bone",
        "copper",
        "pink",
        "lines",
        "col3_gblr",
        "col3_gwr",
        "col3_bblg",
        "col3_tyr",
        "col3_bwr",
        "col3_gbr",
        "col3_rgb",
    }
)
_INT = re.compile(r"-?\d+")
_NUM = re.compile(r"-?\d+(?:\.\d+)?")
_COLOR = re.compile(r"\d{1,3}")


class Violation(Exception):
    def __init__(self, line: int, message: str) -> None:
        super().__init__(message)
        self.line = line
        self.message = message


def _need(cond: bool, line: int, message: str) -> None:
    if not cond:
        raise Violation(line, message)


def _ints(fields: list[str], line: int, what: str) -> None:
    for f in fields:
        _need(_INT.fullmatch(f) is not None, line, f"{what}: '{f}' is not an integer")


def _color(fields: list[str], line: int, what: str) -> None:
    _need(
        len(fields) in (3, 4),
        line,
        f"{what} needs 3 or 4 colour components, found {len(fields)}",
    )
    for f in fields:
        _need(
            _COLOR.fullmatch(f) is not None and int(f) <= 255,
            line,
            f"{what}: '{f}' is not a colour component 0..255",
        )


def _attr(fields: list[str], kind: str, line: int) -> None:
    """One ``%;<keyword>;...`` attribute line inside a type block."""
    key, args = fields[1], fields[2:]
    if key == "mapColor":
        _need(kind == "map", line, f"mapColor in a {kind} type")
        _need(
            len(args) >= 1 and _INT.fullmatch(args[0]) is not None,
            line,
            "mapColor needs an integer value",
        )
        _color(args[1:], line, "mapColor")
    elif key == "defaultRange":
        _need(kind == "range", line, f"defaultRange in a {kind} type")
        _need(
            len(args) == 3,
            line,
            f"defaultRange needs min;max;colormap, found {len(args)} fields",
        )
        _ints(args[:2], line, "defaultRange")
        _need(args[2] in COLORMAPS, line, f"defaultRange: unknown colormap '{args[2]}'")
    elif key == "range":
        _need(kind == "range", line, f"range in a {kind} type")
        _need(len(args) == 2, line, f"range needs min;max, found {len(args)} fields")
        _ints(args, line, "range")
    elif key == "scaleToBlockSize":
        _need(kind == "vector", line, f"scaleToBlockSize in a {kind} type")
        _need(args in (["0"], ["1"]), line, "scaleToBlockSize must be 0 or 1")
    elif key == "vectorColor":
        _need(kind == "vector", line, f"vectorColor in a {kind} type")
        _color(args, line, "vectorColor")
    elif key == "scaleFactor":
        _need(kind == "vector", line, f"scaleFactor in a {kind} type")
        _need(
            len(args) == 1 and _INT.fullmatch(args[0]) is not None and int(args[0]) > 0,
            line,
            "scaleFactor must be a positive integer",
        )
    else:
        raise Violation(line, f"unknown header keyword '{key}'")


def lint(text: str) -> None:
    """Raises Violation for the first grammar violation in ``text``."""
    lines = text.split("\n")
    if lines and lines[-1] == "":
        lines.pop()
    _need(bool(lines), 1, "empty file")
    _need(
        lines[0] == "%;syntax-version;v1.2",
        1,
        "the first line must be '%;syntax-version;v1.2'",
    )
    seq_seen = False
    types: dict[int, str] = {}
    in_data = False
    for n, raw in enumerate(lines[1:], start=2):
        _need("\r" not in raw, n, "line ending must be LF")
        _need(raw.isascii(), n, "non-ASCII character")
        fields = raw.split(";")
        if fields[0] == "%":
            _need(not in_data, n, "header line after the first data row")
            key = fields[1] if len(fields) > 1 else ""
            if key == "syntax-version":
                raise Violation(n, "second syntax-version line")
            if key == "seq-specs":
                _need(not seq_seen, n, "second seq-specs line")
                _need(not types, n, "seq-specs must precede the first type")
                _need(
                    len(fields) == 7,
                    n,
                    f"seq-specs needs name;layer;width;height;fps, found {len(fields) - 2} fields",
                )
                _ints(fields[3:6], n, "seq-specs")
                # 0 x 0 is what the exporter writes for frames without a coded size (mock analyses).
                _need(
                    int(fields[4]) >= 0 and int(fields[5]) >= 0,
                    n,
                    "seq-specs width and height must not be negative",
                )
                _need(
                    _NUM.fullmatch(fields[6]) is not None,
                    n,
                    f"seq-specs fps '{fields[6]}' is not a decimal number",
                )
                seq_seen = True
            elif key == "type":
                _need(seq_seen, n, "type before the seq-specs line")
                _need(
                    len(fields) == 5,
                    n,
                    f"type needs id;name;kind, found {len(fields) - 2} fields",
                )
                _need(
                    _INT.fullmatch(fields[2]) is not None and int(fields[2]) >= 0,
                    n,
                    "type id is not a non-negative integer",
                )
                tid = int(fields[2])
                _need(tid not in types, n, f"type id {tid} declared twice")
                _need(fields[3] != "", n, "type name is empty")
                _need(fields[4] in KINDS, n, f"unknown type kind '{fields[4]}'")
                types[tid] = fields[4]
                current = fields[4]
            else:
                _need(bool(types), n, f"'{key}' outside a type block")
                _attr(fields, current, n)
            continue
        if raw.startswith("%"):
            raise Violation(n, "header lines start with '%;'")
        _need(seq_seen and bool(types), n, "data row before the header is complete")
        in_data = True
        _need(
            len(fields) in (7, 8),
            n,
            f"a data row has 7 or 8 fields, found {len(fields)}",
        )
        _ints(fields[:6], n, "data row")
        tid = int(fields[5])
        _need(tid in types, n, f"type id {tid} was never declared")
        want = 8 if types[tid] == "vector" else 7
        _need(
            len(fields) == want,
            n,
            f"a {types[tid]} row has {want} fields, found {len(fields)}",
        )
        _need(
            int(fields[3]) > 0 and int(fields[4]) > 0,
            n,
            "block width and height must be positive",
        )
        _ints(fields[6:], n, "data row value")
    _need(seq_seen, len(lines), "no seq-specs line")
    # A file with a seq-specs line and no %;type block is an export of a range with no statistics (a plugin that
    # produced no cells): valid, nothing to check beyond the header.


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("file", type=Path)
    args = ap.parse_args(argv)
    try:
        data = args.file.read_bytes()
    except OSError as err:
        print(f"yuview_csv_lint: {err}", file=sys.stderr)
        return 2
    if data.startswith(b"\xef\xbb\xbf"):
        print(f"{args.file}:1: byte order mark", file=sys.stderr)
        return 1
    try:
        lint(data.decode("latin-1"))
    except Violation as v:
        print(f"{args.file}:{v.line}: {v.message}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
