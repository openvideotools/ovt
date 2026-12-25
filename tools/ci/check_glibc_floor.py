#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Fail when a shared object calls a glibc function that the manylinux_2_28 wheel image does not have.

    check_glibc_floor.py [--floor 2.28] [--allow FILE] FILE...

The Linux wheels build on glibc 2.28 (manylinux_2_28); build-linux-x64 builds on a newer glibc. A call to a function
that only exists from a later glibc (posix_spawn_file_actions_addchdir_np, 2.29, broke main's wheels build in #1400)
links fine here and fails only in the wheel job, which pull requests touching core/src do not run.

A plain version limit does not work on this runner: ordinary calls bind to the newest version of a symbol
(pthread_create@GLIBC_2.34 here, pthread_create@GLIBC_2.2.5 in the wheel image). So for every symbol a FILE imports
with a GLIBC_ version above the floor, this looks the name up in the runner's own glibc libraries: if they also export
it at a version at or below the floor, the old image has it too and the import is fine. Only a name that glibc first
exported after the floor is reported. Those are the calls the wheel build cannot link.

--allow names reviewed exceptions, one symbol per line (`#` comments), for example a function that a dependency only
calls after its own configure check. Exit 0 clean, 1 findings, 2 usage or tool errors. Needs binutils' objdump. Run with
`python -I`; the standard library only.
"""

from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path

# The glibc libraries whose exports count. Since 2.34 most of libpthread, libdl and librt live in libc.so.6, but their
# old versions are still exported there; the separate files are read too where they exist.
GLIBC_LIBS = (
    "libc.so.6",
    "libm.so.6",
    "libpthread.so.0",
    "libdl.so.2",
    "librt.so.1",
    "libresolv.so.2",
    "libutil.so.1",
    "ld-linux-x86-64.so.2",
    "ld-linux-aarch64.so.1",
)
LIB_DIRS = ("/lib/x86_64-linux-gnu", "/usr/lib/x86_64-linux-gnu", "/lib/aarch64-linux-gnu", "/lib64", "/lib")

_VER = re.compile(r"^\(?GLIBC_(\d+(?:\.\d+)+)\)?$")


class ToolError(Exception):
    pass


def version(text: str) -> tuple[int, ...]:
    return tuple(int(p) for p in text.split("."))


def dynamic_symbols(path: Path) -> list[tuple[bool, tuple[int, ...], str]]:
    """(undefined, glibc version, name) for every GLIBC_-versioned entry of the dynamic symbol table."""
    try:
        out = subprocess.run(["objdump", "-T", str(path)], capture_output=True, text=True, check=False, timeout=120)
    except (OSError, subprocess.TimeoutExpired) as e:
        raise ToolError(f"objdump -T {path}: {e}") from e
    if out.returncode != 0:
        raise ToolError(f"objdump -T {path}: {out.stderr.strip()}")
    syms = []
    for line in out.stdout.splitlines():
        fields = line.split()
        if len(fields) < 4:
            continue
        for i, f in enumerate(fields):
            m = _VER.match(f)
            if m and i + 1 < len(fields):
                syms.append(("*UND*" in fields, version(m.group(1)), fields[-1]))
                break
    return syms


def glibc_exports(lib_dirs: tuple[str, ...] = LIB_DIRS) -> dict[str, tuple[int, ...]]:
    """Name -> the oldest GLIBC_ version at which the runner's glibc exports it."""
    oldest: dict[str, tuple[int, ...]] = {}
    seen = set()
    for name in GLIBC_LIBS:
        for d in lib_dirs:
            p = Path(d) / name
            if not p.exists():
                continue
            real = p.resolve()
            if real in seen:
                break
            seen.add(real)
            for undefined, ver, sym in dynamic_symbols(p):
                if not undefined and (sym not in oldest or ver < oldest[sym]):
                    oldest[sym] = ver
            break
    if "malloc" not in oldest:
        raise ToolError("found no glibc exports (libc.so.6 not in " + ", ".join(lib_dirs) + ")")
    return oldest


def findings(files: list[Path], floor: tuple[int, ...], allow: set[str],
             exports: dict[str, tuple[int, ...]]) -> list[str]:  # fmt: skip
    out = []
    for f in files:
        for undefined, ver, sym in dynamic_symbols(f):
            if not undefined or ver <= floor or sym in allow:
                continue
            first = exports.get(sym)
            if first is not None and first <= floor:
                continue  # the old image has it under an older version
            since = ".".join(map(str, first or ver))
            out.append(f"{f}: {sym}@GLIBC_{'.'.join(map(str, ver))} (in glibc only since {since})")
    return out


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--floor", default="2.28")
    ap.add_argument("--allow", type=Path)
    ap.add_argument("files", nargs="+", type=Path)
    args = ap.parse_args(argv)
    floor = version(args.floor)
    allow: set[str] = set()
    try:
        if args.allow:
            for line in args.allow.read_text().splitlines():
                line = line.split("#", 1)[0].strip()
                if line:
                    allow.add(line)
        exports = glibc_exports()
        found = findings(args.files, floor, allow, exports)
    except (ToolError, OSError, ValueError) as e:
        print(f"check_glibc_floor: {e}", file=sys.stderr)
        return 2
    print(f"check_glibc_floor: {len(args.files)} files against glibc {args.floor} ({len(exports)} glibc symbols known)")
    for line in found:
        print(f"::error::{line}")
    if found:
        print(
            f"check_glibc_floor: {len(found)} call(s) to glibc functions newer than {args.floor}, which the "
            "manylinux_2_28 wheel build cannot link. Use an older equivalent (or guard the call with a configure "
            "check), or, after review, list the symbol in the --allow file with the reason.",
            file=sys.stderr,
        )
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
