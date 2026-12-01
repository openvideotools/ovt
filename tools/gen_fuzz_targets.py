#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Generate the per-box ISOBMFF decoder fuzz targets core/tests/fuzz/gen/fuzz_box_<name>.cpp (chapter 08 §8.9.4, WI-1.238).

    python3 -I tools/gen_fuzz_targets.py            # rewrite core/tests/fuzz/gen/ from the committed inputs
    python3 -I tools/gen_fuzz_targets.py --check    # exit 1 when gen/ differs or a decoder has no case row
    python3 -I tools/gen_fuzz_targets.py --list     # one line per target: name, fourcc, ancestors

Inputs: every `OVT_BOX_DECODER("<fourcc>", "<pattern>", fn)` registration under core/src/container/isobmff/decoders/,
and the rows of core/tests/fuzz/fuzz_box_cases.inc (fourcc, innermost ancestor, FullBox, outer ancestor), which also feed
the multiplexed target fuzz_isobmff_box_decoders. A registration without a row is an error (--check and write mode
alike): a decoder WI adds its rows to the .inc, then runs this script. A `<parent>/*` registration (every child of
`parent`) needs a row whose parent is that box.

One target per row. The name is the fourcc in lower case with the non-alphanumeric characters dropped; a name used by
more than one row, or by two fourccs differing only in case, gets `_<parent>` appended (case-insensitive file systems).
CMake (core/tests/fuzz/CMakeLists.txt) globs gen/*.cpp and registers each file with ovt_add_fuzz_target as
`box_<name>`, seeds in corpus/box_<name>/ (tools/extract_box_payloads.py), only with OVT_FUZZ_PER_BOX=ON.
Ruled in #880: the file names, the opt-in build and `corpus/` instead of `seeds/`.

Deterministic; standard library only.
"""

from __future__ import annotations

import argparse
import re
import sys
import textwrap
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DECODERS = ROOT / "core/src/container/isobmff/decoders"
CASES = ROOT / "core/tests/fuzz/fuzz_box_cases.inc"
GEN = ROOT / "core/tests/fuzz/gen"

REGISTRATION = re.compile(
    r'^OVT_BOX_DECODER\(\s*"((?:[^"\\]|\\.)*)"\s*,\s*"((?:[^"\\]|\\.)*)"\s*,\s*&?(\w+)\s*\)',
    re.MULTILINE,
)
ROW = re.compile(r'\{\s*"([^"]*)"\s*,\s*"([^"]*)"\s*,\s*(true|false)\s*(?:,\s*"([^"]*)"\s*)?\}')


class Case:
    def __init__(self, index: int, fourcc: str, parent: str, fullbox: bool, outer: str):
        self.index, self.fourcc, self.parent, self.fullbox, self.outer = (
            index,
            fourcc,
            parent,
            fullbox,
            outer,
        )
        self.name = ""  # set by assign_names()

    def chain(self) -> str:
        return "/".join(x for x in (self.outer, self.parent) if x)


def unescape_octal(s: str) -> str:
    """`\\251nam` (the source spelling of the Latin-1 fourcc `\xa9nam`) to the string with that character."""
    return re.sub(r"\\([0-7]{3})", lambda m: chr(int(m.group(1), 8)), s)


def read_cases(path: Path = CASES) -> list[Case]:
    text = re.sub(r"//[^\n]*", "", path.read_text(encoding="utf-8"))
    cases = [
        Case(i, unescape_octal(m[0]), unescape_octal(m[1]), m[2] == "true", unescape_octal(m[3] or ""))
        for i, m in enumerate(ROW.findall(text))
    ]
    assign_names(cases)
    return cases


def stem(fourcc: str) -> str:
    return re.sub(r"[^0-9a-z]", "", fourcc.lower())


def assign_names(cases: list[Case]) -> None:
    count: dict[str, int] = {}
    for c in cases:
        count[stem(c.fourcc)] = count.get(stem(c.fourcc), 0) + 1
    seen: set[str] = set()
    for c in cases:
        base = stem(c.fourcc)
        c.name = base if count[base] == 1 else f"{base}_{stem(c.parent) or 'top'}"
        if not c.name or c.name in seen:
            raise SystemExit(
                f"gen_fuzz_targets: cannot name case {c.index} ({c.fourcc!r} in {c.parent!r}): {c.name!r} is taken"
            )
        seen.add(c.name)
    # Two fourccs that differ only in case (e.g. `uriI` and `urii`) would share a stem and have been suffixed above;
    # a stem that is the lower-case twin of another row's suffixed name is caught by `seen`.


def read_registrations() -> list[tuple[str, str, str, str]]:
    out = []
    for p in sorted(DECODERS.glob("*.cpp")):
        for m in REGISTRATION.finditer(p.read_text(encoding="utf-8")):
            out.append((unescape_octal(m[1]), m[2], m[3], p.name))
    return out


def uncovered(cases: list[Case], regs: list[tuple[str, str, str, str]]) -> list[str]:
    problems = []
    for fourcc, pattern, fn, file in regs:
        literals = [s for s in pattern.split("/") if s != "*"]
        if fourcc.endswith("/*"):
            ok = any(c.parent == fourcc[:-2] for c in cases)
        elif fourcc.startswith("uuid:"):
            ok = True  # uuid boxes have no fourcc case; a row would need the usertype (none registered yet)
        else:
            ok = any(c.fourcc == fourcc and (not literals or c.parent == literals[-1]) for c in cases)
        if not ok:
            problems.append(f'{file}: OVT_BOX_DECODER("{fourcc}", "{pattern}", {fn}) has no row in fuzz_box_cases.inc')
    return problems


def c_string(s: str) -> str:
    out = []
    for ch in s:
        if ch in '"\\':
            out.append("\\" + ch)
        elif 0x20 <= ord(ch) < 0x7F:
            out.append(ch)
        else:
            out.append(f"\\{ord(ch):03o}")  # `\251`: Latin-1 fourcc characters such as the copyright sign
    return '"' + "".join(out) + '"'


def render(c: Case) -> str:
    full = "true" if c.fullbox else "false"
    row = ", ".join((c_string(c.fourcc), c_string(c.parent), full, c_string(c.outer)))
    where = f"under `{c.chain()}`" if c.chain() else "at top level"
    # Greedy wrap at 120 columns, what clang-format does to the comment, so the file is format-clean as generated.
    blurb = textwrap.fill(
        f"Fuzz target of the hand decoder of box `{c.fourcc}` {where} (chapter 08 §8.9.4, WI-1.238). Input layout and "
        "invariants: fuzz_box_decoder.h (version, flags[3], context bits, payload).",
        width=120,
        initial_indent="// ",
        subsequent_indent="// ",
        break_long_words=False,
        break_on_hyphens=False,
    )
    return f"""// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// GENERATED by tools/gen_fuzz_targets.py from row {c.index} of core/tests/fuzz/fuzz_box_cases.inc: do not edit.
{blurb}

#include <cstddef>
#include <cstdint>

#include "../fuzz_box_decoder.h"

namespace {{
constexpr ovt::fuzz::box::Case kCase{{{row}}};
}}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {{
  return ovt::fuzz::box::run_case(kCase, data, size);
}}
"""


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument(
        "--check",
        action="store_true",
        help="exit 1 when gen/ is stale or a decoder has no row",
    )
    ap.add_argument("--list", action="store_true", help="print one line per target")
    args = ap.parse_args()

    cases = read_cases()
    problems = uncovered(cases, read_registrations())
    if args.list:
        for c in cases:
            print(f"box_{c.name}\t{c.fourcc}\t{c.chain()}")
        return 0
    wanted = {f"fuzz_box_{c.name}.cpp": render(c) for c in cases}
    have = {p.name: p.read_text(encoding="utf-8") for p in sorted(GEN.glob("*.cpp"))} if GEN.is_dir() else {}
    stale = sorted(n for n in wanted if have.get(n) != wanted[n]) + sorted(n for n in have if n not in wanted)
    if args.check:
        for p in problems:
            print(p, file=sys.stderr)
        for n in stale:
            print(
                f"gen_fuzz_targets: core/tests/fuzz/gen/{n} is stale; run tools/gen_fuzz_targets.py",
                file=sys.stderr,
            )
        return 1 if problems or stale else 0
    if problems:
        for p in problems:
            print(p, file=sys.stderr)
        return 1
    GEN.mkdir(parents=True, exist_ok=True)
    for n in stale:
        if n in wanted:
            (GEN / n).write_text(wanted[n], encoding="utf-8")
        else:
            (GEN / n).unlink()
    print(f"gen_fuzz_targets: {len(wanted)} targets, {len(stale)} written or removed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
