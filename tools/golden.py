#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Golden-test support tool of the container chapter (chapter 08 §8.10, WI-1.236). Only `coverage` exists.

    python3 -I tools/golden.py coverage --features <FileFormatConformance>/data/file_features \\
        [--registry build/box_registry.json] [--min 95] [--list-uncovered]
    python3 -I tools/golden.py check-maps          # every tools/oracle_maps/*.json value is a decoder field name

`coverage` answers: of the box types the MPEG FileFormatConformance corpus exercises, how many does the container
module decode? The corpus side is the set of `@Type` attributes in the `*_gpac.json` files (MP4Box -diso dumps)
under `data/file_features/` (the plain `*.json` files there describe features, not boxes). The OVT side is the box
registry (`core/src/container/isobmff/box_registry.gen.cpp`) plus the `OVT_BOX_DECODER(` registrations of the hand
decoders. A type is covered when
  * a hand decoder is registered for its fourcc, or
  * the registry row is a Container, ContainerWithPrefix or Opaque box (the walker handles it without a decoder,
    §8.2.10), or
  * a wildcard decoder (`stsd/*`, `iref/*`, `ilst/*`, `grpl/*`, `wave/*`) is registered for a parent under which the
    corpus shows the type (the decoder reads any child, so the registry need not list it).

`--registry` names the JSON this tool reads. When the file does not exist it is built from the sources and written
there (default `build/box_registry.json`), so no C++ build is needed. Shape:
    {"boxes": {"<fourcc>": {"kind": "Leaf", "parents": ["moov"], "hand_decoder": true}},
     "wildcard_parents": ["stsd", ...], "emitted_fields": ["track_ID", ...]}

Exit status: 0 when coverage >= --min, 1 below it, 2 on a usage or input error. Standard library only; run it
with `python3 -I`.
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
ISOBMFF = ROOT / "core" / "src" / "container" / "isobmff"
REGISTRY_CPP = ISOBMFF / "box_registry.gen.cpp"
MAPS_DIR = ROOT / "tools" / "oracle_maps"
DEFAULT_REGISTRY = ROOT / "build" / "box_registry.json"
DEFAULT_MIN = 95.0

STR = r'"((?:[^"\\]|\\.)*)"'
ROW_RE = re.compile(
    r"\{"
    + STR
    + r","
    + STR
    + r",BoxKind::(\w+),(?:true|false),0x[0-9A-Fa-f]+,0x[0-9A-Fa-f]+,(?:true|false),"
    + STR
    + r","
    + STR
    + r","
    + STR
    + r","
)
DECODER_RE = re.compile(r'OVT_BOX_DECODER\(\s*"([^"]*)"')
FIELD_LITERAL_RE = re.compile(r'"([A-Za-z_][A-Za-z0-9_]*)"')
# Types that MP4Box prints for data it could not parse as a box; they are not box types.
GPAC_PSEUDO_TYPES = {"!mof", "!mov", "!six", "!ssx"}
NO_DECODER_KINDS = {"Container", "ContainerWithPrefix", "Opaque"}


class ToolError(Exception):
    pass


def unescape_octal(s: str) -> str:
    """`\\251nam` (the C++ spelling of a Latin-1 fourcc) to the string with that byte."""
    return re.sub(r"\\([0-7]{3})", lambda m: chr(int(m.group(1), 8)), s)


def gpac_fourcc(t: str) -> str:
    """MP4Box writes the byte 0xA9 of a fourcc as the text `A9` (`A9too` is `\\xa9too`)."""
    if t.startswith("A9") and len(t) == 5:
        return "\xa9" + t[2:]
    return t


# ---------------------------------------------------------------------------------------------------------------
# registry


def hand_decoders(isobmff: Path = ISOBMFF) -> list[str]:
    found = []
    for path in sorted(isobmff.rglob("*.cpp")):
        for m in DECODER_RE.finditer(path.read_text("utf-8")):
            found.append(unescape_octal(m.group(1)))
    return found


def emitted_fields(isobmff: Path = ISOBMFF) -> list[str]:
    """Every identifier-shaped string literal of the decoder sources: the superset of the field names they emit."""
    names: set[str] = set()
    for path in sorted((isobmff / "decoders").rglob("*.cpp")):
        names.update(FIELD_LITERAL_RE.findall(path.read_text("utf-8")))
    return sorted(names)


def build_registry(isobmff: Path = ISOBMFF, registry_cpp: Path = REGISTRY_CPP) -> dict:
    try:
        text = registry_cpp.read_text("utf-8")
    except OSError as e:
        raise ToolError(f"cannot read {registry_cpp}: {e}") from e
    decoders = hand_decoders(isobmff)
    plain = {d for d in decoders if not d.endswith("/*")}
    boxes: dict[str, dict] = {}
    for m in ROW_RE.finditer(text):
        fourcc = unescape_octal(m.group(1))
        parents = [p for p in m.group(6).split(",") if p]
        boxes[fourcc] = {"kind": m.group(3), "parents": parents, "hand_decoder": fourcc in plain}
    if not boxes:
        raise ToolError(f"no registry rows found in {registry_cpp}")
    return {
        "boxes": dict(sorted(boxes.items())),
        "wildcard_parents": sorted({d[:-2] for d in decoders if d.endswith("/*")}),
        "emitted_fields": emitted_fields(isobmff),
    }


def load_registry(path: Path) -> dict:
    if path.exists():
        try:
            reg = json.loads(path.read_text("utf-8"))
        except (OSError, ValueError) as e:
            raise ToolError(f"cannot read registry {path}: {e}") from e
        if "boxes" not in reg:
            raise ToolError(f"{path} is not a box registry (no `boxes` key)")
        return reg
    reg = build_registry()
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(reg, indent=1, sort_keys=True) + "\n", "utf-8")
    print(f"note: {path} did not exist; built it from the sources", file=sys.stderr)
    return reg


