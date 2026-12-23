#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Constant-row reference checker for documentation tables (chapter 9 §9.4.9, WI-4.303 acceptance test 3).

    check_doc_refs.py DOC.md [--pattern REGEX] [--source-root DIR]

A *constant table* is a Markdown table whose first header cell is ``Constant``. Every body row of it must contain a
reference matching ``--pattern`` (default: ``siti_tools/<path>.py:<line>`` or ``:<first>-<last>``, in backticks or
not). With ``--source-root``, the file named by each reference is looked up below that directory and the line number
must exist in it, so a stale line number is caught as well as a missing one. Other tables are ignored.

Exit codes: 0 every constant row is referenced; 1 a row has no (or a dangling) reference, printed as ``DOC:line:
message``; 2 usage or an unreadable file, or a document without any constant table.
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

DEFAULT_PATTERN = r"siti_tools/[\w./-]+\.py:(\d+)(?:-(\d+))?"


def split_row(line: str) -> list[str]:
    """The cells of a Markdown table row; backtick spans keep their pipes."""
    cells, cur, in_code = [], [], False
    text = line.strip()
    text = text.removeprefix("|")
    if text.endswith("|") and not text.endswith("\\|"):
        text = text[:-1]
    i = 0
    while i < len(text):
        ch = text[i]
        if ch == "\\" and i + 1 < len(text) and text[i + 1] == "|":
            cur.append("|")
            i += 2
            continue
        if ch == "`":
            in_code = not in_code
        if ch == "|" and not in_code:
            cells.append("".join(cur).strip())
            cur = []
        else:
            cur.append(ch)
        i += 1
    cells.append("".join(cur).strip())
    return cells


def is_separator(cells: list[str]) -> bool:
    return bool(cells) and all(re.fullmatch(r":?-{3,}:?", c) for c in cells)


def check(
    text: str, name: str, pattern: str, source_root: Path | None
) -> tuple[list[str], int]:
    """Returns (problems, number of constant rows seen)."""
    rx = re.compile(pattern)
    problems: list[str] = []
    rows = 0
    lines = text.splitlines()
    i = 0
    while i < len(lines):
        header = split_row(lines[i]) if lines[i].lstrip().startswith("|") else []
        if (
            header
            and header[0].lower() == "constant"
            and i + 1 < len(lines)
            and is_separator(split_row(lines[i + 1]))
        ):
            i += 2
            while i < len(lines) and lines[i].lstrip().startswith("|"):
                rows += 1
                refs = list(rx.finditer(lines[i]))
                if not refs:
                    problems.append(
                        f"{name}:{i + 1}: constant row without a reference: {lines[i].strip()[:80]}"
                    )
                elif source_root is not None:
                    for m in refs:
                        problems.extend(verify(m, source_root, f"{name}:{i + 1}"))
                i += 1
            continue
        i += 1
    return problems, rows


def verify(match: re.Match[str], root: Path, where: str) -> list[str]:
    ref = match.group(0)
    path_text = ref.rsplit(":", 1)[0]
    candidates = [
        p for p in root.rglob(Path(path_text).name) if p.as_posix().endswith(path_text)
    ]
    if not candidates:
        return [f"{where}: {ref}: file not found below {root}"]
    n_lines = len(
        candidates[0].read_text(encoding="utf-8", errors="replace").splitlines()
    )
    last = int(match.group(2) or match.group(1))
    if int(match.group(1)) < 1 or last > n_lines or last < int(match.group(1)):
        return [f"{where}: {ref}: line outside the file ({n_lines} lines)"]
    return []


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("doc", type=Path)
    ap.add_argument("--pattern", default=DEFAULT_PATTERN)
    ap.add_argument("--source-root", type=Path)
    args = ap.parse_args(argv)
    try:
        text = args.doc.read_text(encoding="utf-8")
        re.compile(args.pattern)
    except (OSError, re.error) as e:
        print(f"check_doc_refs: {e}", file=sys.stderr)
        return 2
    problems, rows = check(text, str(args.doc), args.pattern, args.source_root)
    if rows == 0 and not problems:
        print(f"check_doc_refs: {args.doc}: no constant table found", file=sys.stderr)
        return 2
    for p in problems:
        print(p, file=sys.stderr)
    if problems:
        return 1
    print(f"check_doc_refs: {rows} constant rows, all referenced")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
