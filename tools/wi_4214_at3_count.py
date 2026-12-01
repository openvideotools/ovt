#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""WI-4.214 AT3 box-coverage count (spec 08 WI-4.214 AT3, #954).

usage: wi_4214_at3_count.py <repo-root> <probe.json>...   (each file: `ovt probe X --format json` output)

Denominator: walked boxes whose registry kind is Leaf or ContainerWithPrefix (box_registry.gen.cpp), plus unknown
fourccs (no registry row, counted as undecoded). Container/Opaque boxes and the zero-type `wave` terminator are left
out. Numerator: counted boxes whose node carries decoded `fields`.
"""

import json
import re
import sys
from pathlib import Path

root = sys.argv[1]
src = Path(f"{root}/core/src/container/isobmff/box_registry.gen.cpp").read_text(
    encoding="utf-8"
)
kinds: dict[str, set[str]] = {}  # fourcc -> kinds over all context rows
for m in re.finditer(r'\{"((?:[^"\\]|\\.)*)","[^"]*",BoxKind::(\w+)', src):
    kinds.setdefault(m.group(1), set()).add(m.group(2))
COUNTED = {"Leaf", "ContainerWithPrefix"}
total = decoded = unknown = 0


def walk(n):
    global total, decoded, unknown
    if isinstance(n, dict):
        if "fourcc" in n:
            cc = n["fourcc"]
            if cc not in ("\x00\x00\x00\x00", "\\x00\\x00\\x00\\x00", "") and not set(
                kinds.get(cc, {"?"})
            ).isdisjoint(COUNTED | {"?"}):
                total += 1
                unknown += cc not in kinds
                decoded += bool(n.get("fields"))
        for v in n.values():
            walk(v)
    elif isinstance(n, list):
        for v in n:
            walk(v)


for p in sys.argv[2:]:
    walk(json.loads(Path(p).read_text(encoding="utf-8"))["result"]["root"])
print(
    json.dumps(
        {
            "total": total,
            "decoded": decoded,
            "unknown_fourcc": unknown,
            "percent": round(100 * decoded / total, 2) if total else None,
        }
    )
)
