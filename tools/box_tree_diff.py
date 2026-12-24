#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""``ovt probe`` -> ``box-tree`` / ``sample-table`` for the ``golden_isobmff_*`` tests (chapter 14 §14.4.6-§14.4.9,
chapter 8 §8.9.2; WI-1.571).

    box_tree_diff.py boxes   --oracle O --golden G [--id ID] [--known K] [--strict-fields]
                             -- ovt probe <in> --format json --expand all
    box_tree_diff.py samples --golden G -- ovt probe <in> --format json --samples

The command after ``--`` is run and its JSON envelope (chapter 12 §12.2.2) is turned into the canonical family of
§14.4.0, printed on stdout for ``ovt_golden_run``'s comparison with ``G``.

``boxes`` (``box-tree``): every ``BoxNode`` of ``result.root`` in file order becomes ``{path, offset, size,
header_length, fields}``; the path follows the oracle normalisers' rule (``canon.box_paths``: a 1-based ``[n]``
only when the parent has several boxes of that fourcc). ``fields`` is the field tree the way the normalisers write
it (§8.9.2 rule 3): a group whose children are all ``<name>[<i>]`` is an array, any other group an object, a leaf its
value (``UInt``/``Bool``/``Enum`` the unsigned value, ``Int`` and ``Fixed`` the raw signed integer, ``String`` the
text, ``Bytes`` lowercase hex); ``*.derived`` fields are OVT's own interpretation and are left out. The output is
then aligned to the golden ``G`` of oracle ``O`` under the chapter 8 §8.9.2 rules:

* Rule 1 (tree set): the box list is compared as a whole, so a box OVT lists and the oracle does not (or the other
  way round) fails, except where ``KNOWN_DIFFS.md`` (``--known``, default next to ``G``) explains it. Its oracle rows
  (``| id | kind | path | reason |``, WI-0.564) apply as follows: ``missing-in:O`` drops OVT's box when comparing
  with ``O``; ``only-in:O`` drops OVT's box when comparing with any other oracle. It does not excuse OVT: a golden
  box OVT does not list fails unless an OVT row (below) with field ``box`` documents it.
