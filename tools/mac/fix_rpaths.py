#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Verify (and optionally repair) the dynamic-library references of a macOS .app bundle.

Chapter 13 §13.5.2, WI-0.060. Every Mach-O file inside the bundle may reference only `@rpath/` and `@executable_path/`
paths, `/usr/lib/` and `/System/` (`@loader_path` is allowed in LC_RPATH entries, which are checked separately, but
not as a reference: --fix rewrites Qt's `@loader_path/../../Frameworks/X.framework/...` to `@rpath/X.framework/...`).
Every `@rpath/` reference must resolve through the file's own LC_RPATH entries to a file that exists inside the bundle.

    fix_rpaths.py <OVT Studio.app> [--fix] [--qt-lib DIR] [--otool P] [--install-name-tool P]

--qt-lib DIR (with --fix) first copies into Contents/Frameworks every `X.framework` that a file of the bundle needs
through `@rpath/X.framework/...` and that is missing there, from DIR (Qt's lib directory), then repeats for the copied
frameworks. macdeployqt leaves such frameworks out in some cases (QtGraphs needs QtQuick3D, QtQuick3DRuntimeRender and
QtQuick3DUtils; the Mini run of 2026-12-25), and the check below would otherwise fail on them.

Without --fix the script only reports. Exit status: 0 clean, 1 violations remain, 2 usage or tool error.

--fix first (a) gives every library in Contents/Frameworks the install name @rpath/<path relative to Frameworks>,
(b) rewrites every reference to a library that lives in Contents/Frameworks (matched by file name, or by the
`X.framework/...` tail) to @rpath/..., and (c) replaces the LC_RPATH entries by the single one that reaches
Contents/Frameworks from the file's location, removing duplicate LC_RPATH entries one copy at a time. It then
verifies; a duplicate LC_RPATH is a problem too. `macdeployqt` does (a) to (c) for what it copies;
this covers what it misses, namely libraries that are only loaded through `dlopen` (the plugins in
Contents/PlugIns/ovt/) and our own build-tree libraries.

The tools are run through --otool / --install-name-tool so the tests can substitute fakes on Linux.
"""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path

ALLOWED_PREFIXES = ("@rpath/", "@executable_path/", "/usr/lib/", "/System/")
MACHO_MAGICS = {
    b"\xfe\xed\xfa\xce",
    b"\xfe\xed\xfa\xcf",
    b"\xce\xfa\xed\xfe",
    b"\xcf\xfa\xed\xfe",
    b"\xca\xfe\xba\xbe",  # fat; also Java classes, which do not occur in a bundle
    b"\xbe\xba\xfe\xca",
}


class ToolError(RuntimeError):
    pass


def is_macho(path: Path) -> bool:
    if path.is_symlink() or not path.is_file():
        return False
    try:
        with path.open("rb") as f:
            return f.read(4) in MACHO_MAGICS
    except OSError:
        return False


def find_machos(app: Path) -> list[Path]:
    found = []
    for root, dirs, files in os.walk(app):
        dirs.sort()
        for name in sorted(files):
            p = Path(root) / name
            if is_macho(p):
                found.append(p)
    return found


def run(cmd: list[str]) -> str:
    try:
        r = subprocess.run(cmd, capture_output=True, text=True, check=False)
    except OSError as e:
        raise ToolError(f"cannot run {cmd[0]}: {e}") from e
    if r.returncode != 0:
        raise ToolError(f"{' '.join(cmd)} failed ({r.returncode}): {r.stderr.strip()}")
    return r.stdout


def slices(out: str, path: Path) -> list[tuple[str | None, list[str]]]:
    """The blocks `otool` prints for `path`, one per architecture: (arch or None, lines without the header).

    For a universal file (Qt's frameworks and plugins, the lipo-merged universal2 bundle of WI-0.063) otool prints one
    block per architecture, each headed `<path> (architecture <arch>):`; a thin file has one block headed `<path>:`.
    """
    header = str(path)
    blocks: list[tuple[str | None, list[str]]] = []
    for line in out.splitlines():
        if line == f"{header}:":
            blocks.append((None, []))
        elif line.startswith(f"{header} (architecture ") and line.endswith("):"):
            blocks.append((line[len(header) + len(" (architecture ") : -2], []))
        elif blocks:
            blocks[-1][1].append(line)
    return blocks or [(None, out.splitlines())]


def parse_deps(lines: list[str]) -> list[str]:
    """`otool -L` lines: the install name of a library first (when it has one), then the dependencies."""
    deps = []
    for line in lines:
        line = line.strip()
        if line:
            # "<name> (compatibility version 1.0.0, current version 1.2.3)"
            deps.append(line.split(" (compatibility", 1)[0].strip())
    return deps


def parse_rpaths(lines: list[str]) -> list[str]:
    rpaths = []
    for i, line in enumerate(lines):
        if line.strip() == "cmd LC_RPATH":
            for follow in lines[i + 1 : i + 4]:
                follow = follow.strip()
                if follow.startswith("path "):
                    rpaths.append(follow[len("path ") :].rsplit(" (offset", 1)[0].strip())
                    break
    return rpaths


def deps_by_arch(otool: str, path: Path) -> list[tuple[str | None, list[str]]]:
    return [(arch, parse_deps(lines)) for arch, lines in slices(run([otool, "-L", str(path)]), path)]


def rpaths_by_arch(otool: str, path: Path) -> list[tuple[str | None, list[str]]]:
    return [(arch, parse_rpaths(lines)) for arch, lines in slices(run([otool, "-l", str(path)]), path)]


def has_install_name(otool: str, path: Path) -> bool:
    """Whether the file has an LC_ID_DYLIB (`otool -D` prints its install name under the header).

    Frameworks and dylibs do. Qt's plugins are MH_BUNDLE files without one, so the first line of their `otool -L` is
    already a dependency, not an install name."""
    for _, lines in slices(run([otool, "-D", str(path)]), path)[:1]:
        return any(line.strip() for line in lines)
    return False


def list_deps(otool: str, path: Path) -> list[str]:
    """The first slice's references; --fix acts on these (install_name_tool edits every slice alike). The
    verification checks every slice, so a slice that differs still fails."""
    return deps_by_arch(otool, path)[0][1]


def list_rpaths(otool: str, path: Path) -> list[str]:
    return rpaths_by_arch(otool, path)[0][1]


def expand(ref: str, file: Path, app: Path) -> Path:
    contents = app / "Contents"
    if ref == "@executable_path" or ref.startswith("@executable_path/"):
        return contents / "MacOS" / ref[len("@executable_path/") :]
    if ref == "@loader_path" or ref.startswith("@loader_path/"):
        return file.parent / ref[len("@loader_path/") :]
    return Path(ref)


def resolve_rpath_dep(dep: str, file: Path, app: Path, rpaths: list[str]) -> bool:
    tail = dep[len("@rpath/") :]
    for rp in rpaths:
        base = expand(rp, file, app) if rp.startswith("@") else Path(rp)
        if Path(os.path.normpath(base / tail)).exists():
            return True
    return False


def check_file(app: Path, file: Path, otool: str) -> list[str]:
    """Problems of every architecture slice. A problem that only some slices of a universal file have (a lipo-merged
    tree where one build left an absolute path) names those architectures; one that all slices share is listed once."""
    rpath_slices = dict(rpaths_by_arch(otool, file))
    has_id = has_install_name(otool, file)
    per_slice = [
        (arch, check_slice(app, file, deps, rpath_slices.get(arch, []), has_id))
        for arch, deps in deps_by_arch(otool, file)
    ]
    problems: list[str] = []
    for _, found in per_slice:
        for p in found:
            archs = [a for a, f in per_slice if p in f]
            line = p if len(archs) == len(per_slice) else f"{p} (only in {', '.join(str(a) for a in archs)})"
            if line not in problems:
                problems.append(line)
    return problems


def check_slice(app: Path, file: Path, deps: list[str], rpaths: list[str], has_id: bool) -> list[str]:
    problems = []
    rel = file.relative_to(app)
    for n, dep in enumerate(deps):
        if not dep.startswith(ALLOWED_PREFIXES):
            problems.append(f"{rel}: forbidden reference {dep}")
        elif has_id and n == 0:
            continue  # the library's own install name: nothing has to resolve to it by name
        elif dep.startswith("@rpath/") and not resolve_rpath_dep(dep, file, app, rpaths):
            problems.append(f"{rel}: {dep} does not resolve through its LC_RPATH {rpaths}")
    for rp in rpaths:
        if rp not in ("@loader_path", "@executable_path") and not rp.startswith(("@executable_path/", "@loader_path/")):
            problems.append(f"{rel}: LC_RPATH outside the bundle: {rp}")
    # Within one slice only: each slice of a universal file carries its own copy of every LC_RPATH.
    for rp in dict.fromkeys(rp for rp in rpaths if rpaths.count(rp) > 1):
        problems.append(f"{rel}: duplicate LC_RPATH {rp}")  # recent dyld versions reject it
    return problems


def frameworks_index(app: Path) -> dict[str, str]:
    """Map a base name, and a `X.framework/...` tail, to the @rpath/ name of what Contents/Frameworks holds."""
    fw = app / "Contents" / "Frameworks"
    index: dict[str, str] = {}
    if not fw.is_dir():
        return index
    for root, dirs, files in os.walk(fw):
        dirs.sort()
        for name in sorted(files):
            p = Path(root) / name
            if p.is_symlink():
                # libfoo.1.dylib -> libfoo.1.2.3.dylib: an absolute reference may use either name.
                if not is_macho(p.resolve()):
                    continue
            elif not is_macho(p):
                continue
            rel = p.relative_to(fw).as_posix()
            index.setdefault(name, "@rpath/" + rel)
            tail = framework_tail(rel)
            if tail:
                index.setdefault(tail, "@rpath/" + rel)
    return index


def framework_tail(path: str) -> str | None:
    parts = path.split("/")
    for i, part in enumerate(parts):
        if part.endswith(".framework"):
            return "/".join(parts[i:])
    return None


FRAMEWORK_SKIP = ("Headers", "*_debug", "*_debug.*", "*.prl", "*.dSYM")


def missing_frameworks(app: Path, machos: list[Path], otool: str) -> list[str]:
    """Names (`QtQuick3D`) of the frameworks that a file refers to as `@rpath/X.framework/...` and Frameworks lacks."""
    fw = app / "Contents" / "Frameworks"
    names: list[str] = []
    for f in machos:
        for _, deps in deps_by_arch(otool, f):
            for dep in deps:
                tail = framework_tail(dep) if dep.startswith("@rpath/") else None
                if tail:
                    name = tail.split("/", 1)[0]
                    if not (fw / name).exists() and name not in names:
                        names.append(name)
    return names


def complete_frameworks(app: Path, qt_lib: Path, otool: str) -> list[str]:
    """Copy the frameworks the bundle needs and lacks from `qt_lib`; repeat until nothing new is missing.

    A framework that `qt_lib` does not hold stays missing, and the verification then names the reference."""
    fw = app / "Contents" / "Frameworks"
    copied: list[str] = []
    while True:
        wanted = [n for n in missing_frameworks(app, find_machos(app), otool) if (qt_lib / n).is_dir()]
        if not wanted:
            return copied
        fw.mkdir(parents=True, exist_ok=True)
        for name in wanted:
            shutil.copytree(
                qt_lib / name,
                fw / name,
                symlinks=True,
                ignore=shutil.ignore_patterns(*FRAMEWORK_SKIP),
            )
            copied.append(name)


def rpath_for(app: Path, file: Path) -> str:
    fw = app / "Contents" / "Frameworks"
    rel = os.path.relpath(fw, file.parent).replace(os.sep, "/")
    return "@loader_path" if rel == "." else "@loader_path/" + rel


def lookup(dep: str, index: dict[str, str]) -> str | None:
    tail = framework_tail(dep)
    if tail and tail in index:
        return index[tail]
    return index.get(dep.rsplit("/", 1)[-1])


def fix_file(app: Path, file: Path, otool: str, int_tool: str, index: dict[str, str]) -> list[str]:
    """Repair one file; return the references it could not rewrite (nothing in Frameworks has that name)."""
    fw = app / "Contents" / "Frameworks"
    deps = list_deps(otool, file)
    cmd: list[str] = [int_tool]
    if deps and has_install_name(otool, file):  # `otool -L` prints the install name of a library first
        if fw in file.parents:
            want_id = "@rpath/" + file.relative_to(fw).as_posix()
        else:
            want_id = "@rpath/" + file.name  # a plugin: nothing links it by name
        if deps[0] != want_id:
            cmd += ["-id", want_id]
        deps = deps[1:]
    unrewritten: list[str] = []
    for dep in deps:
        if dep.startswith(ALLOWED_PREFIXES):
            continue
        new = lookup(dep, index)
        if new:
            cmd += ["-change", dep, new]
        else:
            unrewritten.append(dep)
    existing = list_rpaths(otool, file)
    want = rpath_for(app, file)
    # install_name_tool rejects the same -delete_rpath twice in one call, and one -delete_rpath removes one LC_RPATH.
    # Qt's frameworks carry some LC_RPATH twice, so name each path once here and remove the extra copies below.
    for rp in dict.fromkeys(existing):
        if rp != want:
            cmd += ["-delete_rpath", rp]
    if want not in existing:
        cmd += ["-add_rpath", want]
    if len(cmd) > 1:
        run(cmd + [str(file)])
    if len(set(existing)) != len(existing):
        drop_duplicate_rpaths(file, want, otool, int_tool, len(existing))
    return unrewritten


def drop_duplicate_rpaths(file: Path, want: str, otool: str, int_tool: str, bound: int) -> None:
    """Delete LC_RPATH copies one call at a time until only `want` is left, once.

    Re-reading after each call keeps this right whether install_name_tool removes the first copy or every copy.
    """
    for _ in range(bound):
        current = list_rpaths(otool, file)
        extra = next((rp for rp in current if rp != want), None)
        if extra is None and current.count(want) > 1:
            extra = want
        if extra is None:
            break
        run([int_tool, "-delete_rpath", extra, str(file)])
    if want not in list_rpaths(otool, file):
        run([int_tool, "-add_rpath", want, str(file)])


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(prog="fix_rpaths.py", description=__doc__.split("\n\n")[0])
    ap.add_argument("app", type=Path, help="path of 'OVT Studio.app'")
    ap.add_argument(
        "--fix",
        action="store_true",
        help="repair install names, references and rpaths first",
    )
    ap.add_argument(
        "--qt-lib",
        type=Path,
        help="with --fix: copy missing Qt frameworks into the bundle from here",
    )
    ap.add_argument("--otool", default="otool")
    ap.add_argument("--install-name-tool", default="install_name_tool")
    args = ap.parse_args(argv)
    app: Path = args.app
    if not (app / "Contents").is_dir():
        print(f"fix_rpaths.py: {app} is not an app bundle (no Contents/)", file=sys.stderr)
        return 2
    try:
        machos = find_machos(app)
        if not machos:
            print(f"fix_rpaths.py: no Mach-O file under {app}", file=sys.stderr)
            return 2
        if args.fix:
            if args.qt_lib:
                for name in complete_frameworks(app, args.qt_lib, args.otool):
                    print(f"fix_rpaths.py: copied {name} from {args.qt_lib}")
                machos = find_machos(app)
                for name in missing_frameworks(app, machos, args.otool):
                    print(
                        f"fix_rpaths.py: {name} is needed by the bundle and is not in {args.qt_lib}: "
                        "install the Qt module that provides it (tools/install_qt.py installs qtquick3d for QtGraphs)",
                        file=sys.stderr,
                    )
            index = frameworks_index(app)
            for f in machos:
                for dep in fix_file(app, f, args.otool, args.install_name_tool, index):
                    print(
                        f"fix_rpaths.py: {f.relative_to(app)}: cannot rewrite {dep}: nothing in Frameworks matches",
                        file=sys.stderr,
                    )
        problems = []
        for f in machos:
            problems += check_file(app, f, args.otool)
    except ToolError as e:
        print(f"fix_rpaths.py: {e}", file=sys.stderr)
        return 2
    for p in problems:
        print(p, file=sys.stderr)
    print(f"fix_rpaths.py: {len(machos)} Mach-O files checked, {len(problems)} problem(s)")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
