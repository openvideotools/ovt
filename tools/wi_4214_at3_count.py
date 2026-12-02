#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""WI-4.214 AT3 box-coverage count (spec 08 WI-4.214 AT3, #954).

usage: wi_4214_at3_count.py <repo-root> <probe.json>...   (each file: `ovt probe X --format json` output)

Denominator: walked boxes whose registry kind is Leaf or ContainerWithPrefix (box_registry.gen.cpp), plus unknown
fourccs (no registry row, counted as undecoded). Container/Opaque boxes and the zero-type `wave` terminator are left
out. Numerator: counted boxes whose node carries decoded `fields`.
Also left out (#964): `ilst` item wrappers (children of `ilst`) and the `mp4a` placeholder inside `wave`. Every
undecoded counted node is listed by fourcc with its parent and the handler of its track in `leftovers`.
"""

import json
import re
import sys
from collections import Counter
from pathlib import Path
from typing import Any

root = sys.argv[1]
src = Path(f"{root}/core/src/container/isobmff/box_registry.gen.cpp").read_text(encoding="utf-8")
kinds: dict[str, set[str]] = {}  # fourcc -> kinds over all context rows
for m in re.finditer(r'\{"((?:[^"\\]|\\.)*)","[^"]*",BoxKind::(\w+)', src):
    kinds.setdefault(m.group(1), set()).add(m.group(2))
COUNTED = {"Leaf", "ContainerWithPrefix"}
TERMINATORS = ("\x00\x00\x00\x00", "\\x00\\x00\\x00\\x00", "")
total = decoded = unknown = 0
leftovers: Counter[str] = Counter()


def handler_of(node: dict[str, Any]) -> str | None:
    """The handler_type of a `trak`'s `hdlr` (searched in mdia), or None."""
    for mdia in node.get("children") or []:
        if mdia.get("fourcc") == "mdia":
            for hdlr in mdia.get("children") or []:
                if hdlr.get("fourcc") == "hdlr":
                    for f in hdlr.get("fields") or []:
                        if f.get("name") == "handler_type":
                            return str(f.get("svalue") or f.get("uvalue"))
    return None


def walk(n: dict[str, Any], parent: str, handler: str | None) -> None:
    global total, decoded, unknown
    cc = n.get("fourcc", "")
    if cc == "trak":
        handler = handler_of(n)
    counted = (
        cc not in TERMINATORS
        and parent != "ilst"
        and not (cc == "mp4a" and parent == "wave")
        and not set(kinds.get(cc, {"?"})).isdisjoint(COUNTED | {"?"})
    )
    if counted:
        total += 1
        unknown += cc not in kinds
        if n.get("fields"):
            decoded += 1
        else:
            leftovers[f"{cc} in {parent or '-'} (handler {handler or '-'})"] += 1
    for child in n.get("children") or []:
        walk(child, cc, handler)


for p in sys.argv[2:]:
    root = json.loads(Path(p).read_text(encoding="utf-8"))["result"]["root"]
    for top in root if isinstance(root, list) else [root]:  # `result.root` is the list of top-level boxes
        walk(top, "", None)
print(
    json.dumps(
        {
            "total": total,
            "decoded": decoded,
            "unknown_fourcc": unknown,
            "percent": round(100 * decoded / total, 2) if total else None,
            "leftovers": dict(leftovers.most_common()),
        },
        indent=1,
    )
)