* Rules 2-3 (offsets, fields): ``offset``, ``size`` and ``header_length`` are printed only where the golden has
  them; a field is compared where both the golden and OVT have it (§8.9.2 rule 3: "for every field name present in
  an oracle's normalised output and in OVT's fields", §14.4.7 "the intersection"): a golden field OVT does not
  decode is echoed and counted on stderr; ``--strict-fields`` prints ``"<missing in ovt>"`` instead, to find
  field-map gaps (step 2 of WI-1.571: the maps change, OVT's names do not). Array lengths are always compared.
* OVT rows (``| oracle | id | path | field | reason |``, the second table of ``KNOWN_DIFFS.md``): a documented
  difference between OVT and one oracle, suppressed per ``(oracle, path, field)`` (§8.9.2); ``field`` is
  ``offset``, ``size``, ``header_length``, ``fields.<name>`` or ``box`` (the golden box is copied and listed on
  stderr); the golden value is echoed. A row counts as used only where the values differ. A row that suppresses
  nothing in a run is reported on stderr and fails the run, so the table cannot rot.

``samples`` (``sample-table``): the command is run once with ``--tracks`` to list the tracks and once per track
with ``--track <i>``; every ``SampleTable`` row becomes ``{i, dts, cts: dts + cts_offset, size, offset, sync}``
(raw media times, no edit list, as ``MP4Box -dts``), the tracks in ``trak`` order as MP4Box dumps them. When the golden has a
``track`` key the rows carry ``track_ID`` there, and tracks the golden prints no row for are left out (MP4Box prints
nothing for a track with no samples).

Exit: 0 printed, 1 a stale OVT row, 2 usage, 3 the command failed or printed no JSON.
"""

from __future__ import annotations

import argparse
import fnmatch
import json
import subprocess
import sys
from pathlib import Path
from typing import Any

REPO = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPO / "tests" / "oracles" / "normalize"))
import canon  # noqa: E402

MISSING = "<missing in ovt>"
EXIT_STALE = 1
EXIT_USAGE = 2
EXIT_INPUT = 3
BOX_KEYS = ("offset", "size", "header_length")


class InputError(Exception):
    pass


# -- ovt probe JSON ------------------------------------------------------------------------------------------


def run_json(cmd: list[str]) -> dict[str, Any]:
    proc = subprocess.run(cmd, capture_output=True, text=True, check=False)
    if proc.returncode != 0:
        raise InputError(f"{' '.join(cmd)} exited {proc.returncode}: {proc.stderr.strip()[:500]}")
    try:
        doc = json.loads(proc.stdout)
    except json.JSONDecodeError as exc:
        raise InputError(f"{' '.join(cmd)}: not JSON ({exc})") from exc
    if not isinstance(doc, dict) or not isinstance(doc.get("result"), dict):
        raise InputError(f"{' '.join(cmd)}: no result object")
    return doc["result"]


def leaf_value(field: dict[str, Any]) -> Any:
    kind = field.get("kind")
    if kind == "Bytes":
        return str(field.get("bytes", "")).lower()
    if kind == "String":
        return field.get("svalue", "")
    if kind in ("Int", "Fixed"):
        return field.get("ivalue", 0)
    return field.get("uvalue", 0)


def field_json(field: dict[str, Any]) -> Any:
    children = field.get("children") or []
    return children_json(children) if children else leaf_value(field)


def children_json(children: list[dict[str, Any]]) -> Any:
    kept = [c for c in children if not str(c.get("name", "")).endswith(".derived")]
    if kept and all(str(c.get("name", "")).endswith("]") for c in kept):
        return [field_json(c) for c in kept]
    out: dict[str, Any] = {}
    for c in kept:
        out.setdefault(str(c.get("name", "")), field_json(c))  # a repeated name (reserved) keeps the first
    return out


def ovt_boxes(result: dict[str, Any]) -> list[dict[str, Any]]:
    flat: list[tuple[int, str, dict[str, Any]]] = []

    def walk(nodes: list[dict[str, Any]], depth: int) -> None:
        for node in nodes:
            span = node.get("file_span") or {}
            record: dict[str, Any] = {
                "offset": int(span.get("offset", 0)),
                "size": int(span.get("length", 0)),
                "header_length": int(node.get("header_length", 0)),
            }
            fields = children_json(node.get("fields") or [])
            if fields:
                record["fields"] = fields
            flat.append((depth, str(node.get("fourcc", "")), record))
            walk(node.get("children") or [], depth + 1)

    walk(result.get("root") or [], 0)
    return canon.box_paths(flat)


# -- KNOWN_DIFFS.md --------------------------------------------------------------------------------------------


def table_rows(path: Path, columns: int) -> list[list[str]]:
    rows: list[list[str]] = []
    if not path.exists():
        return rows
    for line in path.read_text(encoding="utf-8").splitlines():
        if not line.lstrip().startswith("|"):
            continue
        cells = [c.strip().strip("`") for c in line.strip().strip("|").split("|")]
        if len(cells) != columns or set(cells[0]) <= set("-: ") or cells[0] in ("id", "oracle"):
            continue
        rows.append(cells)
    return rows


def path_match(pattern: str, path: str) -> bool:
    return fnmatch.fnmatchcase(path, pattern)


class Rules:
    def __init__(self, known: Path, oracle: str, cid: str) -> None:
        self.drop: list[str] = []  # OVT boxes the oracle does not list
        for rid, kind, path, _ in table_rows(known, 4):
            if not fnmatch.fnmatchcase(cid, rid):
                continue
            # only-in:<this oracle> rows say nothing about OVT: a golden box OVT lacks fails unless an OVT row
            # (field `box`) below documents it
            if kind == f"missing-in:{oracle}" or (kind.startswith("only-in:") and kind != f"only-in:{oracle}"):
                self.drop.append(path)
        self.ovt = [r for r in table_rows(known, 5) if r[0] == oracle and fnmatch.fnmatchcase(cid, r[1])]
        self.used: set[int] = set()

    def suppressed(self, path: str, field: str, differs: bool) -> bool:
        """True when an OVT row covers this field. A row counts as used only where the values differ, so a row
        that no longer changes anything is reported as stale."""
        hit = False
        for n, (_, _, rpath, rfield, _) in enumerate(self.ovt):
            if path_match(rpath, path) and fnmatch.fnmatchcase(field, rfield):
                if differs:
                    self.used.add(n)
                hit = True
        return hit

    def copies_box(self, path: str) -> bool:
        """True when an OVT row with field `box` covers a golden box OVT does not list under @p path."""
        return self.suppressed(path, "box", True)

    def stale(self) -> list[str]:
        return [" | ".join(r[:4]) for n, r in enumerate(self.ovt) if n not in self.used]


# -- alignment -------------------------------------------------------------------------------------------------


class Counter:
    def __init__(self) -> None:
        self.echoed: list[str] = []
        self.no_fields: list[str] = []  # boxes OVT decodes fields of and the oracle prints none for
        self.copied: list[str] = []  # golden boxes OVT lacks, filled in by an OVT `box` row
        self.differ: list[str] = []  # named by box path, for the reader of a failed test


def align_fields(golden: Any, ovt: Any, where: str, rules: Rules, box: str, strict: bool, count: Counter) -> Any:
    """OVT's value spelled for the comparer: the intersection of object keys (§8.9.2 rule 3)."""
    if isinstance(golden, dict) and not golden and not where:
        return {}  # the oracle prints no fields for this box (QuickTime udta text atoms): nothing to compare
    if isinstance(golden, dict) and isinstance(ovt, dict):
        out: dict[str, Any] = {}
        for key, gval in golden.items():
            name = f"{where}.{key}" if where else key
            if rules.suppressed(box, f"fields.{name}", key not in ovt or ovt[key] != gval):
                out[key] = gval
            elif key in ovt:
                out[key] = align_fields(gval, ovt[key], name, rules, box, strict, count)
            elif strict:
                out[key] = MISSING
            else:
                count.echoed.append(f"{box} {name}")
                out[key] = gval
        for key, oval in ovt.items():
            out.setdefault(key, oval)
        return out
    if isinstance(golden, list) and isinstance(ovt, list) and len(golden) == len(ovt):
        return [
            align_fields(g, o, f"{where}[{i}]", rules, box, strict, count) for i, (g, o) in enumerate(zip(golden, ovt))
        ]
    if golden != ovt:
        count.differ.append(f"{box} fields.{where}: golden {json.dumps(golden)[:80]}, ovt {json.dumps(ovt)[:80]}")
    return ovt


def align_boxes(
    golden: list[dict[str, Any]], ovt: list[dict[str, Any]], rules: Rules, strict: bool
) -> tuple[list[dict[str, Any]], Counter]:
    count = Counter()
    golden_paths = {g["path"] for g in golden}
    # a KNOWN_DIFFS pattern may be wider than the oracle's gap (mp4? covers mp4a): drop only what the golden lacks
    by_path = {
        b["path"]: b for b in ovt if b["path"] in golden_paths or not any(path_match(p, b["path"]) for p in rules.drop)
    }
    out: list[dict[str, Any]] = []
    for g in golden:
        path = g["path"]
        o = by_path.get(path)
        if o is None:
            if rules.copies_box(path):
                count.copied.append(path)
                out.append({"offset": 0, "header_length": 0, "fields": {}, **g})
            else:
                count.differ.append(f"{path}: not in OVT's tree")
                out.append({"path": path, "offset": MISSING, "size": MISSING, "header_length": MISSING, "fields": {}})
            continue
        rec: dict[str, Any] = {"path": path}
        for key in BOX_KEYS:  # all three, for the family shape check; the comparer reads the golden's
            rec[key] = g[key] if key in g and rules.suppressed(path, key, o[key] != g[key]) else o[key]
            if key in g and rec[key] != g[key]:
                count.differ.append(f"{path} {key}: golden {g[key]}, ovt {o[key]}")
        if not g.get("fields") and o.get("fields") and not isinstance(o["fields"], dict):
            # the oracle prints no fields and OVT has an entry list (QuickTime udta text atoms such as ©swr):
            # nothing is compared, and the test says so
            count.no_fields.append(path)
        rec["fields"] = align_fields(g.get("fields", {}), o.get("fields", {}), "", rules, path, strict, count)
        out.append(rec)
    extra = [{**b, "fields": {}} for b in by_path.values() if b["path"] not in golden_paths]
    count.differ.extend(f"{b['path']}: not in the golden" for b in extra)
    out.extend(extra)
    return out, count


def cmd_boxes(args: argparse.Namespace) -> int:
    golden = canon.read_json(args.golden)
    known = Path(args.known) if args.known else Path(args.golden).parent / "KNOWN_DIFFS.md"
    cid = args.id or Path(args.golden).name.split(".", 1)[0]
    rules = Rules(known, args.oracle, cid)
    out, count = align_boxes(golden, ovt_boxes(run_json(args.command)), rules, args.strict_fields)
    sys.stdout.write(canon.dumps(out))
    if count.differ:
        print(f"OVT differs from {args.oracle} in {len(count.differ)} place(s):", file=sys.stderr)
        for line in count.differ[: args.limit]:
            print(f"  {line}", file=sys.stderr)
    if count.no_fields:
        print(f"{len(count.no_fields)} box(es) the oracle prints no fields for (fields not compared):", file=sys.stderr)
        for line in count.no_fields[: args.limit]:
            print(f"  {line}", file=sys.stderr)
    if count.copied:
        print(
            f"{len(count.copied)} golden box(es) OVT does not list, copied by a KNOWN_DIFFS `box` row:",
            file=sys.stderr,
        )
        for line in count.copied[: args.limit]:
            print(f"  {line}", file=sys.stderr)
    if count.echoed:
        print(
            f"{len(count.echoed)} golden field(s) OVT does not decode (not compared, §8.9.2 rule 3):", file=sys.stderr
        )
        for line in count.echoed[: args.limit]:
            print(f"  {line}", file=sys.stderr)
    stale = rules.stale()
    for line in stale:
        print(f"stale KNOWN_DIFFS OVT row (suppresses nothing): {line}", file=sys.stderr)
    return EXIT_STALE if stale else 0


# -- sample-table ----------------------------------------------------------------------------------------------


def cmd_samples(args: argparse.Namespace) -> int:
    golden = canon.read_json(args.golden)
    with_track = any("track" in r for r in golden)
    wanted = {r["track"] for r in golden if "track" in r}
    base = [a for a in args.command if a != "--samples"]
    tracks = (run_json([*base, "--tracks"]).get("tree") or {}).get("tracks") or []
    tables: list[tuple[int, dict[str, Any]]] = []
    for i in range(len(tracks)):
        result = run_json([*args.command, "--track", str(i)])
        for t in result.get("sample_tables") or []:
            tables.append((int(t.get("track_id", 0)), t))
    rows: list[dict[str, Any]] = []
    for track_id, t in tables:
        if with_track and track_id not in wanted:
            continue
        count = int(t.get("count", 0))
        col = {k: t.get(k) or [] for k in ("dts", "cts_offset", "size", "offset", "is_sync")}
        if any(len(v) != count for v in col.values()):
            raise InputError(f"track {track_id}: sample table columns do not have {count} rows")
        for i in range(count):
            row: dict[str, Any] = {
                "i": i,
                "dts": col["dts"][i],
                "cts": col["dts"][i] + col["cts_offset"][i],
                "size": col["size"][i],
                "offset": col["offset"][i],
                "sync": 1 if col["is_sync"][i] else 0,
            }
            if with_track:
                row["track"] = track_id
            rows.append(row)
        if not with_track:
            break  # a single-track golden: the first track with samples
    sys.stdout.write(canon.dumps(rows))
    return 0


def main(argv: list[str] | None = None) -> int:
    argv = list(sys.argv[1:] if argv is None else argv)
    if "--" not in argv:
        print("usage: box_tree_diff.py boxes|samples [options] -- <ovt probe command>", file=sys.stderr)
        return EXIT_USAGE
    split = argv.index("--")
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = parser.add_subparsers(dest="mode", required=True)
    b = sub.add_parser("boxes")
    b.add_argument("--oracle", required=True)
    b.add_argument("--golden", required=True)
    b.add_argument("--id")
    b.add_argument("--known")
    b.add_argument("--strict-fields", action="store_true")
    b.add_argument("--limit", type=int, default=40)
    s = sub.add_parser("samples")
    s.add_argument("--golden", required=True)
    args = parser.parse_args(argv[:split])
    args.command = argv[split + 1 :]
    if not args.command:
        print("box_tree_diff.py: no command after --", file=sys.stderr)
        return EXIT_USAGE
    try:
        return cmd_boxes(args) if args.mode == "boxes" else cmd_samples(args)
    except (InputError, canon.NormalizeError, OSError) as exc:
        print(f"box_tree_diff.py: {exc}", file=sys.stderr)
        return EXIT_INPUT


if __name__ == "__main__":
    sys.exit(main())