# ---------------------------------------------------------------------------------------------------------------
# corpus


class Seen:
    """Where a box type occurs in the corpus: the files and the parent types."""

    def __init__(self) -> None:
        self.files: set[str] = set()
        self.parents: set[str] = set()


def collect_types(node, out: dict[str, Seen], origin: str, parent: str = "") -> None:
    if isinstance(node, dict):
        t = node.get("@Type")
        if isinstance(t, str):
            t = gpac_fourcc(t)
            seen = out.setdefault(t, Seen())
            seen.files.add(origin)
            seen.parents.add(parent)
            parent = t
        for v in node.values():
            collect_types(v, out, origin, parent)
    elif isinstance(node, list):
        for v in node:
            collect_types(v, out, origin, parent)


def corpus_types(features: Path) -> tuple[dict[str, Seen], int]:
    """(box type -> where it occurs, number of files read) from the `*_gpac.json` dumps under `features`."""
    files = sorted(features.rglob("*_gpac.json"))
    if not files:
        raise ToolError(f"no *_gpac.json files under {features}")
    types: dict[str, Seen] = {}
    for p in files:
        try:
            doc = json.loads(p.read_text("utf-8"))
        except (OSError, ValueError) as e:
            raise ToolError(f"cannot read {p}: {e}") from e
        collect_types(doc, types, p.relative_to(features).as_posix())
    for t in GPAC_PSEUDO_TYPES:
        types.pop(t, None)
    return types, len(files)


def is_covered(fourcc: str, seen: Seen, reg: dict) -> bool:
    row = reg["boxes"].get(fourcc)
    if row and (row.get("hand_decoder") or row.get("kind") in NO_DECODER_KINDS):
        return True
    # A wildcard decoder (`stsd/*`) decodes every child of its parent, whether or not the registry names it.
    return bool(seen.parents & set(reg.get("wildcard_parents", [])))


def cmd_coverage(args) -> int:
    reg = load_registry(Path(args.registry))
    types, nfiles = corpus_types(Path(args.features))
    ok = {t for t, s in types.items() if is_covered(t, s, reg)}
    missing = sorted(set(types) - ok)
    # WI-1.236 AT1 (ruled in #1109): "boxes exercised by the corpus" are (box type, file) pairs, so a type that 70 files
    # exercise weighs 70 times; the distinct-type figure is printed beside it and `--metric types` gates on it.
    pairs = sum(len(s.files) for s in types.values())
    pairs_ok = sum(len(types[t].files) for t in ok)
    by_files = 100.0 * pairs_ok / pairs
    by_types = 100.0 * len(ok) / len(types)
    print(f"files read: {nfiles}")
    print(f"distinct box types exercised: {len(types)}, decoded: {len(ok)} ({by_types:.1f} %)")
    print(f"(box type, file) pairs exercised: {pairs}, decoded: {pairs_ok} ({by_files:.1f} %)")
    pct = by_files if args.metric == "files" else by_types
    print(f"hand-decoder coverage ({args.metric}): {pct:.1f} % (minimum {args.min:.1f} %)")
    if missing and (args.list_uncovered or pct < args.min):
        print("uncovered box types (files exercising each):")
        for t in missing:
            files = sorted(types[t].files)
            extra = f" (+{len(files) - 1} more)" if len(files) > 1 else ""
            print(f"  {t!r}: {files[0]}{extra}")
    return 0 if pct >= args.min else 1


# ---------------------------------------------------------------------------------------------------------------
# field maps


def load_maps(maps_dir: Path = MAPS_DIR) -> dict[str, dict]:
    maps = {}
    for p in sorted(maps_dir.glob("*.json")):
        doc = json.loads(p.read_text("utf-8"))
        if not isinstance(doc, dict) or not all(isinstance(k, str) and isinstance(v, str) for k, v in doc.items()):
            raise ToolError(f'{p}: shape must be {{"<oracle name>": "<ISO syntax name>"}}')
        maps[p.name] = doc
    return maps


def unknown_map_values(maps: dict[str, dict], fields: set[str]) -> list[tuple[str, str, str]]:
    return [(f, k, v) for f, m in maps.items() for k, v in m.items() if v not in fields]


def cmd_check_maps(args) -> int:
    reg = load_registry(Path(args.registry))
    bad = unknown_map_values(load_maps(), set(reg["emitted_fields"]))
    for f, k, v in bad:
        print(f"{f}: {k!r} maps to {v!r}, which no hand decoder emits")
    print(f"{len(bad)} unknown field names")
    return 1 if bad else 0


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    c = sub.add_parser("coverage", help="hand-decoder coverage of the FileFormatConformance box types")
    c.add_argument("--features", required=True, help="FileFormatConformance data/file_features directory")
    c.add_argument("--registry", default=str(DEFAULT_REGISTRY))
    c.add_argument("--min", type=float, default=DEFAULT_MIN, help="minimum coverage in percent")
    c.add_argument(
        "--metric",
        choices=("files", "types"),
        default="files",
        help="gate on (type, file) pairs (default) or on distinct box types",
    )
    c.add_argument("--list-uncovered", action="store_true")
    m = sub.add_parser("check-maps", help="check tools/oracle_maps/*.json against the decoder field names")
    m.add_argument("--registry", default=str(DEFAULT_REGISTRY))
    args = ap.parse_args(argv)
    try:
        return cmd_coverage(args) if args.cmd == "coverage" else cmd_check_maps(args)
    except ToolError as e:
        print(f"error: {e}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
